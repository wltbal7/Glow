#include "render/GlowCloudOutline.h"
#include "render/GlowMaskInternal.h"

#include <fmt/format.h>
#include <intrin.h>
#include <smmintrin.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>

namespace glow::render {
namespace {

using Microsoft::WRL::ComPtr;
using namespace glow::render::detail;

std::atomic_bool gSelectedActive{false};
std::atomic_bool gMaskOnlyDraws{false};

std::mutex                               gArenaPublishMutex;
std::atomic<uint64_t>                    gArenaGeneration{1};
std::shared_ptr<ArenaSnapshot const>     gArenaSnapshot;

struct ThreadArenaCache {
    uint64_t                             generation{};
    std::shared_ptr<ArenaSnapshot const> snapshot;
};

struct ThreadModelCache {
    uint64_t                                generation{};
    std::shared_ptr<ActiveModelTable const> table;
};

thread_local ThreadArenaCache                                           tlArena;
thread_local ThreadModelCache                                           tlModels;
thread_local std::unordered_map<ID3D12GraphicsCommandList*, CommandListState> tlStates;
thread_local ID3D12GraphicsCommandList*                                 tlLastList{};
thread_local CommandListState*                                          tlLastState{};
thread_local std::unordered_map<ID3D12GraphicsCommandList*, D3D12_VERTEX_BUFFER_VIEW> tlCloudVbs;

bool detectSse41() noexcept {
    int info[4]{};
    __cpuid(info, 1);
    return (info[2] & (1 << 19)) != 0;
}

const bool gHasSse41 = detectSse41();

#if defined(__clang__)
__attribute__((target("sse4.1")))
#endif
void streamLoadModelMatrix(void const* src, ModelMatrix& dst) noexcept {
    auto const* p = static_cast<__m128i const*>(src);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst.data() + 0), _mm_stream_load_si128(const_cast<__m128i*>(p + 0)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst.data() + 4), _mm_stream_load_si128(const_cast<__m128i*>(p + 1)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst.data() + 8), _mm_stream_load_si128(const_cast<__m128i*>(p + 2)));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst.data() + 12), _mm_stream_load_si128(const_cast<__m128i*>(p + 3)));
}

void readModelMatrix(void const* src, ModelMatrix& dst) noexcept {
    if (gHasSse41 && (reinterpret_cast<uintptr_t>(src) & 15u) == 0u) {
        streamLoadModelMatrix(src, dst);
    } else {
        std::memcpy(dst.data(), src, sizeof(ModelMatrix));
    }
}

CommandListState& getState(ID3D12GraphicsCommandList* list) {
    if (tlLastList == list && tlLastState) return *tlLastState;
    auto& state = tlStates[list];
    tlLastList  = list;
    tlLastState = &state;
    return state;
}

ArenaSnapshot const* getArenaSnapshot() {
    const uint64_t gen = gArenaGeneration.load(std::memory_order_acquire);
    if (tlArena.generation != gen) {
        std::lock_guard lock(gArenaPublishMutex);
        tlArena.snapshot   = gArenaSnapshot;
        tlArena.generation = gArenaGeneration.load(std::memory_order_relaxed);
    }
    return tlArena.snapshot.get();
}

ActiveModelTable const* getModelTable() {
    if (auto fresh = currentModelTableSnapshot(tlModels.generation)) {
        tlModels.table = std::move(fresh);
    }
    return tlModels.table.get();
}

void observeArena(ID3D12Resource& source) {
    auto const* existing = getArenaSnapshot();
    if (existing && existing->resource.Get() == &source) return;

    const auto desc = source.GetDesc();
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width != kUniformArenaBytes) return;

    ComPtr<ID3D12Device> device;
    if (FAILED(source.GetDevice(IID_PPV_ARGS(&device)))) return;
    const auto gpu = source.GetGPUVirtualAddress();
    if (!gpu) return;

    std::lock_guard lock(gArenaPublishMutex);
    if (gArenaSnapshot && gArenaSnapshot->resource.Get() == &source) return;

    const D3D12_RANGE read{0, static_cast<SIZE_T>(desc.Width)};
    void*             mapped{};
    if (FAILED(source.Map(0, &read, &mapped)) || !mapped) return;

    auto next      = std::make_shared<ArenaSnapshot>();
    next->device   = std::move(device);
    next->resource = ComPtr<ID3D12Resource>(&source);
    next->start    = gpu;
    next->bytes    = static_cast<unsigned char const*>(mapped);
    gArenaSnapshot = std::move(next);
    gArenaGeneration.fetch_add(1, std::memory_order_release);
    logRender(fmt::format("Glow D3D12: mapped RenderDragon's {} byte upload arena", desc.Width));
}

bool handleDrawIndexed(
    ID3D12GraphicsCommandList* list,
    UINT                       indices,
    UINT                       instances,
    UINT                       start,
    INT                        base,
    UINT                       first
) {
    const bool hasSelection = gSelectedActive.load(std::memory_order_acquire);
    if ((!hasSelection && !gMaskOnlyDraws.load(std::memory_order_relaxed)) || instances != 1) return false;

    auto&       state    = getState(list);
    auto const* material = resolveMaterialBinding(state);
    if (!material) return false;

    const auto vs = state.vsCbv;
    if (!vs) return false;

    auto const* arena = getArenaSnapshot();
    if (!arena || arena->device.Get() != material->device || !arena->bytes) return false;

    if (material->cloud) {
        if (hasSelection && hasCloudOutline() && base == 0) {
            const auto vbIt = tlCloudVbs.find(list);
            if (vbIt != tlCloudVbs.end() && (indices % 6u == 0u) && vbIt->second.SizeInBytes >= (indices / 6u) * 64u) {
                const auto runs = cloudIndexRuns(vbIt->second.BufferLocation, indices);
                if (!runs.empty()) recordCloudGeometry(*list, state, start, base, first, arena, vs, runs);
            }
        }
        return false;
    }

    if (vs < arena->start || vs - arena->start > kUniformArenaBytes - material->modelOffset - sizeof(ModelMatrix)) {
        return false;
    }

    ModelMatrix model{};
    readModelMatrix(arena->bytes + (vs - arena->start) + material->modelOffset, model);

    if (hasSelection) {
        if (auto const* table = getModelTable(); table && !table->empty()) {
            if (auto const owner = table->find(model)) {
                std::span<std::byte const> psBytes;
                if (material->cameraDither && state.psCbv >= arena->start
                    && state.psCbv - arena->start <= kUniformArenaBytes - kFragmentUniformBytes) {
                    const auto psOffset = state.psCbv - arena->start;
                    float      dither{};
                    std::memcpy(&dither, arena->bytes + psOffset + kCameraDitherOffset, sizeof(dither));
                    if (dither != 0.0f && std::isfinite(dither)) {
                        psBytes = {
                            reinterpret_cast<std::byte const*>(arena->bytes + psOffset),
                            static_cast<size_t>(kFragmentUniformBytes)
                        };
                    }
                }
                recordOutlineGeometry(*list, state, indices, start, base, first, arena, vs, *owner, psBytes);
            }
        }
    }

    return model[15] == kMaskOnlyModelW;
}

// --- D3D12 Hook Functions ---

using HookClose          = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*);
using HookReset          = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*, ID3D12PipelineState*);
using HookClearState     = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using HookCopyBuffer     = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64, UINT64);
using HookResolve        = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12Resource*, UINT, ID3D12Resource*, UINT, DXGI_FORMAT);
using HookSetViewports   = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_VIEWPORT const*);
using HookBarriers       = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_RESOURCE_BARRIER const*);
using HookCreateRtv      = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*, D3D12_RENDER_TARGET_VIEW_DESC const*, D3D12_CPU_DESCRIPTOR_HANDLE);
using HookExecuteLists   = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

HookClose        gNativeClose{};
HookReset        gNativeReset{};
HookClearState   gNativeClearState{};
HookCopyBuffer   gNativeCopyBuffer{};
HookResolve      gNativeResolve{};
HookSetViewports gNativeSetViewports{};
HookBarriers     gNativeBarriers{};
HookCreateRtv    gNativeCreateRtv{};
HookExecuteLists gNativeExecuteLists{};

struct HookSlot {
    void* target{};
    void* detour{};
};
std::vector<HookSlot> gInstalledHooks;

HRESULT STDMETHODCALLTYPE hookCreatePipeline(
    ID3D12Device*                             device,
    D3D12_GRAPHICS_PIPELINE_STATE_DESC const* scene,
    REFIID                                    iid,
    void**                                    result
) {
    const auto status = gNativeCreatePipeline(device, scene, iid, result);
    if (gRecordingMask || FAILED(status) || !result || !*result || iid != __uuidof(ID3D12PipelineState) || !scene) {
        return status;
    }
    auto* const pso = static_cast<ID3D12PipelineState*>(*result);
    onPipelineDestroyedOrReclaimed(pso);
    onCreatePipeline(device, scene, pso);
    return status;
}

void STDMETHODCALLTYPE hookCreateRtv(
    ID3D12Device*                        device,
    ID3D12Resource*                      resource,
    D3D12_RENDER_TARGET_VIEW_DESC const* description,
    D3D12_CPU_DESCRIPTOR_HANDLE          target
) {
    gNativeCreateRtv(device, resource, description, target);
    if (!gRecordingMask) onCreateRtv(device, resource, target);
}

void STDMETHODCALLTYPE hookExecuteLists(
    ID3D12CommandQueue*         queue,
    UINT                        count,
    ID3D12CommandList* const*   lists
) {
    gNativeExecuteLists(queue, count, lists);
    if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
        onExecuteCommandLists(queue, count, lists);
    }
}

void STDMETHODCALLTYPE hookDrawIndexed(
    ID3D12GraphicsCommandList* list,
    UINT                       indices,
    UINT                       instances,
    UINT                       start,
    INT                        base,
    UINT                       first
) {
    if (!gRecordingMask && handleDrawIndexed(list, indices, instances, start, base, first)) return;
    gNativeDrawIndexed(list, indices, instances, start, base, first);
}

HRESULT STDMETHODCALLTYPE hookClose(ID3D12GraphicsCommandList* list) {
    if (!gRecordingMask) {
        auto it = tlStates.find(list);
        if (it != tlStates.end()) {
            flushMaskBatch(list, it->second);
            tlStates.erase(it);
        }
        if (tlLastList == list) {
            tlLastList  = nullptr;
            tlLastState = nullptr;
        }
        tlCloudVbs.erase(list);
    }
    return gNativeClose(list);
}

HRESULT STDMETHODCALLTYPE hookReset(
    ID3D12GraphicsCommandList* list,
    ID3D12CommandAllocator*    allocator,
    ID3D12PipelineState*       initialState
) {
    if (!gRecordingMask) {
        auto it = tlStates.find(list);
        if (it != tlStates.end()) {
            it->second.batchDraws.clear();
            it->second.batchPool.reset();
            it->second.batchMaskPso = nullptr;
            it->second.clearPipelineAndBindings();
            it->second.material = initialState;
        }
        tlCloudVbs.erase(list);
    }
    return gNativeReset(list, allocator, initialState);
}

void STDMETHODCALLTYPE hookClearState(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        flushMaskBatch(list, state);
        state.clearPipelineAndBindings();
        state.material = pso;
        tlCloudVbs.erase(list);
    }
    gNativeClearState(list, pso);
}

void STDMETHODCALLTYPE hookSetPipeline(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pipeline) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (state.material != pipeline) flushMaskBatch(list, state);
        state.material = pipeline;
    }
    gNativeSetPipeline(list, pipeline);
}

void STDMETHODCALLTYPE hookSetTargets(
    ID3D12GraphicsCommandList*         list,
    UINT                               count,
    D3D12_CPU_DESCRIPTOR_HANDLE const* color,
    BOOL                               contiguous,
    D3D12_CPU_DESCRIPTOR_HANDLE const* depth
) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        flushMaskBatch(list, state);
        state.color = count == 1 && color ? *color : D3D12_CPU_DESCRIPTOR_HANDLE{};
        state.depth = depth ? *depth : D3D12_CPU_DESCRIPTOR_HANDLE{};
        state.invalidateCachedPool();
    }
    gNativeSetTargets(list, count, color, contiguous, depth);
}

void STDMETHODCALLTYPE hookSetViewports(
    ID3D12GraphicsCommandList* list,
    UINT                       count,
    D3D12_VIEWPORT const*      viewports
) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        flushMaskBatch(list, state);
        state.viewport = count == 1 && viewports ? *viewports : D3D12_VIEWPORT{};
    }
    gNativeSetViewports(list, count, viewports);
}

void STDMETHODCALLTYPE hookSetStencil(ID3D12GraphicsCommandList* list, UINT stencil) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (state.stencil != stencil) flushMaskBatch(list, state);
        state.stencil = stencil;
    }
    gNativeSetStencil(list, stencil);
}

void STDMETHODCALLTYPE hookSetScissor(ID3D12GraphicsCommandList* list, UINT count, D3D12_RECT const* rects) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (count == 1 && rects) {
            state.scissor    = *rects;
            state.hasScissor = true;
        } else {
            flushMaskBatch(list, state);
            state.scissor    = {};
            state.hasScissor = false;
        }
    }
    gNativeSetScissor(list, count, rects);
}

void STDMETHODCALLTYPE hookSetCbv(ID3D12GraphicsCommandList* list, UINT slot, D3D12_GPU_VIRTUAL_ADDRESS gpu) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (slot == kVertexUniformSlot) {
            state.vsCbv = gpu;
        } else if (slot == kFragmentUniformSlot) {
            state.psCbv = gpu;
        } else {
            flushMaskBatch(list, state);
        }
    }
    gNativeSetCbv(list, slot, gpu);
}

void STDMETHODCALLTYPE hookSetVertexBuffers(
    ID3D12GraphicsCommandList*      list,
    UINT                            firstSlot,
    UINT                            count,
    D3D12_VERTEX_BUFFER_VIEW const* views
) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (firstSlot == 0 && count) {
            if (hasCloudOutline() && views && views[0].StrideInBytes == 16) tlCloudVbs.insert_or_assign(list, views[0]);
            else tlCloudVbs.erase(list);
        }
        if (firstSlot == 0 && count == 1 && views && !state.hasExtraVbSlots) {
            state.vb0    = views[0];
            state.hasVb0 = true;
        } else {
            flushMaskBatch(list, state);
            if (firstSlot == 0 && count == 0) {
                state.hasVb0          = false;
                state.hasExtraVbSlots = false;
            } else {
                state.hasVb0          = (firstSlot == 0 && count >= 1 && views != nullptr);
                if (state.hasVb0) state.vb0 = views[0];
                state.hasExtraVbSlots = (firstSlot != 0 || count > 1);
            }
        }
    }
    gNativeSetVertexBuffers(list, firstSlot, count, views);
}

void STDMETHODCALLTYPE hookSetIndexBuffer(ID3D12GraphicsCommandList* list, D3D12_INDEX_BUFFER_VIEW const* view) {
    if (!gRecordingMask) {
        auto& state = getState(list);
        if (view) {
            state.ib    = *view;
            state.hasIb = true;
        } else {
            flushMaskBatch(list, state);
            state.ib    = {};
            state.hasIb = false;
        }
    }
    gNativeSetIndexBuffer(list, view);
}

void STDMETHODCALLTYPE hookCopyBuffer(
    ID3D12GraphicsCommandList* list,
    ID3D12Resource*            target,
    UINT64                     targetOffset,
    ID3D12Resource*            source,
    UINT64                     sourceOffset,
    UINT64                     length
) {
    if (!gRecordingMask) {
        flushMaskBatch(list, getState(list));
        if (source) observeArena(*source);
        if (target && source && hasCloudOutline() && length && target->GetDesc().Width == 4194304) {
            if (auto const* arena = getArenaSnapshot();
                arena && arena->resource.Get() == source && sourceOffset <= kUniformArenaBytes
                && length <= kUniformArenaBytes - sourceOffset) {
                if (const auto gpu = target->GetGPUVirtualAddress()) {
                    trackCloudVertexUpload(
                        gpu + targetOffset,
                        {reinterpret_cast<std::byte const*>(arena->bytes + sourceOffset), static_cast<size_t>(length)}
                    );
                }
            }
        }
    }
    gNativeCopyBuffer(list, target, targetOffset, source, sourceOffset, length);
}

void STDMETHODCALLTYPE hookResolve(
    ID3D12GraphicsCommandList* list,
    ID3D12Resource*            destination,
    UINT                       destinationMip,
    ID3D12Resource*            source,
    UINT                       sourceMip,
    DXGI_FORMAT                format
) {
    if (!gRecordingMask) {
        flushMaskBatch(list, getState(list));
    }
    gNativeResolve(list, destination, destinationMip, source, sourceMip, format);
    if (gRecordingMask || !source || !destination || sourceMip || destinationMip || format != kSceneFormat) return;

    const auto src = source->GetDesc();
    const auto dst = destination->GetDesc();
    if (src.SampleDesc.Count <= 1 || dst.SampleDesc.Count != 1 || dst.Width != src.Width || dst.Height != src.Height
        || (dst.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) == 0) {
        return;
    }
    onResolveSurface(*list, *source, *destination, src);
}

void STDMETHODCALLTYPE hookBarriers(
    ID3D12GraphicsCommandList*    list,
    UINT                          count,
    D3D12_RESOURCE_BARRIER const* changes
) {
    if (!gRecordingMask) {
        flushMaskBatch(list, getState(list));

        // Lock-free fast scan: only touch gMaskMutex when a 1x R8G8B8A8_UNORM RT->PRESENT transition appears.
        for (UINT index = 0; index < count; ++index) {
            auto const& change = changes[index];
            if (change.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION
                || change.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) {
                continue;
            }
            auto const& state = change.Transition;
            if (!state.pResource || state.StateBefore != D3D12_RESOURCE_STATE_RENDER_TARGET
                || state.StateAfter != D3D12_RESOURCE_STATE_PRESENT) {
                continue;
            }
            const auto desc = state.pResource->GetDesc();
            if (desc.SampleDesc.Count != 1 || desc.Format != kSceneFormat) continue;
            onPresentBarrier(*list, *state.pResource, desc);
        }
    }
    gNativeBarriers(list, count, changes);
}

template <UINT Slot, class... Args>
struct FlushBoundary {
    using Method = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, Args...);
    static inline Method native{};

    static void STDMETHODCALLTYPE call(ID3D12GraphicsCommandList* list, Args... args) {
        if (!gRecordingMask) flushMaskBatch(list, getState(list));
        native(list, args...);
    }

    static bool install(void** vtable) {
        void* const target = vtable[Slot];
        void*       orig{};
        const auto  status = hookMemory(target, reinterpret_cast<void*>(&call), &orig);
        if (status != 0) {
            logRender(fmt::format("Glow D3D12: boundary slot {} hook failed ({})", Slot, status));
            return false;
        }
        native = reinterpret_cast<Method>(orig);
        gInstalledHooks.push_back({target, reinterpret_cast<void*>(&call)});
        return true;
    }
};

template <class Fn>
bool installSlot(void** vtable, UINT slot, Fn replacement, Fn& original, char const* label) {
    void* const target = vtable[slot];
    void*       orig{};
    const auto  status = hookMemory(target, reinterpret_cast<void*>(replacement), &orig);
    if (status != 0) {
        logRender(fmt::format("Glow D3D12: {} slot {} hook failed ({})", label, slot, status));
        return false;
    }
    original = reinterpret_cast<Fn>(orig);
    gInstalledHooks.push_back({target, reinterpret_cast<void*>(replacement)});
    return true;
}

} // namespace

void setOutlineTraceActive(bool active) {
    gSelectedActive.store(active, std::memory_order_release);
}

void enableMaskOnlyDraws() {
    gMaskOnlyDraws.store(true, std::memory_order_relaxed);
}

bool onNativeDrawIndexed(void* commandList, UINT indices, UINT instances, UINT start, INT base, UINT first) {
    return handleDrawIndexed(static_cast<ID3D12GraphicsCommandList*>(commandList), indices, instances, start, base, first);
}

void installD3D12Hooks(ID3D12Device* device, ID3D12GraphicsCommandList* list) {
    if (!device || !list) return;
    auto** dv = *reinterpret_cast<void***>(device);
    auto** cl = *reinterpret_cast<void***>(list);

    installSlot(dv, 10, &hookCreatePipeline, gNativeCreatePipeline, "device");
    installSlot(dv, 20, &hookCreateRtv, gNativeCreateRtv, "device");

    installSlot(cl, 9, &hookClose, gNativeClose, "cmdlist");
    installSlot(cl, 10, &hookReset, gNativeReset, "cmdlist");
    installSlot(cl, 11, &hookClearState, gNativeClearState, "cmdlist");
    installSlot(cl, 13, &hookDrawIndexed, gNativeDrawIndexed, "cmdlist");
    installSlot(cl, 15, &hookCopyBuffer, gNativeCopyBuffer, "cmdlist");
    installSlot(cl, 19, &hookResolve, gNativeResolve, "cmdlist");
    installSlot(cl, 21, &hookSetViewports, gNativeSetViewports, "cmdlist");
    installSlot(cl, 22, &hookSetScissor, gNativeSetScissor, "cmdlist");
    installSlot(cl, 24, &hookSetStencil, gNativeSetStencil, "cmdlist");
    installSlot(cl, 25, &hookSetPipeline, gNativeSetPipeline, "cmdlist");
    installSlot(cl, 26, &hookBarriers, gNativeBarriers, "cmdlist");
    installSlot(cl, 38, &hookSetCbv, gNativeSetCbv, "cmdlist");
    installSlot(cl, 43, &hookSetIndexBuffer, gNativeSetIndexBuffer, "cmdlist");
    installSlot(cl, 44, &hookSetVertexBuffers, gNativeSetVertexBuffers, "cmdlist");
    installSlot(cl, 46, &hookSetTargets, gNativeSetTargets, "cmdlist");

    // Strict flush boundaries verified against Windows SDK d3d12.h ID3D12GraphicsCommandListVtbl.
    FlushBoundary<12, UINT, UINT, UINT, INT>::install(cl); // DrawInstanced
    FlushBoundary<14, UINT, UINT, UINT>::install(cl);      // Dispatch
    FlushBoundary<16, D3D12_TEXTURE_COPY_LOCATION const*, UINT, UINT, UINT, D3D12_TEXTURE_COPY_LOCATION const*, D3D12_BOX const*>::install(cl); // CopyTextureRegion
    FlushBoundary<17, ID3D12Resource*, ID3D12Resource*>::install(cl); // CopyResource
    FlushBoundary<20, D3D12_PRIMITIVE_TOPOLOGY>::install(cl);         // IASetPrimitiveTopology
    FlushBoundary<23, FLOAT const*>::install(cl);                   // OMSetBlendFactor
    FlushBoundary<27, ID3D12GraphicsCommandList*>::install(cl);       // ExecuteBundle
    FlushBoundary<28, UINT, ID3D12DescriptorHeap* const*>::install(cl); // SetDescriptorHeaps
    FlushBoundary<30, ID3D12RootSignature*>::install(cl);             // SetGraphicsRootSignature
    FlushBoundary<32, UINT, D3D12_GPU_DESCRIPTOR_HANDLE>::install(cl); // SetGraphicsRootDescriptorTable
    FlushBoundary<34, UINT, UINT, UINT>::install(cl);                 // SetGraphicsRoot32BitConstant
    FlushBoundary<36, UINT, UINT, void const*, UINT>::install(cl);    // SetGraphicsRoot32BitConstants
    FlushBoundary<40, UINT, D3D12_GPU_VIRTUAL_ADDRESS>::install(cl);  // SetGraphicsRootShaderResourceView
    FlushBoundary<42, UINT, D3D12_GPU_VIRTUAL_ADDRESS>::install(cl);  // SetGraphicsRootUnorderedAccessView
    FlushBoundary<45, UINT, UINT, D3D12_STREAM_OUTPUT_BUFFER_VIEW const*>::install(cl); // SOSetTargets
    FlushBoundary<47, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CLEAR_FLAGS, FLOAT, UINT8, UINT, D3D12_RECT const*>::install(cl); // ClearDepthStencilView
    FlushBoundary<48, D3D12_CPU_DESCRIPTOR_HANDLE, FLOAT const*, UINT, D3D12_RECT const*>::install(cl); // ClearRenderTargetView
    FlushBoundary<51, ID3D12Resource*, D3D12_DISCARD_REGION const*>::install(cl); // DiscardResource
    FlushBoundary<55, ID3D12Resource*, UINT64, D3D12_PREDICATION_OP>::install(cl); // SetPredication
    FlushBoundary<59, ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64>::install(cl); // ExecuteIndirect

    D3D12_COMMAND_QUEUE_DESC   queueDesc{};
    ComPtr<ID3D12CommandQueue> queue;
    if (SUCCEEDED(device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&queue)))) {
        auto** qv = *reinterpret_cast<void***>(queue.Get());
        installSlot(qv, 10, &hookExecuteLists, gNativeExecuteLists, "queue");
    }

    logRender(fmt::format("Glow D3D12: installed {} hooks (coalesced 1x direct pipeline)", gInstalledHooks.size()));
}

void uninstallD3D12Hooks() {
    gSelectedActive.store(false, std::memory_order_release);
    gMaskOnlyDraws.store(false, std::memory_order_relaxed);
    for (auto it = gInstalledHooks.rbegin(); it != gInstalledHooks.rend(); ++it) {
        unhookMemory(it->target, it->detour);
    }
    gInstalledHooks.clear();

    clearRendererState();

    {
        std::lock_guard lock(gArenaPublishMutex);
        gArenaSnapshot.reset();
        gArenaGeneration.fetch_add(1, std::memory_order_release);
    }
    tlArena = {};
    tlModels = {};
    tlStates.clear();
    tlLastList  = nullptr;
    tlLastState = nullptr;
    tlCloudVbs.clear();
}

} // namespace glow::render
