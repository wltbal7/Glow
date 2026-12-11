#include "render/GlowMaskInternal.h"

#include "ClientStyleStore.h"
#include "render/GlowShaderBytes.inc"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <ranges>

namespace glow::render {
namespace {

using Microsoft::WRL::ComPtr;
using Color = std::array<float, 4>;

struct SelectedActor {
    uint64_t                                      runtimeId{};
    uint16_t                                      colorIndex{};
    Color                                         color{};
    std::deque<ModelMatrix>                       matrices;
    ModelCoverage                                 coverage{};
    std::optional<std::chrono::steady_clock::time_point> localExpiresAt;
};

std::mutex                                    gMatrixMutex;
std::map<int64_t, SelectedActor>              gSelectedActors;
core::OutlineSettings                         gLiveSettings;
std::shared_ptr<BlockFrameSubmission const>   gPendingBlockFrame;
std::atomic_bool                              gObservedReverseDepth{true};
std::atomic<uint64_t>                         gModelTableGeneration{1};
std::shared_ptr<ActiveModelTable const>       gActiveModelTable = std::make_shared<ActiveModelTable const>();

Color styleColor(size_t index) {
    constexpr Color palette[]{
        {1.0f,  0.9f,  0.08f, 1.0f},
        {0.08f, 0.95f, 1.0f,  1.0f},
        {1.0f,  0.28f, 0.64f, 1.0f},
        {0.37f, 1.0f,  0.15f, 1.0f},
        {0.72f, 0.47f, 1.0f,  1.0f},
        {1.0f,  0.48f, 0.10f, 1.0f}
    };
    if (index < std::size(palette)) return palette[index];
    const auto hue     = std::fmod(static_cast<double>(index) * 0.618033988749895, 1.0);
    const auto channel = [hue](double shift) {
        const auto distance = std::abs(std::fmod(6.0 * hue + shift, 6.0) - 3.0);
        return static_cast<float>(0.24 + 0.76 * std::clamp(distance - 1.0, 0.0, 1.0));
    };
    return {channel(0.0), channel(4.0), channel(2.0), 1.0f};
}

void rebuildModelTableLocked() {
    std::unordered_map<uint64_t, std::vector<size_t>> buckets;
    std::vector<ActiveModelTable::Entry>              entries;
    entries.reserve(gSelectedActors.size() * 4);

    for (auto const& [id, actor] : gSelectedActors) {
        for (auto const& model : actor.matrices) {
            const uint64_t h   = ActiveModelTable::hashModel(model);
            auto&          vec = buckets[h];
            size_t         matchIdx = SIZE_MAX;
            for (size_t idx : vec) {
                if (std::memcmp(entries[idx].model.data(), model.data(), sizeof(ModelMatrix)) == 0) {
                    matchIdx = idx;
                    break;
                }
            }
            if (matchIdx != SIZE_MAX) {
                if (entries[matchIdx].id != id) entries[matchIdx].state = 2; // Ambiguous
            } else {
                vec.push_back(entries.size());
                entries.push_back({model, h, id, actor.colorIndex, actor.coverage, 1});
            }
        }
    }

    gActiveModelTable = std::make_shared<ActiveModelTable const>(std::move(entries));
    gModelTableGeneration.fetch_add(1, std::memory_order_release);
}

} // namespace

void commitBlockFrame(std::shared_ptr<BlockFrameSubmission const> frame) {
    std::lock_guard lock(gMatrixMutex);
    gPendingBlockFrame = std::move(frame);
}

void commitFrameSelection(
    std::span<OutlineMark const>           selectedMarks,
    core::OutlineSettings                  settings,
    std::span<SelectedActorMatrices const> frameModels
) {
    std::lock_guard lock(gMatrixMutex);
    bool            changed = (gLiveSettings != settings);
    gLiveSettings           = settings;

    const auto erased = std::erase_if(gSelectedActors, [&](auto const& entry) {
        const auto mark = std::ranges::lower_bound(selectedMarks, entry.first, {}, &OutlineMark::id);
        return mark == selectedMarks.end() || mark->id != entry.first || mark->runtimeId != entry.second.runtimeId;
    });
    if (erased != 0) changed = true;

    for (auto const& mark : selectedMarks) {
        auto it = gSelectedActors.find(mark.id);
        if (it == gSelectedActors.end()) {
            uint16_t index = 0;
            while (std::ranges::any_of(gSelectedActors, [index](auto const& entry) {
                return entry.second.colorIndex == index;
            })) {
                ++index;
            }
            it      = gSelectedActors.emplace(mark.id, SelectedActor{mark.runtimeId, index, {}, {}, mark.coverage}).first;
            changed = true;
        }
        if (it->second.coverage != mark.coverage) {
            it->second.coverage = mark.coverage;
            changed             = true;
        }
        if (it->second.localExpiresAt != mark.localExpiresAt) {
            it->second.localExpiresAt = mark.localExpiresAt;
        }
        Color targetColor = styleColor(it->second.colorIndex);
        if (mark.rgb) {
            const auto rgb = *mark.rgb;
            targetColor    = {
                static_cast<float>((rgb >> 16) & 255u) / 255.0f,
                static_cast<float>((rgb >> 8) & 255u) / 255.0f,
                static_cast<float>(rgb & 255u) / 255.0f,
                1.0f
            };
        }
        if (it->second.color != targetColor) {
            it->second.color = targetColor;
            changed          = true;
        }
    }

    constexpr size_t kMatrixHistory = 96;
    for (auto const& batch : frameModels) {
        auto it = gSelectedActors.find(batch.id);
        if (it == gSelectedActors.end() || !batch.models) continue;
        auto& matrices = it->second.matrices;
        for (auto const& model : *batch.models) {
            const bool exists = std::ranges::any_of(matrices, [&](ModelMatrix const& existing) {
                return std::memcmp(existing.data(), model.data(), sizeof(ModelMatrix)) == 0;
            });
            if (exists) continue;
            if (matrices.size() == kMatrixHistory) matrices.pop_front();
            matrices.push_back(model);
            changed = true;
        }
    }

    if (changed) rebuildModelTableLocked();
}

namespace detail {
namespace {

struct SurfaceKey {
    UINT          width{};
    UINT          height{};
    UINT          count{};
    UINT          quality{};
    ID3D12Device* device{};

    auto operator<=>(SurfaceKey const&) const = default;
};

struct SceneView {
    ID3D12Device*       device{};
    ID3D12Resource*     resource{};
    D3D12_RESOURCE_DESC description{};
};

std::mutex                                                                    gMaterialMutex;
std::atomic<uint64_t>                                                         gMaterialRevision{1};
std::unordered_map<ID3D12PipelineState*, std::shared_ptr<MaskPipeline const>> gClones;

std::mutex                                              gMaskMutex;
std::map<SurfaceKey, std::shared_ptr<FrameMasks>>       gSurfaces;
std::unordered_map<SIZE_T, SceneView>                   gSceneViews;
bool                                                    gSawMsaaResolveThisFrame{};
size_t                                                  gLastCompositeCount{};
size_t                                                  gLastBlockCompositeCount{};

SurfaceKey surfaceOf(D3D12_RESOURCE_DESC const& info, ID3D12Device* device = nullptr) {
    return {static_cast<UINT>(info.Width), info.Height, info.SampleDesc.Count, info.SampleDesc.Quality, device};
}

bool hasOwners(FrameMasks const& pool) {
    return std::ranges::any_of(pool.owners, [](auto const& owner) { return owner.has_value(); });
}

bool hasPendingBlocksLocked() {
    std::lock_guard selectionLock(gMatrixMutex);
    return gPendingBlockFrame && !gPendingBlockFrame->groups.empty();
}

void reportComposites(size_t entityCount, size_t blockCount) {
    if (gLastCompositeCount != entityCount || gLastBlockCompositeCount != blockCount) {
        gLastCompositeCount      = entityCount;
        gLastBlockCompositeCount = blockCount;
        if (blockCount == 0) {
            logRender(fmt::format("Glow: composited {} entity outlines", entityCount));
        } else {
            logRender(fmt::format("Glow: composited {} entity outlines, {} block groups", entityCount, blockCount));
        }
    }
}

std::array<float, 16> normalizeProjForDepth(
    std::array<float, 16> proj,
    float                 zNear,
    bool                  reverseDepth
) noexcept {
    const float zNearSafe = (std::max)(zNear, 1e-3f);
    auto        ndcZ      = [&](float zView) noexcept {
        const float zClip = proj[8 + 2] * zView + proj[12 + 2];
        const float wClip = proj[8 + 3] * zView + proj[12 + 3];
        return std::abs(wClip) > 1e-8f ? (zClip / wClip) : 0.0f;
    };
    float zNearNdc = ndcZ(-zNearSafe);
    float zFarNdc  = ndcZ(-1e5f);
    if (zNearNdc < -0.2f || zFarNdc < -0.2f) {
        for (size_t col = 0; col < 4; ++col) {
            proj[col * 4 + 2] = 0.5f * proj[col * 4 + 2] + 0.5f * proj[col * 4 + 3];
        }
        zNearNdc = ndcZ(-zNearSafe);
        zFarNdc  = ndcZ(-1e5f);
    }
    const bool isProjReverse = zNearNdc > zFarNdc;
    if (isProjReverse != reverseDepth) {
        for (size_t col = 0; col < 4; ++col) {
            proj[col * 4 + 2] = proj[col * 4 + 3] - proj[col * 4 + 2];
        }
    }
    return proj;
}

std::array<float, 16> multiplyMat4ColMajor(
    std::array<float, 16> const& a,
    std::array<float, 16> const& b
) noexcept {
    std::array<float, 16> out{};
    for (size_t col = 0; col < 4; ++col) {
        for (size_t row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (size_t k = 0; k < 4; ++k) {
                sum += a[k * 4 + row] * b[col * 4 + k];
            }
            out[col * 4 + row] = sum;
        }
    }
    return out;
}

std::array<float, 2> computeWidthProjectionFromMatrix(
    ModelMatrix const& projection,
    float              height,
    bool               reverseDepth,
    bool               viewProjection
) {
    constexpr std::array<float, 2> fallback{1.0f, 0.0f};
    for (float value : projection) {
        if (!std::isfinite(value)) return fallback;
    }

    float a     = projection[10];
    float c     = projection[11];
    float focal = std::abs(projection[5]);
    if (viewProjection) {
        const auto wx = projection[3];
        const auto wy = projection[7];
        const auto wz = projection[11];
        c             = std::hypot(wx, wy, wz);
        if (c <= 0.0f) return fallback;
        a     = (projection[2] * wx + projection[6] * wy + projection[10] * wz) / c;
        focal = std::hypot(projection[1], projection[5], projection[9]);
    } else if (projection[2] != 0.0f || projection[6] != 0.0f || projection[3] != 0.0f || projection[7] != 0.0f) {
        return fallback;
    }

    const float b           = projection[14];
    const float d           = projection[15];
    const float determinant = b * c - a * d;
    constexpr float worldWidth = 0.025f;
    const float focalPixels = focal * (height * 0.5f);
    if (std::abs(determinant) < 1e-8f || focalPixels == 0.0f) return fallback;

    const float scale = focalPixels * worldWidth / determinant;
    const std::array<float, 2> width =
        reverseDepth ? std::array<float, 2>{(c - a) * scale, -c * scale}
                     : std::array<float, 2>{-a * scale, c * scale};
    return std::isfinite(width[0]) && std::isfinite(width[1]) ? width : fallback;
}

bool isSlimeShellMaterial(D3D12_GRAPHICS_PIPELINE_STATE_DESC const& pipeline) {
    return pipeline.VS.BytecodeLength == 7820 && pipeline.PS.BytecodeLength == 6624;
}

bool isLightningMaterial(D3D12_GRAPHICS_PIPELINE_STATE_DESC const& pipeline) {
    return pipeline.VS.BytecodeLength == 6164 && pipeline.PS.BytecodeLength == 4616;
}

bool isCloudMaterial(D3D12_GRAPHICS_PIPELINE_STATE_DESC const& pipeline) {
    return pipeline.VS.BytecodeLength == 5192 && pipeline.PS.BytecodeLength == 4596;
}

size_t modelOffsetForMaskPipeline(D3D12_GRAPHICS_PIPELINE_STATE_DESC const& pipeline) {
    if (pipeline.NumRenderTargets != 1 || pipeline.RTVFormats[0] != kSceneFormat
        || pipeline.DSVFormat != DXGI_FORMAT_D24_UNORM_S8_UINT || pipeline.SampleDesc.Count == 0
        || !pipeline.pRootSignature) {
        return 0;
    }

    constexpr size_t entityModelOffset    = 160;
    constexpr size_t lightningModelOffset = 144;
    const auto       vs                   = pipeline.VS.BytecodeLength;
    const auto       ps                   = pipeline.PS.BytecodeLength;
    if (isLightningMaterial(pipeline)) return lightningModelOffset;
    if (isCloudMaterial(pipeline)) return 64;
    if (vs == 7820) {
        if (isSlimeShellMaterial(pipeline)) return entityModelOffset;
        constexpr std::array<size_t, 11> worldModelShaders{
            5292, 5404, 5424, 5868, 6732, 6800, 6972, 6988, 7092, 7164, 7320
        };
        return std::ranges::find(worldModelShaders, ps) != worldModelShaders.end() ? entityModelOffset : 0;
    }
    const bool blockActor = vs == 6912 && (ps == 5496 || ps == 6828);
    const bool heldItem   = vs == 6756 && (ps == 4556 || ps == 5620);
    return blockActor || heldItem || (vs == 8212 && ps == 7380) ? entityModelOffset : 0;
}

bool initializeMask(
    SurfaceKey                  surface,
    FrameMasks&                 outline,
    bool                        reverseDepth,
    ID3D12GraphicsCommandList&  list
) {
    if (outline.mask.ready()) return outline.reverseDepth == reverseDepth;

    auto* const                 device = surface.device;
    const RecordingMaskGuard    guard;
    const D3D12_DESCRIPTOR_HEAP_DESC targetInfo{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    auto status = device->CreateDescriptorHeap(&targetInfo, IID_PPV_ARGS(&outline.compositeTarget));
    if (SUCCEEDED(status)) {
        const std::array<D3D12_SHADER_BYTECODE, 8> outlines{{
            {outlinePixel, sizeof(outlinePixel)},
            {outlinePixelDark, sizeof(outlinePixelDark)},
            {outlinePixelHalo, sizeof(outlinePixelHalo)},
            {outlinePixelDarkHalo, sizeof(outlinePixelDarkHalo)},
            {outlinePixelWide, sizeof(outlinePixelWide)},
            {outlinePixelDarkWide, sizeof(outlinePixelDarkWide)},
            {outlinePixelHaloWide, sizeof(outlinePixelHaloWide)},
            {outlinePixelDarkHaloWide, sizeof(outlinePixelDarkHaloWide)},
        }};
        GlowMaskPass pass;
        status = pass.initialize(
            *device,
            surface.width,
            surface.height,
            kSceneFormat,
            reverseDepth,
            {fullscreenTriangleVertex, sizeof(fullscreenTriangleVertex)},
            {buildEntityTiles, sizeof(buildEntityTiles)},
            {queueOutlineTiles, sizeof(queueOutlineTiles)},
            {outlineTileVertex, sizeof(outlineTileVertex)},
            outlines,
            maskCoverageFormat(*device, kSceneFormat, {1, 0}),
            {blockMaskVertex, sizeof(blockMaskVertex)},
            {solidMeshCoveragePixel, sizeof(solidMeshCoveragePixel)}
        );
        if (SUCCEEDED(status)) {
            outline.mask = std::move(pass);
            outline.mask.begin(list, reverseDepth);
            outline.clearForDrawing = true;
        }
    }
    if (FAILED(status)) {
        logRender(fmt::format("Glow: 1x mask creation failed ({:08x})", static_cast<unsigned>(status)));
        return false;
    }
    outline.lastUse      = std::chrono::steady_clock::now();
    outline.device       = device;
    outline.reverseDepth = reverseDepth;
    logRender(fmt::format(
        "Glow: allocated {}x{} 1x mask (scene samples {}, quality {}, reverse depth {})",
        surface.width,
        surface.height,
        surface.count,
        surface.quality,
        reverseDepth
    ));
    return true;
}

void transitionSceneTarget(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            resource,
    D3D12_RESOURCE_STATES      before,
    D3D12_RESOURCE_STATES      after
) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type       = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {&resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list.ResourceBarrier(1, &barrier);
}

FrameMasks* pendingSurfaceLocked(ID3D12Resource& source, D3D12_RESOURCE_DESC const& info) {
    const auto size = surfaceOf(info);
    bool       idle = false;
    for (auto it = gSurfaces.lower_bound(size); it != gSurfaces.end(); ++it) {
        auto dimensions   = it->first;
        dimensions.device = nullptr;
        if (dimensions != size) break;
        auto& pool = *it->second;
        if (pool.sceneTarget && pool.sceneTarget != &source) continue;
        if (pool.clearForDrawing && !hasOwners(pool)) {
            idle = true;
            continue;
        }
        ComPtr<ID3D12Device> device;
        if (FAILED(source.GetDevice(IID_PPV_ARGS(&device)))) return nullptr;
        const auto match = gSurfaces.find(surfaceOf(info, device.Get()));
        if (match == gSurfaces.end() || (match->second->sceneTarget && match->second->sceneTarget != &source)) {
            return nullptr;
        }
        return match->second.get();
    }
    if (idle && !hasPendingBlocksLocked()) reportComposites(0, 0);
    return nullptr;
}

FrameMasks* acquireBlockSurfaceLocked(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            target,
    D3D12_RESOURCE_DESC const& desc
) {
    ComPtr<ID3D12Device> device;
    if (FAILED(target.GetDevice(IID_PPV_ARGS(&device))) || !device) return nullptr;
    const auto surface  = surfaceOf(desc, device.Get());
    auto [pos, created] = gSurfaces.try_emplace(surface);
    if (!pos->second) pos->second = std::make_shared<FrameMasks>();
    auto& pool = *pos->second;
    if (!initializeMask(surface, pool, gObservedReverseDepth.load(std::memory_order_relaxed), list)) {
        if (created) gSurfaces.erase(pos);
        return nullptr;
    }
    if (!pool.clearForDrawing) return nullptr;
    if (!hasOwners(pool)) pool.sceneTarget = &target;
    return &pool;
}

void compositeFrameLocked(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            destination,
    D3D12_RESOURCE_STATES      destinationState,
    FrameMasks&                outline
) {
    if (!outline.mask.ready()) return;
    std::lock_guard selectionLock(gMatrixMutex);
    auto            blockFrame = gPendingBlockFrame;
    if (outline.clearForDrawing && !hasOwners(outline) && (!blockFrame || blockFrame->groups.empty())) return;

    auto* const              device = outline.device.Get();
    const auto               target = outline.compositeTarget->GetCPUDescriptorHandleForHeapStart();
    const RecordingMaskGuard guard;
    outline.recorded.insert(&list);

    size_t entityComposites = 0;
    size_t blockComposites  = 0;
    bool   drewBlocks       = false;
    if (outline.clearForDrawing) {
        const auto localStyle = client::currentClientStyle();
        if (localStyle.enabled) {
            const auto            nowSteady   = std::chrono::steady_clock::now();
            const int64_t         nowSteadyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                    nowSteady.time_since_epoch()
                                                ).count();
            std::array<UINT, 256> palette{};
            std::array<bool, 254> usedSlots{};
            for (size_t index = 0; index < outline.owners.size(); ++index) {
                if (!outline.owners[index]) continue;
                if (index < usedSlots.size()) usedSlots[index] = true;
                const auto actor = gSelectedActors.find(*outline.owners[index]);
                if (actor == gSelectedActors.end() || actor->second.colorIndex != index) continue;
                float alphaScale = 1.0f;
                if (actor->second.localExpiresAt) {
                    const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           *actor->second.localExpiresAt - nowSteady
                    ).count();
                    if (remMs <= 0) continue;
                    alphaScale = core::computeExpiryPulseAlpha(remMs);
                }
                const auto& color = actor->second.color;
                const auto  entry = core::packPaletteEntry(
                    static_cast<uint8_t>(std::lround(color[0] * 255.0f)),
                    static_cast<uint8_t>(std::lround(color[1] * 255.0f)),
                    static_cast<uint8_t>(std::lround(color[2] * 255.0f)),
                    alphaScale
                );
                if (entry == 0u) continue;
                palette[index] = entry;
                ++entityComposites;
            }

            std::vector<GlowMaskPass::BlockMaskDraw> blockDraws;
            if (blockFrame && !blockFrame->groups.empty() && device) {
                const auto normProj = normalizeProjForDepth(
                    blockFrame->proj,
                    blockFrame->zNear,
                    outline.reverseDepth
                );
                const auto vp = multiplyMat4ColMajor(normProj, blockFrame->viewRel);

                size_t nextSlot = 0;
                for (auto const& group : blockFrame->groups) {
                    while (nextSlot < usedSlots.size() && usedSlots[nextSlot]) ++nextSlot;
                    if (nextSlot >= usedSlots.size()) break;

                    float alphaScale = 1.0f;
                    if (group.expiresAtMs > 0) {
                        const int64_t remMs = group.expiresAtMs - nowSteadyMs;
                        if (remMs <= 0) continue;
                        alphaScale = core::computeExpiryPulseAlpha(remMs);
                    }
                    const auto c     = core::unpackRgb(group.rgb);
                    const auto entry = core::packPaletteEntry(c.red, c.green, c.blue, alphaScale);
                    if (entry == 0u) continue;

                    palette[nextSlot]   = entry;
                    usedSlots[nextSlot] = true;
                    blockDraws.push_back({
                        static_cast<UINT>(nextSlot + 1u),
                        group.startIndex,
                        group.indexCount
                    });
                    ++nextSlot;
                    ++blockComposites;
                }

                if (!blockDraws.empty()) {
                    if (outline.mask.drawBlockGroups(
                            list,
                            *device,
                            vp,
                            blockFrame->vertices,
                            blockFrame->indices,
                            blockDraws
                        )) {
                        drewBlocks = true;
                        if (!outline.widthProjection) {
                            outline.widthProjection = computeWidthProjectionFromMatrix(
                                normProj,
                                static_cast<float>(outline.mask.height()),
                                outline.reverseDepth,
                                false
                            );
                        }
                    } else {
                        blockComposites = 0;
                    }
                }
            }

            if (entityComposites + blockComposites != 0) {
                device->CreateRenderTargetView(&destination, nullptr, target);
                if (destinationState != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    transitionSceneTarget(list, destination, destinationState, D3D12_RESOURCE_STATE_RENDER_TARGET);
                }
                const auto& baseSettings =
                    (!gSelectedActors.empty() || !blockFrame) ? gLiveSettings : blockFrame->settings;
                const auto effective = core::applyClientStyleOverrides(baseSettings, localStyle);
                outline.mask.composite(
                    list,
                    target,
                    palette,
                    outline.reverseDepth,
                    effective.darkEdge,
                    effective.halo,
                    outline.widthProjection.value_or(std::array{1.0f, 0.0f}),
                    localStyle.widthScale,
                    localStyle.haloIntensity
                );
                if (destinationState != D3D12_RESOURCE_STATE_RENDER_TARGET) {
                    transitionSceneTarget(list, destination, D3D12_RESOURCE_STATE_RENDER_TARGET, destinationState);
                }
                outline.clearForDrawing = false;
            }
        }
    }

    if (!outline.clearForDrawing) {
        outline.mask.begin(list, outline.reverseDepth);
        outline.clearForDrawing = true;
    } else if (hasOwners(outline) || drewBlocks) {
        outline.mask.clear(list, outline.reverseDepth);
    }

    outline.owners.fill(std::nullopt);
    outline.widthProjection.reset();
    outline.epoch.fetch_add(1, std::memory_order_release);
    reportComposites(entityComposites, blockComposites);
}

void markOwnerRegistered(CommandListState& state, uint16_t colorIndex) noexcept {
    state.cachedRegisteredOwners[colorIndex >> 6u] |= (uint64_t{1} << (colorIndex & 63u));
}

bool isOwnerRegistered(CommandListState const& state, uint16_t colorIndex) noexcept {
    return (state.cachedRegisteredOwners[colorIndex >> 6u] & (uint64_t{1} << (colorIndex & 63u))) != 0;
}

} // namespace

UnditheredCbvRing::~UnditheredCbvRing() {
    if (mBuffer && mMapped) {
        D3D12_RANGE noWrite{};
        mBuffer->Unmap(0, &noWrite);
        mMapped = nullptr;
    }
}

D3D12_GPU_VIRTUAL_ADDRESS UnditheredCbvRing::allocate(
    ID3D12Device&              device,
    std::span<std::byte const> fragmentBytes
) {
    if (mFailed || fragmentBytes.size() != kFragmentUniformBytes) return 0;
    if (!mBuffer) {
        D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
        D3D12_RESOURCE_DESC   desc{};
        desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width            = kSlotStride * kSlotCount;
        desc.Height           = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels        = 1;
        desc.SampleDesc       = {1, 0};
        desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(device.CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mBuffer)
            ))) {
            mFailed = true;
            return 0;
        }
        void*             ptr{};
        const D3D12_RANGE noRead{0, 0};
        if (FAILED(mBuffer->Map(0, &noRead, &ptr)) || !ptr) {
            mBuffer.Reset();
            mFailed = true;
            return 0;
        }
        mMapped  = static_cast<std::byte*>(ptr);
        mGpuBase = mBuffer->GetGPUVirtualAddress();
    }

    const UINT64 slot = mNextSlot;
    mNextSlot         = (mNextSlot + 1) % kSlotCount;
    std::byte* dst    = mMapped + slot * kSlotStride;
    std::memcpy(dst, fragmentBytes.data(), kFragmentUniformBytes);
    std::memset(dst + kCameraDitherOffset, 0, sizeof(float));
    return mGpuBase + slot * kSlotStride;
}

std::shared_ptr<ActiveModelTable const> currentModelTableSnapshot(uint64_t& cachedGeneration) {
    const uint64_t gen = gModelTableGeneration.load(std::memory_order_acquire);
    if (cachedGeneration == gen) return nullptr;
    std::lock_guard lock(gMatrixMutex);
    cachedGeneration = gModelTableGeneration.load(std::memory_order_relaxed);
    return gActiveModelTable;
}

void onPipelineDestroyedOrReclaimed(ID3D12PipelineState* pso) {
    std::lock_guard lock(gMaterialMutex);
    if (gClones.erase(pso) != 0) {
        gMaterialRevision.fetch_add(1, std::memory_order_release);
    }
}

void onCreatePipeline(
    ID3D12Device*                             device,
    D3D12_GRAPHICS_PIPELINE_STATE_DESC const* scene,
    ID3D12PipelineState*                      result
) {
    if (scene->NumRenderTargets == 1 && scene->RTVFormats[0] == kSceneFormat
        && (scene->DSVFormat == DXGI_FORMAT_D24_UNORM_S8_UINT || scene->DSVFormat == DXGI_FORMAT_D32_FLOAT)
        && scene->DepthStencilState.DepthEnable) {
        const auto func = scene->DepthStencilState.DepthFunc;
        if (func == D3D12_COMPARISON_FUNC_GREATER || func == D3D12_COMPARISON_FUNC_GREATER_EQUAL) {
            gObservedReverseDepth.store(true, std::memory_order_relaxed);
        } else if (func == D3D12_COMPARISON_FUNC_LESS || func == D3D12_COMPARISON_FUNC_LESS_EQUAL) {
            gObservedReverseDepth.store(false, std::memory_order_relaxed);
        }
    }

    const auto modelOffset = modelOffsetForMaskPipeline(*scene);
    if (!modelOffset) return;

    // Clone every entity/item/block/cloud PSO as a 1x non-MSAA mask PSO with alpha-only coverage write
    // and dedicated D24_UNORM_S8_UINT stencil ownership.
    auto mask                               = *scene;
    mask.CachedPSO                          = {};
    mask.RTVFormats[0]                      = maskCoverageFormat(*device, kSceneFormat, {1, 0});
    mask.SampleDesc                         = {1, 0};
    mask.SampleMask                         = UINT_MAX;
    mask.RasterizerState.MultisampleEnable  = FALSE;
    mask.RasterizerState.AntialiasedLineEnable = FALSE;
    mask.BlendState.AlphaToCoverageEnable   = FALSE;

    const bool reverseDepth = mask.DepthStencilState.DepthFunc == D3D12_COMPARISON_FUNC_GREATER
                           || mask.DepthStencilState.DepthFunc == D3D12_COMPARISON_FUNC_GREATER_EQUAL;
    auto& depth           = mask.DepthStencilState;
    depth.DepthEnable     = TRUE;
    depth.DepthWriteMask  = D3D12_DEPTH_WRITE_MASK_ALL;
    depth.DepthFunc       = reverseDepth ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : D3D12_COMPARISON_FUNC_LESS_EQUAL;
    depth.StencilEnable   = TRUE;
    depth.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    depth.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    depth.FrontFace = depth.BackFace = {
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_REPLACE,
        D3D12_COMPARISON_FUNC_ALWAYS
    };

    mask.BlendState.IndependentBlendEnable = FALSE;
    auto& blend                            = mask.BlendState.RenderTarget[0];
    blend.BlendEnable                      = FALSE;
    blend.LogicOpEnable                    = FALSE;
    blend.RenderTargetWriteMask            = D3D12_COLOR_WRITE_ENABLE_ALPHA;

    if (isLightningMaterial(*scene)) {
        mask.PS = {solidMeshCoveragePixel, sizeof(solidMeshCoveragePixel)};
    }

    ComPtr<ID3D12PipelineState> clone;
    const auto                  cloned = gNativeCreatePipeline(device, &mask, IID_PPV_ARGS(&clone));
    if (FAILED(cloned)) {
        logRender(fmt::format("Glow: 1x material clone failed ({:08x})", static_cast<unsigned>(cloned)));
        return;
    }

    ComPtr<ID3D12PipelineState> solidShell;
    if (isSlimeShellMaterial(*scene)) {
        mask.PS                = {solidMeshCoveragePixel, sizeof(solidMeshCoveragePixel)};
        const auto shellStatus = gNativeCreatePipeline(device, &mask, IID_PPV_ARGS(&solidShell));
        if (FAILED(shellStatus)) {
            logRender(fmt::format("Glow: slime shell mask failed ({:08x})", static_cast<unsigned>(shellStatus)));
        }
    }

    const bool wardenBioluminescence = scene->VS.BytecodeLength == 7820 && scene->PS.BytecodeLength == 6732;
    const bool cameraDither          = scene->VS.BytecodeLength == 7820 && scene->PS.BytecodeLength == 6800;
    const auto material              = std::make_shared<MaskPipeline const>(MaskPipeline{
        std::move(clone),
        std::move(solidShell),
        device,
        scene->SampleDesc,
        reverseDepth,
        modelOffset,
        wardenBioluminescence,
        isCloudMaterial(*scene),
        cameraDither
    });

    std::lock_guard lock(gMaterialMutex);
    gClones.insert_or_assign(result, std::move(material));
    gMaterialRevision.fetch_add(1, std::memory_order_release);
}

MaskPipeline const* resolveMaterialBinding(CommandListState& state) {
    if (!state.material || !state.color.ptr || !state.depth.ptr) return nullptr;
    const uint64_t rev = gMaterialRevision.load(std::memory_order_acquire);
    if (state.cachedMaterial != state.material || state.cachedRevision != rev) {
        std::lock_guard lock(gMaterialMutex);
        const auto      it    = gClones.find(state.material);
        state.outlineMaterial = it == gClones.end() ? nullptr : it->second;
        state.cachedMaterial  = state.material;
        state.cachedRevision  = gMaterialRevision.load(std::memory_order_relaxed);
    }
    return state.outlineMaterial.get();
}

std::array<float, 2> computeWidthProjection(
    ArenaSnapshot const*      arena,
    ID3D12Device*             device,
    D3D12_GPU_VIRTUAL_ADDRESS binding,
    float                     height,
    bool                      reverseDepth,
    bool                      viewProjection
) {
    constexpr std::array<float, 2> fallback{1.0f, 0.0f};
    if (!arena || arena->device.Get() != device || !arena->bytes || binding < arena->start
        || binding - arena->start > kUniformArenaBytes - sizeof(ModelMatrix)) {
        return fallback;
    }

    ModelMatrix projection{};
    std::memcpy(projection.data(), arena->bytes + (binding - arena->start), sizeof(projection));
    return computeWidthProjectionFromMatrix(projection, height, reverseDepth, viewProjection);
}

void flushMaskBatch(ID3D12GraphicsCommandList* list, CommandListState& state) {
    if (gRecordingMask || state.batchDraws.empty() || !state.batchPool || !state.batchMaskPso) return;

    auto&                    pool = *state.batchPool;
    const RecordingMaskGuard guard;

    const auto maskRtv = pool.mask.coverageRtv();
    const auto maskDsv = pool.mask.depthDsv();
    gNativeSetTargets(list, 1, &maskRtv, FALSE, &maskDsv);
    gNativeSetPipeline(list, state.batchMaskPso);

    bool                      haveBindings = false;
    D3D12_RECT                curScissor{};
    D3D12_GPU_VIRTUAL_ADDRESS curVs{};
    D3D12_GPU_VIRTUAL_ADDRESS curPs{};
    D3D12_VERTEX_BUFFER_VIEW  curVb0{};
    D3D12_INDEX_BUFFER_VIEW   curIb{};
    UINT                      curStencil = UINT_MAX;

    for (auto const& d : state.batchDraws) {
        if (!haveBindings || std::memcmp(&curScissor, &d.scissor, sizeof(curScissor)) != 0) {
            gNativeSetScissor(list, 1, &d.scissor);
            curScissor = d.scissor;
        }
        if (!haveBindings || curVs != d.vsCbv) {
            gNativeSetCbv(list, kVertexUniformSlot, d.vsCbv);
            curVs = d.vsCbv;
        }
        if (!haveBindings || curPs != d.psCbv) {
            gNativeSetCbv(list, kFragmentUniformSlot, d.psCbv);
            curPs = d.psCbv;
        }
        if (!haveBindings || std::memcmp(&curVb0, &d.vb0, sizeof(curVb0)) != 0) {
            gNativeSetVertexBuffers(list, 0, 1, &d.vb0);
            curVb0 = d.vb0;
        }
        if (!haveBindings || std::memcmp(&curIb, &d.ib, sizeof(curIb)) != 0) {
            gNativeSetIndexBuffer(list, &d.ib);
            curIb = d.ib;
        }
        if (!haveBindings || curStencil != d.stencil) {
            gNativeSetStencil(list, d.stencil);
            curStencil = d.stencil;
        }
        haveBindings = true;
        gNativeDrawIndexed(list, d.indices, 1, d.start, d.base, d.first);
    }

    // Restore scene state back to the exact tracked command list bindings.
    if (state.material) gNativeSetPipeline(list, state.material);
    gNativeSetTargets(list, 1, &state.color, FALSE, &state.depth);
    if (curStencil != state.stencil) gNativeSetStencil(list, state.stencil);
    if (state.hasScissor && std::memcmp(&curScissor, &state.scissor, sizeof(curScissor)) != 0) {
        gNativeSetScissor(list, 1, &state.scissor);
    }
    if (state.vsCbv && curVs != state.vsCbv) {
        gNativeSetCbv(list, kVertexUniformSlot, state.vsCbv);
    }
    if (state.psCbv && curPs != state.psCbv) {
        gNativeSetCbv(list, kFragmentUniformSlot, state.psCbv);
    }
    if (state.hasVb0 && std::memcmp(&curVb0, &state.vb0, sizeof(curVb0)) != 0) {
        gNativeSetVertexBuffers(list, 0, 1, &state.vb0);
    }
    if (state.hasIb && std::memcmp(&curIb, &state.ib, sizeof(curIb)) != 0) {
        gNativeSetIndexBuffer(list, &state.ib);
    }

    state.batchDraws.clear();
    state.batchPool.reset();
    state.batchMaskPso = nullptr;
}

void recordOutlineGeometry(
    ID3D12GraphicsCommandList& list,
    CommandListState&          state,
    UINT                       indices,
    UINT                       start,
    INT                        base,
    UINT                       first,
    ArenaSnapshot const*       arena,
    D3D12_GPU_VIRTUAL_ADDRESS  vsUniforms,
    ModelOwner const&          owner,
    std::span<std::byte const> psUniformBytes
) {
    if (gRecordingMask || owner.colorIndex >= GlowMaskPass::kMaxOwners) return;
    auto const* material = state.outlineMaterial.get();
    if (!material) return;
    if (owner.coverage == ModelCoverage::WardenBody && material->wardenBioluminescence) return;

    auto* const maskPipeline =
        owner.coverage == ModelCoverage::SlimeShell ? material->solidShell.Get() : material->state.Get();
    if (!maskPipeline) return;

    const auto& viewport = state.viewport;
    if (viewport.TopLeftX != 0.0f || viewport.TopLeftY != 0.0f || viewport.Width < 1.0f || viewport.Height < 1.0f
        || viewport.Width > 16384.0f || viewport.Height > 16384.0f) {
        return;
    }

    std::shared_ptr<FrameMasks> pool;
    const bool                  canUseCachedPool =
        state.cachedPool && state.cachedMaskPso == maskPipeline && state.cachedPool->device.Get() == material->device
        && state.cachedPoolEpoch == state.cachedPool->epoch.load(std::memory_order_acquire)
        && isOwnerRegistered(state, owner.colorIndex);

    if (canUseCachedPool) {
        pool = state.cachedPool;
    } else {
        const auto samples = material->sceneSampling;
        SurfaceKey surface{
            static_cast<UINT>(viewport.Width),
            static_cast<UINT>(viewport.Height),
            samples.Count,
            samples.Quality,
            material->device
        };

        std::lock_guard lock(gMaskMutex);
        const auto      view = gSceneViews.find(state.color.ptr);
        if (view != gSceneViews.end()) {
            if (view->second.device != material->device) return;
            surface = surfaceOf(view->second.description, material->device);
            if (surface.count != samples.Count || surface.quality != samples.Quality) return;
        }

        auto [position, created] = gSurfaces.try_emplace(surface);
        if (!position->second) position->second = std::make_shared<FrameMasks>();
        pool = position->second;
        if (!pool->mask.ready()) {
            flushMaskBatch(&list, state);
        }
        if (!initializeMask(surface, *pool, material->reverseDepth, list)) {
            if (created) gSurfaces.erase(position);
            return;
        }
        pool->sceneTarget = view == gSceneViews.end() ? nullptr : view->second.resource;
        if (!pool->clearForDrawing) return;

        auto& slot = pool->owners[owner.colorIndex];
        if (slot && *slot != owner.id) return;
        slot = owner.id;
        pool->recorded.insert(&list);
        pool->pipelines.try_emplace(maskPipeline, maskPipeline);
        if (!pool->widthProjection) {
            pool->widthProjection = computeWidthProjection(
                arena, material->device, vsUniforms, viewport.Height, material->reverseDepth, material->cloud
            );
        }

        const uint64_t epochNow = pool->epoch.load(std::memory_order_relaxed);
        if (state.cachedPool.get() != pool.get() || state.cachedPoolEpoch != epochNow) {
            state.cachedPool      = pool;
            state.cachedPoolEpoch = epochNow;
            state.cachedRegisteredOwners.fill(0);
        }
        state.cachedMaskPso = maskPipeline;
        markOwnerRegistered(state, owner.colorIndex);
    }

    D3D12_GPU_VIRTUAL_ADDRESS effectivePsCbv = state.psCbv;
    if (material->cameraDither && !psUniformBytes.empty()) {
        std::lock_guard lock(gMaskMutex);
        const auto      ringAddr = pool->ditherRing.allocate(*material->device, psUniformBytes);
        if (ringAddr != 0) effectivePsCbv = ringAddr;
    }

    const bool canBatch = state.hasScissor && state.hasVb0 && !state.hasExtraVbSlots && state.hasIb
                       && state.vsCbv != 0 && effectivePsCbv != 0;
    if (canBatch) {
        if (!state.batchDraws.empty()
            && (state.batchPool.get() != pool.get() || state.batchMaskPso != maskPipeline)) {
            flushMaskBatch(&list, state);
        }
        state.batchPool    = std::move(pool);
        state.batchMaskPso = maskPipeline;
        state.batchDraws.push_back({
            state.scissor,
            state.vsCbv,
            effectivePsCbv,
            state.vb0,
            state.ib,
            static_cast<UINT>(owner.colorIndex + 1u),
            indices,
            start,
            base,
            first
        });
        return;
    }

    // Immediate unbatched fallback if prerequisite bindings weren't captured cleanly.
    flushMaskBatch(&list, state);
    const RecordingMaskGuard guard;
    if (effectivePsCbv != state.psCbv && state.psCbv != 0) {
        gNativeSetCbv(&list, kFragmentUniformSlot, effectivePsCbv);
    }
    const auto maskRtv = pool->mask.coverageRtv();
    const auto maskDsv = pool->mask.depthDsv();
    gNativeSetTargets(&list, 1, &maskRtv, FALSE, &maskDsv);
    gNativeSetStencil(&list, static_cast<UINT>(owner.colorIndex + 1u));
    gNativeSetPipeline(&list, maskPipeline);
    gNativeDrawIndexed(&list, indices, 1, start, base, first);
    gNativeSetPipeline(&list, state.material);
    gNativeSetTargets(&list, 1, &state.color, FALSE, &state.depth);
    gNativeSetStencil(&list, state.stencil);
    if (effectivePsCbv != state.psCbv && state.psCbv != 0) {
        gNativeSetCbv(&list, kFragmentUniformSlot, state.psCbv);
    }
}

void recordCloudGeometry(
    ID3D12GraphicsCommandList&     list,
    CommandListState&              state,
    UINT                           start,
    INT                            base,
    UINT                           first,
    ArenaSnapshot const*           arena,
    D3D12_GPU_VIRTUAL_ADDRESS      vsUniforms,
    std::span<CloudIndexRun const> runs
) {
    for (auto const& run : runs) {
        std::optional<ModelOwner> owner;
        {
            std::lock_guard lock(gMatrixMutex);
            const auto      it = gSelectedActors.find(run.actorId);
            if (it != gSelectedActors.end() && it->second.runtimeId == run.runtimeId
                && it->second.coverage == ModelCoverage::AreaEffectCloud) {
                owner = ModelOwner{run.actorId, it->second.colorIndex, ModelCoverage::AreaEffectCloud};
            }
        }
        if (owner) {
            recordOutlineGeometry(list, state, run.count, start + run.first, base, first, arena, vsUniforms, *owner, {});
        }
    }
}

void onResolveSurface(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            source,
    ID3D12Resource&            destination,
    D3D12_RESOURCE_DESC const& srcDesc
) {
    std::lock_guard lock(gMaskMutex);
    gSawMsaaResolveThisFrame = true;
    if (auto* pool = pendingSurfaceLocked(source, srcDesc)) {
        compositeFrameLocked(list, destination, D3D12_RESOURCE_STATE_RESOLVE_DEST, *pool);
        return;
    }
    if (srcDesc.Width >= 256 && srcDesc.Height >= 256 && hasPendingBlocksLocked()) {
        if (auto* pool = acquireBlockSurfaceLocked(list, source, srcDesc)) {
            compositeFrameLocked(list, destination, D3D12_RESOURCE_STATE_RESOLVE_DEST, *pool);
        }
    }
}

void onPresentBarrier(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            resource,
    D3D12_RESOURCE_DESC const& desc
) {
    std::lock_guard lock(gMaskMutex);
    const bool      hadMsaaResolve = std::exchange(gSawMsaaResolveThisFrame, false);
    if (auto* pool = pendingSurfaceLocked(resource, desc)) {
        compositeFrameLocked(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET, *pool);
        return;
    }
    if (!hadMsaaResolve && desc.Width >= 256 && desc.Height >= 256 && hasPendingBlocksLocked()) {
        if (auto* pool = acquireBlockSurfaceLocked(list, resource, desc)) {
            compositeFrameLocked(list, resource, D3D12_RESOURCE_STATE_RENDER_TARGET, *pool);
        }
    }
}

void onCreateRtv(ID3D12Device* device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE target) {
    std::lock_guard lock(gMaskMutex);
    if (resource) {
        const auto desc = resource->GetDesc();
        if (desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) {
            gSceneViews.insert_or_assign(target.ptr, SceneView{device, resource, desc});
            return;
        }
    }
    gSceneViews.erase(target.ptr);
}

void onExecuteCommandLists(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists) {
    std::lock_guard lock(gMaskMutex);
    const auto      now = std::chrono::steady_clock::now();
    for (auto& [surface, poolPtr] : gSurfaces) {
        (void)surface;
        auto& pool = *poolPtr;
        bool  used = false;
        for (UINT index = 0; index < count; ++index) {
            used = pool.recorded.erase(lists[index]) != 0 || used;
        }
        if (!used) continue;
        pool.lastUse     = now;
        auto& completion = pool.submitted[queue];
        if (!completion.fence) {
            ComPtr<ID3D12Device> device;
            if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))
                || FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&completion.fence)))) {
                continue;
            }
        }
        if (FAILED(queue->Signal(completion.fence.Get(), ++completion.value))) completion.fence.Reset();
    }

    std::erase_if(gSurfaces, [now](auto const& entry) {
        auto const& pool = *entry.second;
        if (!pool.recorded.empty() || now - pool.lastUse < std::chrono::seconds(2)) return false;
        return std::ranges::all_of(pool.submitted, [](auto const& signal) {
            auto const& completion = signal.second;
            return completion.fence && completion.fence->GetCompletedValue() >= completion.value;
        });
    });
}

void clearRendererState() {
    {
        std::lock_guard lock(gMatrixMutex);
        gSelectedActors.clear();
        gPendingBlockFrame.reset();
        gActiveModelTable = std::make_shared<ActiveModelTable const>();
        gModelTableGeneration.fetch_add(1, std::memory_order_release);
    }
    {
        std::lock_guard lock(gMaskMutex);
        gSurfaces.clear();
        gSceneViews.clear();
        gSawMsaaResolveThisFrame = false;
        gLastCompositeCount      = 0;
        gLastBlockCompositeCount = 0;
    }
    {
        std::lock_guard lock(gMaterialMutex);
        gClones.clear();
        gMaterialRevision.fetch_add(1, std::memory_order_release);
    }
}

} // namespace detail
} // namespace glow::render
