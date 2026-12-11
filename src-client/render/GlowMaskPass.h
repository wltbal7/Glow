#pragma once

#include "core/BlockOutline.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <span>

namespace glow::render {

DXGI_FORMAT maskCoverageFormat(ID3D12Device& device, DXGI_FORMAT sceneFormat, DXGI_SAMPLE_DESC samples);

/// 1x direct interior-skipping outline mask + tile worklist + composite pass.
/// Works identically for 1x and MSAA scene targets without allocating an MSAA mask or resolve target.
class GlowMaskPass {
public:
    static constexpr uint32_t kMaxOwners        = 254;
    static constexpr uint32_t kPaletteSlots     = 8;
    static constexpr uint32_t kBlockUploadSlots = kPaletteSlots;

    GlowMaskPass() = default;
    ~GlowMaskPass();

    GlowMaskPass(GlowMaskPass const&)            = delete;
    GlowMaskPass& operator=(GlowMaskPass const&) = delete;
    GlowMaskPass(GlowMaskPass&&) noexcept;
    GlowMaskPass& operator=(GlowMaskPass&&) noexcept;

    struct BlockMaskDraw {
        UINT stencilRef{};
        UINT startIndex{};
        UINT indexCount{};
    };

    HRESULT initialize(
        ID3D12Device&                              device,
        UINT                                       width,
        UINT                                       height,
        DXGI_FORMAT                                sceneFormat,
        bool                                       reverseDepth,
        D3D12_SHADER_BYTECODE                      fullscreenVertex,
        D3D12_SHADER_BYTECODE                      tilesPixel,
        D3D12_SHADER_BYTECODE                      queueTilesCompute,
        D3D12_SHADER_BYTECODE                      outlineTileVertex,
        std::array<D3D12_SHADER_BYTECODE, 8> const& outlinePixels,
        DXGI_FORMAT                                coverageFormat = DXGI_FORMAT_UNKNOWN,
        D3D12_SHADER_BYTECODE                      blockVertex    = {},
        D3D12_SHADER_BYTECODE                      blockPixel     = {}
    );

    [[nodiscard]] bool ready() const noexcept { return mOutlinePipelines.back().Get() != nullptr; }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE coverageRtv() const noexcept {
        return mRtv ? mRtv->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
    }
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE depthDsv() const noexcept {
        return mDsv ? mDsv->GetCPUDescriptorHandleForHeapStart() : D3D12_CPU_DESCRIPTOR_HANDLE{};
    }
    [[nodiscard]] UINT width() const noexcept { return static_cast<UINT>(mDescription.Width); }
    [[nodiscard]] UINT height() const noexcept { return mDescription.Height; }

    void begin(ID3D12GraphicsCommandList& list, bool reverseDepth) const;
    void clear(ID3D12GraphicsCommandList& list, bool reverseDepth) const;

    void redraw(
        ID3D12GraphicsCommandList&  list,
        ID3D12PipelineState&        maskPipeline,
        ID3D12PipelineState&        scenePipeline,
        D3D12_CPU_DESCRIPTOR_HANDLE sceneTarget,
        D3D12_CPU_DESCRIPTOR_HANDLE sceneDepth,
        UINT                        stencil,
        UINT                        sceneStencil,
        UINT                        indices,
        UINT                        startIndex,
        INT                         baseVertex,
        UINT                        instance
    ) const;

    void composite(
        ID3D12GraphicsCommandList&  list,
        D3D12_CPU_DESCRIPTOR_HANDLE sceneTarget,
        std::span<UINT const, 256>  palette,
        bool                        reverseDepth,
        bool                        darkEdge,
        bool                        halo,
        std::array<float, 2>        widthProjection,
        float                       widthScale    = 1.0f,
        float                       haloIntensity = 1.0f
    ) const;

    bool drawBlockGroups(
        ID3D12GraphicsCommandList&          list,
        ID3D12Device&                       device,
        std::array<float, 16> const&        viewProj,
        std::span<core::BlockVertex const>  vertices,
        std::span<uint32_t const>           indices,
        std::span<BlockMaskDraw const>      draws
    ) const;

private:
    struct BlockUploadSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> vb;
        std::byte*                             vbMapped{};
        UINT64                                 vbCap{};
        Microsoft::WRL::ComPtr<ID3D12Resource> ib;
        std::byte*                             ibMapped{};
        UINT64                                 ibCap{};
        Microsoft::WRL::ComPtr<ID3D12Resource> retiredVb;
        Microsoft::WRL::ComPtr<ID3D12Resource> retiredIb;
    };

    Microsoft::WRL::ComPtr<ID3D12Resource>                mCoverage;
    Microsoft::WRL::ComPtr<ID3D12Resource>                mDepth;
    Microsoft::WRL::ComPtr<ID3D12Resource>                mTiles;
    Microsoft::WRL::ComPtr<ID3D12Resource>                mWorklist;
    Microsoft::WRL::ComPtr<ID3D12Resource>                mEmptyDraw;
    Microsoft::WRL::ComPtr<ID3D12Resource>                mPaletteUpload;
    std::byte*                                            mPaletteMapped{};
    mutable UINT                                          mPaletteSlot{};
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>          mRtv;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>          mDsv;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>          mSrv;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>              mTileRoot;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>              mQueueTilesRoot;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>              mOutlineRoot;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>              mBlockRoot;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>              mTilePipeline;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>              mQueueTilesPipeline;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 8> mOutlinePipelines;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>              mBlockPipeline;
    mutable std::array<BlockUploadSlot, kBlockUploadSlots>   mBlockSlots;
    mutable UINT                                             mBlockSlot{};
    Microsoft::WRL::ComPtr<ID3D12CommandSignature>           mDrawTiles;
    D3D12_CPU_DESCRIPTOR_HANDLE                           mTileTarget{};
    D3D12_GPU_DESCRIPTOR_HANDLE                           mCompositeView{};
    D3D12_GPU_DESCRIPTOR_HANDLE                           mTileInputView{};
    D3D12_GPU_DESCRIPTOR_HANDLE                           mTileMapView{};
    D3D12_RESOURCE_DESC                                   mDescription{};
};

} // namespace glow::render
