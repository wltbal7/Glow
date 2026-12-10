#include "render/GlowCloudOutline.h"

#include "ll/api/memory/Hook.h"
#include "mc/client/gui/screens/ScreenContext.h"
#include "mc/client/particlesystem/particle/ParticleEmitterActual.h"
#include "mc/client/particlesystem/particle/ParticleRenderData.h"
#include "mc/client/particlesystem/particle/ParticleRenderer.h"
#include "mc/client/renderer/Tessellator.h"
#include "mc/deps/minecraft_renderer/renderer/Mesh.h"
#include "mc/legacy/ActorRuntimeID.h"
#include "mc/world/actor/AreaEffectCloud.h"

#include <DirectXPackedVector.h>
#include <Windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <unordered_map>
#include <utility>

namespace glow::render {
namespace {

using Emitter        = ParticleSystem::ParticleEmitterActual;
using Clock          = std::chrono::steady_clock;
using PackedPosition = std::array<uint16_t, 3>;

constexpr unsigned kLingeringParticle = 662672010;
constexpr size_t   kVertexStride      = 16;
constexpr size_t   kVerticesPerQuad   = 4;
constexpr size_t   kIndicesPerQuad    = 6;
constexpr size_t   kMaximumQuads      = 16'384;
constexpr size_t   kQueuedMeshes      = 24;
constexpr size_t   kQueuedUploads     = 64;

struct CloudActor {
    int64_t  id{};
    uint64_t runtimeId{};
    Vec3     position{};
};

struct Emission {
    CloudActor        actor;
    Clock::time_point observed;
};

struct ParticleView {
    ParticleRenderer const&                renderer;
    ParticleRenderData const&              data;
    Vec3 const&                            camera;
    std::vector<std::optional<CloudActor>> owners;
};

struct CloudMesh {
    std::vector<PackedPosition> positions;
    std::vector<CloudIndexRun>  runs;
};

struct CloudUpload {
    uint64_t                         address{};
    size_t                           bytes{};
    std::shared_ptr<CloudMesh const> mesh;
};

std::mutex                                                                            gOwnershipMutex;
std::unordered_map<Emitter*, Emission>                                                gEmissions;
std::unordered_map<ParticleRenderData const*, std::vector<std::optional<CloudActor>>> gExtracted;
unsigned                                                                              gEmitterCreations{};
thread_local CloudActor const*                                                        tlCloudTick{};
thread_local ParticleView const*                                                      tlParticleView{};

std::mutex                                   gUploadsMutex;
std::deque<std::shared_ptr<CloudMesh const>> gMeshes;
std::deque<CloudUpload>                      gUploads;
std::atomic_bool                             gActive;
std::atomic_bool                             gLoggedMesh;
std::atomic_bool                             gLoggedUpload;

using ResetEmitter = void (*)(Emitter*, bool);
ResetEmitter gNativeReset{};
void*        gResetTarget{};

void resetEmitter(Emitter* emitter, bool firstTime) {
    const auto image = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (firstTime && reinterpret_cast<uintptr_t>(_ReturnAddress()) == image + 0x6b58cb3) {
        std::lock_guard lock(gOwnershipMutex);
        const auto      now = Clock::now();
        gEmissions.erase(emitter);
        if (tlCloudTick && emitter->mEffectName->getString() == "minecraft:mobspell_lingering") {
            gEmissions.emplace(emitter, Emission{*tlCloudTick, now});
        }
        if (++gEmitterCreations % 256 == 0) {
            std::erase_if(gEmissions, [now](auto const& entry) {
                return now - entry.second.observed > std::chrono::seconds(20);
            });
        }
    }
    gNativeReset(emitter, firstTime);
}

bool installEmitterReset() {
    constexpr uintptr_t     resetRva = 0x6b45780;
    constexpr unsigned char prefix[]{
        0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0xb0, 0, 0, 0
    };
    const auto               game = GetModuleHandleW(nullptr);
    auto* const              code = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(game) + resetRva);
    MEMORY_BASIC_INFORMATION region{};
    if (!VirtualQuery(code, &region, sizeof(region)) || region.AllocationBase != game || region.State != MEM_COMMIT
        || (region.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || std::memcmp(code, prefix, sizeof(prefix)) != 0) {
        return false;
    }
    if (ll::memory::hook(
            code,
            ll::memory::toFuncPtr(&resetEmitter),
            reinterpret_cast<ll::memory::FuncPtr*>(&gNativeReset),
            ll::memory::HookPriority::Normal
        ) != 0) {
        return false;
    }
    gResetTarget = code;
    return true;
}

LL_TYPE_INSTANCE_HOOK(
    CloudTick,
    ll::memory::HookPriority::Normal,
    AreaEffectCloud,
    &AreaEffectCloud::$normalTick,
    void
) {
    const CloudActor owner{getOrCreateUniqueID().rawID, getRuntimeID().rawID, getPosition()};
    const auto*      previous = std::exchange(tlCloudTick, &owner);
    origin();
    tlCloudTick = previous;
}

LL_TYPE_INSTANCE_HOOK(
    ExtractCloudParticles,
    ll::memory::HookPriority::Normal,
    Emitter,
    &Emitter::$extractForRendering,
    void,
    ParticleRenderData& data,
    float               partialTicks
) {
    const auto begin = data.mParticles->size();
    origin(data, partialTicks);
    const auto end = data.mParticles->size();
    if (!gActive.load(std::memory_order_relaxed) || begin == end) return;
    std::lock_guard           lock(gOwnershipMutex);
    auto                      entry   = gExtracted.find(&data);
    auto                      emitter = gEmissions.find(this);
    std::optional<CloudActor> owner;
    if (emitter != gEmissions.end() && mEffectName->getString() == "minecraft:mobspell_lingering") {
        owner                    = emitter->second.actor;
        emitter->second.observed = Clock::now();
    }
    if (entry == gExtracted.end()) {
        if (!owner) return;
        if (gExtracted.size() >= 8) gExtracted.clear();
        entry = gExtracted.try_emplace(&data).first;
    }
    auto& ranges = entry->second;
    if (!begin || begin < ranges.size()) ranges.clear();
    ranges.resize(begin);
    ranges.resize(end, owner);
}

LL_TYPE_INSTANCE_HOOK(
    RenderCloudParticles,
    ll::memory::HookPriority::Normal,
    ParticleRenderer,
    &ParticleRenderer::renderParticles,
    void,
    ScreenContext&            screen,
    Vec3 const&               target,
    Vec3 const&               camera,
    ParticleRenderData const& data
) {
    if (!gActive.load(std::memory_order_relaxed)) {
        origin(screen, target, camera, data);
        return;
    }
    ParticleView view{*this, data, camera, {}};
    {
        std::lock_guard lock(gOwnershipMutex);
        const auto      entry = gExtracted.find(&data);
        if (entry != gExtracted.end()) {
            view.owners = std::move(entry->second);
            gExtracted.erase(entry);
        }
    }
    const auto* previous = tlParticleView;
    if (!screen.isDrawingUI && !screen.isDrawingFirstPersonObjects && view.owners.size() <= data.mParticles->size()) {
        tlParticleView = &view;
    }
    origin(screen, target, camera, data);
    tlParticleView = previous;
}

void captureCloudMesh(Tessellator const& tessellator) {
    if (!tlParticleView || tlParticleView->owners.empty()) return;
    const auto& view   = *tlParticleView;
    const auto  bucket = view.renderer.mBuckets->find(kLingeringParticle);
    if (bucket == view.renderer.mBuckets->end()) return;
    const auto& order    = bucket->second;
    const auto& vertices = *tessellator.mMeshData->mPositions;
    if (order.empty() || order.size() > kMaximumQuads || vertices.size() != order.size() * kVerticesPerQuad) return;

    const auto& particles = *view.data.mParticles;
    for (size_t quad = 0; quad < order.size(); ++quad) {
        const auto index = order[quad];
        if (index >= particles.size() || particles[index].mParticleType != kLingeringParticle) return;
        const auto&     world  = *particles[index].mWorldPos;
        const size_t    vertex = quad * kVerticesPerQuad;
        const auto      center = (vertices[vertex] + vertices[vertex + 2]) * 0.5f;
        const glm::vec3 expected{world.x - view.camera.x, world.y - view.camera.y, world.z - view.camera.z};
        constexpr float tolerance = 0.003f;
        if (!glm::all(glm::lessThan(glm::abs(center - expected), glm::vec3{tolerance}))) return;
    }

    auto                                         mesh = std::make_shared<CloudMesh>();
    std::map<std::pair<int64_t, uint64_t>, bool> examined;
    bool                                         hasSelectedCloud = false;
    for (size_t quad = 0; quad < order.size(); ++quad) {
        const auto index = order[quad];
        if (index >= view.owners.size() || !view.owners[index]) continue;
        const auto& owner      = *view.owners[index];
        auto [entry, inserted] = examined.try_emplace(std::pair{owner.id, owner.runtimeId}, false);
        if (inserted) {
            entry->second =
                selectCloudOutline(owner.id, owner.runtimeId, owner.position.x, owner.position.y, owner.position.z);
        }
        hasSelectedCloud |= entry->second;
        const auto first = static_cast<unsigned>(quad * kIndicesPerQuad);
        if (!mesh->runs.empty() && mesh->runs.back().actorId == owner.id
            && mesh->runs.back().runtimeId == owner.runtimeId
            && mesh->runs.back().first + mesh->runs.back().count == first) {
            mesh->runs.back().count += kIndicesPerQuad;
        } else {
            mesh->runs.push_back({owner.id, owner.runtimeId, first, kIndicesPerQuad});
        }
    }
    if (!hasSelectedCloud) return;

    mesh->positions.reserve(vertices.size());
    for (auto const& vertex : vertices) {
        mesh->positions.push_back({
            DirectX::PackedVector::XMConvertFloatToHalf(vertex.x),
            DirectX::PackedVector::XMConvertFloatToHalf(vertex.y),
            DirectX::PackedVector::XMConvertFloatToHalf(vertex.z)
        });
    }
    std::lock_guard lock(gUploadsMutex);
    if (!gActive.load(std::memory_order_relaxed)) return;
    if (gMeshes.size() == kQueuedMeshes) gMeshes.pop_front();
    gMeshes.push_back(std::move(mesh));
    if (!gLoggedMesh.exchange(true)) logRender("Glow: prepared the selected cloud's native particle quads");
}

LL_TYPE_INSTANCE_HOOK(
    CaptureCloudMesh,
    ll::memory::HookPriority::Normal,
    Tessellator,
    &Tessellator::end,
    mce::Mesh,
    Tessellator::UploadMode              mode,
    std::string_view                     name,
    SupplementaryFieldAutoGenerationMode fields
) {
    const auto game = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (name == "Particle Tesselator Mesh" && reinterpret_cast<uintptr_t>(_ReturnAddress()) == game + 0x6b5604e) {
        captureCloudMesh(*this);
    }
    return origin(mode, name, fields);
}

bool hasPositions(CloudMesh const& mesh, std::span<std::byte const> source) {
    if (mesh.positions.size() * kVertexStride != source.size()) return false;
    for (size_t vertex = 0; vertex < mesh.positions.size(); ++vertex) {
        if (std::memcmp(mesh.positions[vertex].data(), source.data() + vertex * kVertexStride, sizeof(PackedPosition))
            != 0) {
            return false;
        }
    }
    return true;
}

} // namespace

void setCloudOutlineActive(bool enabled) {
    if (gActive.exchange(enabled) && !enabled) {
        {
            std::lock_guard lock(gOwnershipMutex);
            gExtracted.clear();
        }
        std::lock_guard lock(gUploadsMutex);
        gMeshes.clear();
        gUploads.clear();
    }
}

bool hasCloudOutline() {
    return gActive.load(std::memory_order_relaxed);
}

void trackCloudVertexUpload(uint64_t destination, std::span<std::byte const> source) {
    const auto      bytes = source.size();
    std::lock_guard lock(gUploadsMutex);
    if (!gActive.load(std::memory_order_relaxed)) return;
    std::erase_if(gUploads, [destination, bytes](CloudUpload const& upload) {
        return upload.address < destination + bytes && destination < upload.address + upload.bytes;
    });
    if (bytes % (kVertexStride * kVerticesPerQuad) || bytes > kMaximumQuads * kVertexStride * kVerticesPerQuad) return;

    std::shared_ptr<CloudMesh const> match;
    for (const auto& mesh : gMeshes | std::views::reverse) {
        if (!hasPositions(*mesh, source)) continue;
        if (match && match->runs != mesh->runs) return;
        match = mesh;
    }
    if (!match) return;
    if (gUploads.size() == kQueuedUploads) gUploads.pop_front();
    gUploads.push_back({destination, bytes, std::move(match)});
    if (!gLoggedUpload.exchange(true)) logRender("Glow: matched particle upload to the original mesh positions");
}

std::vector<CloudIndexRun> cloudIndexRuns(uint64_t vertexAddress, unsigned indexCount) {
    if (indexCount % kIndicesPerQuad) return {};
    std::lock_guard lock(gUploadsMutex);
    const auto      upload = std::ranges::find(gUploads, vertexAddress, &CloudUpload::address);
    if (upload == gUploads.end() || upload->bytes != (indexCount / kIndicesPerQuad) * kVertexStride * kVerticesPerQuad) {
        return {};
    }
    return upload->mesh->runs;
}

void enableCloudOutline() {
    if (!installEmitterReset()) return;
    auto const tick    = CloudTick::hook();
    auto const extract = ExtractCloudParticles::hook();
    auto const render  = RenderCloudParticles::hook();
    auto const mesh    = CaptureCloudMesh::hook();
    if (tick || extract || render || mesh) {
        disableCloudOutline();
        logRender("Glow: area-effect-cloud render hooks unavailable");
    }
}

void disableCloudOutline() {
    setCloudOutlineActive(false);
    if (!gResetTarget) return;
    CaptureCloudMesh::unhook();
    RenderCloudParticles::unhook();
    ExtractCloudParticles::unhook();
    CloudTick::unhook();
    ll::memory::unhook(gResetTarget, ll::memory::toFuncPtr(&resetEmitter));
    gResetTarget = nullptr;
    std::lock_guard lock(gOwnershipMutex);
    gEmissions.clear();
}

} // namespace glow::render
