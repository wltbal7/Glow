#pragma once

#include "render/GlowMaskPass.h"
#include "render/GlowMaskTypes.h"

#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace glow::render::detail {

inline constexpr DXGI_FORMAT kSceneFormat            = DXGI_FORMAT_R8G8B8A8_UNORM;
inline constexpr UINT64      kUniformArenaBytes      = 83885056;
inline constexpr UINT64      kFragmentUniformBytes   = 288;
inline constexpr UINT64      kCameraDitherOffset     = 240;
inline constexpr UINT        kVertexUniformSlot      = 2;
inline constexpr UINT        kFragmentUniformSlot    = 3;

struct MaskPipeline {
    Microsoft::WRL::ComPtr<ID3D12PipelineState> state;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> solidShell;
    ID3D12Device*                               device{};
    DXGI_SAMPLE_DESC                            sceneSampling{};
    bool                                        reverseDepth{};
    size_t                                      modelOffset{};
    bool                                        wardenBioluminescence{};
    bool                                        cloud{};
    bool                                        cameraDither{};
};

struct SubmittedWork {
    Microsoft::WRL::ComPtr<ID3D12Fence> fence;
    UINT64                              value{};
};

/// Per-frame persistently mapped UPLOAD ring for camera-dither-cleared FragmentUniforms (288 bytes -> 512-byte slots).
class UnditheredCbvRing {
public:
    static constexpr UINT64 kSlotStride = 512;
    static constexpr UINT64 kSlotCount  = 1024;

    ~UnditheredCbvRing();

    D3D12_GPU_VIRTUAL_ADDRESS allocate(ID3D12Device& device, std::span<std::byte const> fragmentBytes);

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> mBuffer;
    std::byte*                             mMapped{};
    D3D12_GPU_VIRTUAL_ADDRESS              mGpuBase{};
    UINT64                                 mNextSlot{};
    bool                                   mFailed{};
};

struct FrameMasks {
    Microsoft::WRL::ComPtr<ID3D12Device>                                   device;
    UnditheredCbvRing                                                      ditherRing;
    std::unordered_map<ID3D12PipelineState*, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>                           compositeTarget;
    GlowMaskPass                                                           mask;
    std::array<std::optional<int64_t>, GlowMaskPass::kMaxOwners>           owners{};
    std::optional<std::array<float, 2>>                                    widthProjection;
    std::atomic<uint64_t>                                                  epoch{1};
    bool                                                                   clearForDrawing{};
    bool                                                                   reverseDepth{};
    std::unordered_set<ID3D12CommandList*>                                 recorded;
    std::unordered_map<ID3D12CommandQueue*, SubmittedWork>                 submitted;
    ID3D12Resource*                                                        sceneTarget{};
    std::chrono::steady_clock::time_point                                  lastUse{};
};

struct QueuedMaskDraw {
    D3D12_RECT                scissor{};
    D3D12_GPU_VIRTUAL_ADDRESS vsCbv{};
    D3D12_GPU_VIRTUAL_ADDRESS psCbv{};
    D3D12_VERTEX_BUFFER_VIEW  vb0{};
    D3D12_INDEX_BUFFER_VIEW   ib{};
    UINT                      stencil{};
    UINT                      indices{};
    UINT                      start{};
    INT                       base{};
    UINT                      first{};
};

struct CommandListState {
    ID3D12PipelineState*        material{};
    D3D12_CPU_DESCRIPTOR_HANDLE color{};
    D3D12_CPU_DESCRIPTOR_HANDLE depth{};
    D3D12_VIEWPORT              viewport{};
    UINT                        stencil{};
    D3D12_RECT                  scissor{};
    bool                        hasScissor{};
    D3D12_GPU_VIRTUAL_ADDRESS   vsCbv{};
    D3D12_GPU_VIRTUAL_ADDRESS   psCbv{};
    D3D12_VERTEX_BUFFER_VIEW    vb0{};
    bool                        hasVb0{};
    bool                        hasExtraVbSlots{};
    D3D12_INDEX_BUFFER_VIEW     ib{};
    bool                        hasIb{};

    // Cached PSO -> cloned MaskPipeline lookup
    ID3D12PipelineState*                cachedMaterial{};
    uint64_t                            cachedRevision{};
    std::shared_ptr<MaskPipeline const> outlineMaterial;

    // Cached surface lookup for the current OMSetRenderTargets binding
    std::shared_ptr<FrameMasks> cachedPool;
    ID3D12PipelineState*        cachedMaskPso{};
    uint64_t                    cachedPoolEpoch{};
    std::array<uint64_t, 4>     cachedRegisteredOwners{};

    // Pending coalesced mask draw batch on this command list
    std::shared_ptr<FrameMasks> batchPool;
    ID3D12PipelineState*        batchMaskPso{};
    std::vector<QueuedMaskDraw> batchDraws;

    void clearPipelineAndBindings() noexcept {
        material        = nullptr;
        color           = {};
        depth           = {};
        viewport        = {};
        stencil         = 0;
        scissor         = {};
        hasScissor      = false;
        vsCbv           = 0;
        psCbv           = 0;
        vb0             = {};
        hasVb0          = false;
        hasExtraVbSlots = false;
        ib              = {};
        hasIb           = false;
        cachedPool.reset();
        cachedMaskPso   = nullptr;
        cachedPoolEpoch = 0;
        cachedRegisteredOwners.fill(0);
    }

    void invalidateCachedPool() noexcept {
        cachedPool.reset();
        cachedMaskPso   = nullptr;
        cachedPoolEpoch = 0;
        cachedRegisteredOwners.fill(0);
    }
};

struct ArenaSnapshot {
    Microsoft::WRL::ComPtr<ID3D12Device>   device;
    Microsoft::WRL::ComPtr<ID3D12Resource> resource;
    D3D12_GPU_VIRTUAL_ADDRESS              start{};
    unsigned char const*                   bytes{};

    ~ArenaSnapshot() {
        if (resource && bytes) {
            D3D12_RANGE noWrite{};
            resource->Unmap(0, &noWrite);
        }
    }
};

// Native D3D12 methods stored by GlowD3D12Hooks and called directly by GlowMaskRenderer during batch flush.
using NativeSetPipeline = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using NativeSetTargets  = void(STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList*,
    UINT,
    D3D12_CPU_DESCRIPTOR_HANDLE const*,
    BOOL,
    D3D12_CPU_DESCRIPTOR_HANDLE const*
);
using NativeSetStencil       = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT);
using NativeSetScissor       = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_RECT const*);
using NativeSetCbv           = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
using NativeSetVertexBuffers =
    void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, D3D12_VERTEX_BUFFER_VIEW const*);
using NativeSetIndexBuffer = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, D3D12_INDEX_BUFFER_VIEW const*);
using NativeDrawIndexed    = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT, INT, UINT);
using NativeCreatePso =
    HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, D3D12_GRAPHICS_PIPELINE_STATE_DESC const*, REFIID, void**);

inline NativeSetPipeline      gNativeSetPipeline{};
inline NativeSetTargets       gNativeSetTargets{};
inline NativeSetStencil       gNativeSetStencil{};
inline NativeSetScissor       gNativeSetScissor{};
inline NativeSetCbv           gNativeSetCbv{};
inline NativeSetVertexBuffers gNativeSetVertexBuffers{};
inline NativeSetIndexBuffer   gNativeSetIndexBuffer{};
inline NativeDrawIndexed      gNativeDrawIndexed{};
inline NativeCreatePso        gNativeCreatePipeline{};

inline thread_local bool gRecordingMask{};

struct RecordingMaskGuard {
    bool previous;
    RecordingMaskGuard() noexcept : previous(gRecordingMask) { gRecordingMask = true; }
    ~RecordingMaskGuard() { gRecordingMask = previous; }
};

// Renderer functions called by GlowD3D12Hooks
void onCreatePipeline(
    ID3D12Device*                           device,
    D3D12_GRAPHICS_PIPELINE_STATE_DESC const* scene,
    ID3D12PipelineState*                    result
);
void onPipelineDestroyedOrReclaimed(ID3D12PipelineState* pso);
MaskPipeline const* resolveMaterialBinding(CommandListState& state);

std::shared_ptr<ActiveModelTable const> currentModelTableSnapshot(uint64_t& cachedGeneration);
std::array<float, 2> computeWidthProjection(
    ArenaSnapshot const*      arena,
    ID3D12Device*             device,
    D3D12_GPU_VIRTUAL_ADDRESS binding,
    float                     height,
    bool                      reverseDepth,
    bool                      viewProjection
);

void flushMaskBatch(ID3D12GraphicsCommandList* list, CommandListState& state);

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
);

void recordCloudGeometry(
    ID3D12GraphicsCommandList&     list,
    CommandListState&              state,
    UINT                           start,
    INT                            base,
    UINT                           first,
    ArenaSnapshot const*           arena,
    D3D12_GPU_VIRTUAL_ADDRESS      vsUniforms,
    std::span<CloudIndexRun const> runs
);

void onResolveSurface(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            source,
    ID3D12Resource&            destination,
    D3D12_RESOURCE_DESC const& srcDesc
);
void onPresentBarrier(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            resource,
    D3D12_RESOURCE_DESC const& desc
);
void onCreateRtv(ID3D12Device* device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE target);
void onExecuteCommandLists(ID3D12CommandQueue* queue, UINT count, ID3D12CommandList* const* lists);
void clearRendererState();

} // namespace glow::render::detail
