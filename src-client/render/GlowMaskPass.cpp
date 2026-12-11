#include "render/GlowMaskPass.h"

#include <Windows.h>
#include <d3dcommon.h>

#include <algorithm>
#include <climits>
#include <cstring>
#include <utility>

namespace glow::render {
namespace {

using Microsoft::WRL::ComPtr;

constexpr auto                 tileFormat         = DXGI_FORMAT_R32_UINT;
constexpr UINT                 tileSide           = 8;
constexpr UINT                 tileQueueGroupSide = 8;
constexpr UINT                 paletteStrideBytes = 1024; // 64 * uint4 = 256 UINTs, 256-byte aligned
constexpr auto                 worklistReadState =
    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr D3D12_DRAW_ARGUMENTS emptyTileDraw{6, 0, 0, 0};

void transition(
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

HRESULT createTileBuildPipeline(
    ID3D12Device&                device,
    D3D12_SHADER_BYTECODE        vertex,
    D3D12_SHADER_BYTECODE        pixel,
    ComPtr<ID3D12RootSignature>& root,
    ComPtr<ID3D12PipelineState>& state
) {
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 0, 0};
    D3D12_ROOT_PARAMETER         param{};
    param.ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable  = {1, &range};
    param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC pointClamp{};
    pointClamp.Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    pointClamp.AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    pointClamp.AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    pointClamp.AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    pointClamp.MaxAnisotropy    = 1;
    pointClamp.ComparisonFunc   = D3D12_COMPARISON_FUNC_ALWAYS;
    pointClamp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    const D3D12_ROOT_SIGNATURE_DESC sigDesc{1, &param, 1, &pointClamp, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>                serialized;
    auto hr = D3D12SerializeRootSignature(&sigDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr);
    if (FAILED(hr)) return hr;
    hr = device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature                        = root.Get();
    pso.VS                                    = vertex;
    pso.PS                                    = pixel;
    pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso.SampleMask                            = UINT_MAX;
    pso.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode              = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable       = TRUE;
    pso.DepthStencilState.DepthFunc           = D3D12_COMPARISON_FUNC_ALWAYS;
    pso.PrimitiveTopologyType                 = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets                      = 1;
    pso.RTVFormats[0]                         = tileFormat;
    pso.SampleDesc                            = {1, 0};
    return device.CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&state));
}

HRESULT createTileQueuePipeline(
    ID3D12Device&                   device,
    D3D12_SHADER_BYTECODE           shader,
    ComPtr<ID3D12RootSignature>&    root,
    ComPtr<ID3D12PipelineState>&    pipeline,
    ComPtr<ID3D12CommandSignature>& draw
) {
    const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER         params[3]{};
    params[0].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable  = {1, &range};
    params[1].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants        = {0, 0, 1};
    params[2].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor       = {0, 0};

    const D3D12_ROOT_SIGNATURE_DESC sigDesc{3, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob>                serialized;
    auto hr = D3D12SerializeRootSignature(&sigDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr);
    if (FAILED(hr)) return hr;
    hr = device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;

    D3D12_COMPUTE_PIPELINE_STATE_DESC compute{};
    compute.pRootSignature = root.Get();
    compute.CS             = shader;
    hr                     = device.CreateComputePipelineState(&compute, IID_PPV_ARGS(&pipeline));
    if (FAILED(hr)) return hr;

    D3D12_INDIRECT_ARGUMENT_DESC argument{};
    argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
    const D3D12_COMMAND_SIGNATURE_DESC drawInfo{sizeof(D3D12_DRAW_ARGUMENTS), 1, &argument, 0};
    return device.CreateCommandSignature(&drawInfo, nullptr, IID_PPV_ARGS(&draw));
}

HRESULT createOutlineCompositePipeline(
    ID3D12Device&                device,
    D3D12_SHADER_BYTECODE        vertex,
    D3D12_SHADER_BYTECODE        pixel,
    DXGI_FORMAT                  sceneFormat,
    ComPtr<ID3D12RootSignature>& root,
    ComPtr<ID3D12PipelineState>& state
) {
    if (!root) {
        const D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 3, 0, 0, 0};
        D3D12_ROOT_PARAMETER         params[5]{};
        params[0].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[0].DescriptorTable  = {1, &range};
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[1].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[1].Constants        = {0, 0, 6}; // OutlineParams (b0)
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[2].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[2].Descriptor       = {2, 0}; // OutlinePalette (b2)
        params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        params[3].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_SRV;
        params[3].Descriptor       = {4, 0}; // Worklist (t4)
        params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
        params[4].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[4].Constants        = {1, 0, 2}; // Surface (b1)
        params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        const D3D12_ROOT_SIGNATURE_DESC sigDesc{5, params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob>                serialized;
        auto hr = D3D12SerializeRootSignature(&sigDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr);
        if (FAILED(hr)) return hr;
        hr = device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root));
        if (FAILED(hr)) return hr;
    }

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root.Get();
    pso.VS             = vertex;
    pso.PS             = pixel;
    auto& blend        = pso.BlendState.RenderTarget[0];
    blend.BlendEnable  = TRUE;
    blend.SrcBlend     = D3D12_BLEND_SRC_ALPHA;
    blend.DestBlend    = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp      = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha  = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOpAlpha   = D3D12_BLEND_OP_ADD;
    blend.LogicOp        = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask =
        D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE;
    pso.SampleMask                      = UINT_MAX;
    pso.RasterizerState.FillMode        = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode        = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.DepthClipEnable = TRUE;
    pso.DepthStencilState.DepthFunc     = D3D12_COMPARISON_FUNC_ALWAYS;
    pso.PrimitiveTopologyType           = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets                = 1;
    pso.RTVFormats[0]                   = sceneFormat;
    pso.SampleDesc                      = {1, 0};
    return device.CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&state));
}

HRESULT createBlockMaskPipeline(
    ID3D12Device&                                 device,
    DXGI_FORMAT                                   coverageFormat,
    bool                                          reverseDepth,
    D3D12_SHADER_BYTECODE                         blockVertex,
    D3D12_SHADER_BYTECODE                         blockPixel,
    Microsoft::WRL::ComPtr<ID3D12RootSignature>&  root,
    Microsoft::WRL::ComPtr<ID3D12PipelineState>&  pipeline
) {
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.ShaderRegister = 0;
    param.Constants.RegisterSpace  = 0;
    param.Constants.Num32BitValues = 16;
    param.ShaderVisibility         = D3D12_SHADER_VISIBILITY_VERTEX;

    D3D12_ROOT_SIGNATURE_DESC sigDesc{};
    sigDesc.NumParameters = 1;
    sigDesc.pParameters   = &param;
    sigDesc.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
                          | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
                          | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
                          | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    auto hr = D3D12SerializeRootSignature(&sigDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, nullptr);
    if (FAILED(hr)) return hr;
    hr = device.CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;

    const D3D12_INPUT_ELEMENT_DESC inputLayout{
        "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0
    };
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    pso.pRootSignature = root.Get();
    pso.VS             = blockVertex;
    pso.PS             = blockPixel;
    pso.InputLayout    = {&inputLayout, 1};
    pso.BlendState.AlphaToCoverageEnable        = FALSE;
    pso.BlendState.IndependentBlendEnable       = FALSE;
    auto& blend                                 = pso.BlendState.RenderTarget[0];
    blend.BlendEnable                           = FALSE;
    blend.LogicOpEnable                         = FALSE;
    blend.LogicOp                               = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask                 = D3D12_COLOR_WRITE_ENABLE_ALPHA;
    pso.SampleMask                              = UINT_MAX;
    pso.RasterizerState.FillMode                = D3D12_FILL_MODE_SOLID;
    pso.RasterizerState.CullMode                = D3D12_CULL_MODE_NONE;
    pso.RasterizerState.FrontCounterClockwise   = FALSE;
    pso.RasterizerState.DepthBias               = D3D12_DEFAULT_DEPTH_BIAS;
    pso.RasterizerState.DepthBiasClamp          = D3D12_DEFAULT_DEPTH_BIAS_CLAMP;
    pso.RasterizerState.SlopeScaledDepthBias    = D3D12_DEFAULT_SLOPE_SCALED_DEPTH_BIAS;
    pso.RasterizerState.DepthClipEnable         = TRUE;
    pso.RasterizerState.MultisampleEnable       = FALSE;
    pso.RasterizerState.AntialiasedLineEnable   = FALSE;
    pso.RasterizerState.ForcedSampleCount       = 0;
    pso.RasterizerState.ConservativeRaster      = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
    pso.DepthStencilState.DepthEnable           = TRUE;
    pso.DepthStencilState.DepthWriteMask        = D3D12_DEPTH_WRITE_MASK_ALL;
    pso.DepthStencilState.DepthFunc =
        reverseDepth ? D3D12_COMPARISON_FUNC_GREATER_EQUAL : D3D12_COMPARISON_FUNC_LESS_EQUAL;
    pso.DepthStencilState.StencilEnable         = TRUE;
    pso.DepthStencilState.StencilReadMask       = D3D12_DEFAULT_STENCIL_READ_MASK;
    pso.DepthStencilState.StencilWriteMask      = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    pso.DepthStencilState.FrontFace = pso.DepthStencilState.BackFace = {
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_REPLACE,
        D3D12_COMPARISON_FUNC_ALWAYS
    };
    pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso.NumRenderTargets      = 1;
    pso.RTVFormats[0]         = coverageFormat;
    pso.DSVFormat             = DXGI_FORMAT_D24_UNORM_S8_UINT;
    pso.SampleDesc            = {1, 0};
    return device.CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&pipeline));
}

bool ensureBlockUploadBuffer(
    ID3D12Device&                           device,
    Microsoft::WRL::ComPtr<ID3D12Resource>& buffer,
    std::byte*&                             mapped,
    UINT64&                                 capacity,
    Microsoft::WRL::ComPtr<ID3D12Resource>& retired,
    UINT64                                  requiredBytes
) {
    if (requiredBytes <= capacity && buffer && mapped) return true;
    const UINT64 allocBytes = (std::max)(requiredBytes, (std::max)(capacity * 2ull, UINT64{65536}));
    if (buffer && mapped) {
        const D3D12_RANGE noWrite{};
        buffer->Unmap(0, &noWrite);
        mapped = nullptr;
    }
    retired = std::move(buffer);
    buffer.Reset();
    capacity = 0;

    const D3D12_HEAP_PROPERTIES heap{
        D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1
    };
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width            = allocBytes;
    desc.Height           = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels        = 1;
    desc.SampleDesc       = {1, 0};
    desc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Microsoft::WRL::ComPtr<ID3D12Resource> created;
    if (FAILED(device.CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&created)
        ))) {
        return false;
    }
    void*             ptr{};
    const D3D12_RANGE noRead{};
    if (FAILED(created->Map(0, &noRead, &ptr)) || !ptr) return false;
    buffer   = std::move(created);
    mapped   = static_cast<std::byte*>(ptr);
    capacity = allocBytes;
    return true;
}

} // namespace

GlowMaskPass::~GlowMaskPass() {
    if (mPaletteUpload && mPaletteMapped) {
        D3D12_RANGE noWrite{};
        mPaletteUpload->Unmap(0, &noWrite);
        mPaletteMapped = nullptr;
    }
    for (auto& slot : mBlockSlots) {
        const D3D12_RANGE noWrite{};
        if (slot.vb && slot.vbMapped) {
            slot.vb->Unmap(0, &noWrite);
            slot.vbMapped = nullptr;
        }
        if (slot.ib && slot.ibMapped) {
            slot.ib->Unmap(0, &noWrite);
            slot.ibMapped = nullptr;
        }
    }
}

GlowMaskPass::GlowMaskPass(GlowMaskPass&& other) noexcept
: mCoverage(std::move(other.mCoverage)),
  mDepth(std::move(other.mDepth)),
  mTiles(std::move(other.mTiles)),
  mWorklist(std::move(other.mWorklist)),
  mEmptyDraw(std::move(other.mEmptyDraw)),
  mPaletteUpload(std::move(other.mPaletteUpload)),
  mPaletteMapped(std::exchange(other.mPaletteMapped, nullptr)),
  mPaletteSlot(std::exchange(other.mPaletteSlot, 0u)),
  mRtv(std::move(other.mRtv)),
  mDsv(std::move(other.mDsv)),
  mSrv(std::move(other.mSrv)),
  mTileRoot(std::move(other.mTileRoot)),
  mQueueTilesRoot(std::move(other.mQueueTilesRoot)),
  mOutlineRoot(std::move(other.mOutlineRoot)),
  mBlockRoot(std::move(other.mBlockRoot)),
  mTilePipeline(std::move(other.mTilePipeline)),
  mQueueTilesPipeline(std::move(other.mQueueTilesPipeline)),
  mOutlinePipelines(std::move(other.mOutlinePipelines)),
  mBlockPipeline(std::move(other.mBlockPipeline)),
  mBlockSlots(std::move(other.mBlockSlots)),
  mBlockSlot(std::exchange(other.mBlockSlot, 0u)),
  mDrawTiles(std::move(other.mDrawTiles)),
  mTileTarget(std::exchange(other.mTileTarget, D3D12_CPU_DESCRIPTOR_HANDLE{})),
  mCompositeView(std::exchange(other.mCompositeView, D3D12_GPU_DESCRIPTOR_HANDLE{})),
  mTileInputView(std::exchange(other.mTileInputView, D3D12_GPU_DESCRIPTOR_HANDLE{})),
  mTileMapView(std::exchange(other.mTileMapView, D3D12_GPU_DESCRIPTOR_HANDLE{})),
  mDescription(other.mDescription) {
    for (auto& slot : other.mBlockSlots) {
        slot.vbMapped = nullptr;
        slot.vbCap    = 0;
        slot.ibMapped = nullptr;
        slot.ibCap    = 0;
    }
}

GlowMaskPass& GlowMaskPass::operator=(GlowMaskPass&& other) noexcept {
    if (this == &other) return *this;
    if (mPaletteUpload && mPaletteMapped) {
        D3D12_RANGE noWrite{};
        mPaletteUpload->Unmap(0, &noWrite);
        mPaletteMapped = nullptr;
    }
    for (auto& slot : mBlockSlots) {
        const D3D12_RANGE noWrite{};
        if (slot.vb && slot.vbMapped) {
            slot.vb->Unmap(0, &noWrite);
            slot.vbMapped = nullptr;
        }
        if (slot.ib && slot.ibMapped) {
            slot.ib->Unmap(0, &noWrite);
            slot.ibMapped = nullptr;
        }
    }
    mCoverage           = std::move(other.mCoverage);
    mDepth              = std::move(other.mDepth);
    mTiles              = std::move(other.mTiles);
    mWorklist           = std::move(other.mWorklist);
    mEmptyDraw          = std::move(other.mEmptyDraw);
    mPaletteUpload      = std::move(other.mPaletteUpload);
    mPaletteMapped      = std::exchange(other.mPaletteMapped, nullptr);
    mPaletteSlot        = std::exchange(other.mPaletteSlot, 0u);
    mRtv                = std::move(other.mRtv);
    mDsv                = std::move(other.mDsv);
    mSrv                = std::move(other.mSrv);
    mTileRoot           = std::move(other.mTileRoot);
    mQueueTilesRoot     = std::move(other.mQueueTilesRoot);
    mOutlineRoot        = std::move(other.mOutlineRoot);
    mBlockRoot          = std::move(other.mBlockRoot);
    mTilePipeline       = std::move(other.mTilePipeline);
    mQueueTilesPipeline = std::move(other.mQueueTilesPipeline);
    mOutlinePipelines   = std::move(other.mOutlinePipelines);
    mBlockPipeline      = std::move(other.mBlockPipeline);
    mBlockSlots         = std::move(other.mBlockSlots);
    mBlockSlot          = std::exchange(other.mBlockSlot, 0u);
    mDrawTiles          = std::move(other.mDrawTiles);
    mTileTarget         = std::exchange(other.mTileTarget, D3D12_CPU_DESCRIPTOR_HANDLE{});
    mCompositeView      = std::exchange(other.mCompositeView, D3D12_GPU_DESCRIPTOR_HANDLE{});
    mTileInputView      = std::exchange(other.mTileInputView, D3D12_GPU_DESCRIPTOR_HANDLE{});
    mTileMapView        = std::exchange(other.mTileMapView, D3D12_GPU_DESCRIPTOR_HANDLE{});
    mDescription        = other.mDescription;
    for (auto& slot : other.mBlockSlots) {
        slot.vbMapped = nullptr;
        slot.vbCap    = 0;
        slot.ibMapped = nullptr;
        slot.ibCap    = 0;
    }
    return *this;
}

DXGI_FORMAT maskCoverageFormat(ID3D12Device& device, DXGI_FORMAT sceneFormat, DXGI_SAMPLE_DESC samples) {
    if (sceneFormat != DXGI_FORMAT_R8G8B8A8_UNORM) return sceneFormat;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_A8_UNORM, {}, {}};
    auto required = D3D12_FORMAT_SUPPORT1_RENDER_TARGET | D3D12_FORMAT_SUPPORT1_SHADER_LOAD
                  | D3D12_FORMAT_SUPPORT1_SHADER_GATHER;
    if (samples.Count > 1) {
        required |= D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RENDERTARGET | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_LOAD
                  | D3D12_FORMAT_SUPPORT1_MULTISAMPLE_RESOLVE;
    }
    if (FAILED(device.CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)))
        || (support.Support1 & required) != required) {
        return sceneFormat;
    }
    if (samples.Count > 1) {
        D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS levels{DXGI_FORMAT_A8_UNORM, samples.Count, {}, {}};
        if (FAILED(device.CheckFeatureSupport(D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &levels, sizeof(levels)))
            || samples.Quality >= levels.NumQualityLevels) {
            return sceneFormat;
        }
    }
    return DXGI_FORMAT_A8_UNORM;
}

HRESULT GlowMaskPass::initialize(
    ID3D12Device&                               device,
    UINT                                        width,
    UINT                                        height,
    DXGI_FORMAT                                 sceneFormat,
    bool                                        reverseDepth,
    D3D12_SHADER_BYTECODE                       fullscreenVertex,
    D3D12_SHADER_BYTECODE                       tilesPixel,
    D3D12_SHADER_BYTECODE                       queueTilesCompute,
    D3D12_SHADER_BYTECODE                       outlineTileVertex,
    std::array<D3D12_SHADER_BYTECODE, 8> const& outlinePixels,
    DXGI_FORMAT                                 coverageFormat,
    D3D12_SHADER_BYTECODE                       blockVertex,
    D3D12_SHADER_BYTECODE                       blockPixel
) {
    if (width == 0 || height == 0 || ready()) return E_INVALIDARG;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type             = D3D12_HEAP_TYPE_DEFAULT;
    defaultHeap.CreationNodeMask = 1;
    defaultHeap.VisibleNodeMask  = 1;

    D3D12_RESOURCE_DESC coverage{};
    coverage.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    coverage.Width            = width;
    coverage.Height           = height;
    coverage.DepthOrArraySize = 1;
    coverage.MipLevels        = 1;
    coverage.Format           = coverageFormat == DXGI_FORMAT_UNKNOWN
                                  ? maskCoverageFormat(device, sceneFormat, {1, 0})
                                  : coverageFormat;
    coverage.SampleDesc       = {1, 0};
    coverage.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    auto depth  = coverage;
    depth.Format = DXGI_FORMAT_R24G8_TYPELESS;
    depth.Flags  = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clearColor{};
    clearColor.Format = coverage.Format;
    auto hr           = device.CreateCommittedResource(
        &defaultHeap,
        D3D12_HEAP_FLAG_NONE,
        &coverage,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        &clearColor,
        IID_PPV_ARGS(&mCoverage)
    );
    if (FAILED(hr)) return hr;

    D3D12_CLEAR_VALUE clearDepth{};
    clearDepth.Format       = DXGI_FORMAT_D24_UNORM_S8_UINT;
    clearDepth.DepthStencil = {reverseDepth ? 0.0f : 1.0f, 0};
    hr                      = device.CreateCommittedResource(
        &defaultHeap,
        D3D12_HEAP_FLAG_NONE,
        &depth,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        &clearDepth,
        IID_PPV_ARGS(&mDepth)
    );
    if (FAILED(hr)) return hr;

    D3D12_RESOURCE_DESC tileDesc = coverage;
    tileDesc.Width               = (width + tileSide - 1) / tileSide;
    tileDesc.Height              = (height + tileSide - 1) / tileSide;
    tileDesc.Format              = tileFormat;
    hr                           = device.CreateCommittedResource(
        &defaultHeap,
        D3D12_HEAP_FLAG_NONE,
        &tileDesc,
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
        nullptr,
        IID_PPV_ARGS(&mTiles)
    );
    if (FAILED(hr)) return hr;

    D3D12_RESOURCE_DESC worklist{};
    worklist.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    worklist.Width            = sizeof(D3D12_DRAW_ARGUMENTS) + tileDesc.Width * tileDesc.Height * 2 * sizeof(UINT);
    worklist.Height           = 1;
    worklist.DepthOrArraySize = 1;
    worklist.MipLevels        = 1;
    worklist.SampleDesc       = {1, 0};
    worklist.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    worklist.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    hr                        = device.CreateCommittedResource(
        &defaultHeap, D3D12_HEAP_FLAG_NONE, &worklist, worklistReadState, nullptr, IID_PPV_ARGS(&mWorklist)
    );
    if (FAILED(hr)) return hr;

    auto uploadHeap = defaultHeap;
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    auto emptyDesc  = worklist;
    emptyDesc.Width = sizeof(D3D12_DRAW_ARGUMENTS);
    emptyDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
    hr              = device.CreateCommittedResource(
        &uploadHeap, D3D12_HEAP_FLAG_NONE, &emptyDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&mEmptyDraw)
    );
    if (FAILED(hr)) return hr;
    void*             data{};
    const D3D12_RANGE noRead{};
    hr = mEmptyDraw->Map(0, &noRead, &data);
    if (FAILED(hr)) return hr;
    std::memcpy(data, &emptyTileDraw, sizeof(emptyTileDraw));
    mEmptyDraw->Unmap(0, nullptr);

    auto paletteDesc  = emptyDesc;
    paletteDesc.Width = kPaletteSlots * paletteStrideBytes;
    hr                = device.CreateCommittedResource(
        &uploadHeap,
        D3D12_HEAP_FLAG_NONE,
        &paletteDesc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&mPaletteUpload)
    );
    if (FAILED(hr)) return hr;
    void* palettePtr{};
    hr = mPaletteUpload->Map(0, &noRead, &palettePtr);
    if (FAILED(hr)) return hr;
    mPaletteMapped = static_cast<std::byte*>(palettePtr);
    std::memset(mPaletteMapped, 0, paletteDesc.Width);

    const D3D12_DESCRIPTOR_HEAP_DESC rtvInfo{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    const D3D12_DESCRIPTOR_HEAP_DESC dsvInfo{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    const D3D12_DESCRIPTOR_HEAP_DESC srvInfo{
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 6, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0
    };
    hr = device.CreateDescriptorHeap(&rtvInfo, IID_PPV_ARGS(&mRtv));
    if (FAILED(hr)) return hr;
    hr = device.CreateDescriptorHeap(&dsvInfo, IID_PPV_ARGS(&mDsv));
    if (FAILED(hr)) return hr;
    hr = device.CreateDescriptorHeap(&srvInfo, IID_PPV_ARGS(&mSrv));
    if (FAILED(hr)) return hr;

    if (blockVertex.pShaderBytecode && blockPixel.pShaderBytecode) {
        hr = createBlockMaskPipeline(
            device,
            coverage.Format,
            reverseDepth,
            blockVertex,
            blockPixel,
            mBlockRoot,
            mBlockPipeline
        );
        if (FAILED(hr)) return hr;
    }

    const auto covTarget = mRtv->GetCPUDescriptorHandleForHeapStart();
    const auto rtvStride = device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    mTileTarget          = {covTarget.ptr + rtvStride};
    device.CreateRenderTargetView(mCoverage.Get(), nullptr, covTarget);
    device.CreateRenderTargetView(mTiles.Get(), nullptr, mTileTarget);

    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format        = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    device.CreateDepthStencilView(mDepth.Get(), &dsv, mDsv->GetCPUDescriptorHandleForHeapStart());

    auto       cpuView   = mSrv->GetCPUDescriptorHandleForHeapStart();
    const auto gpuBase   = mSrv->GetGPUDescriptorHandleForHeapStart();
    const auto srvStride = device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    D3D12_SHADER_RESOURCE_VIEW_DESC depthView{};
    depthView.Format                  = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    depthView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthView.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthView.Texture2D.MipLevels     = 1;

    D3D12_SHADER_RESOURCE_VIEW_DESC ownerView = depthView;
    ownerView.Format                          = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    ownerView.Texture2D.PlaneSlice            = 1;

    // [0..2]: Coverage, Depth, Owner for OutlineCompositePS
    device.CreateShaderResourceView(mCoverage.Get(), nullptr, cpuView);
    cpuView.ptr += srvStride;
    device.CreateShaderResourceView(mDepth.Get(), &depthView, cpuView);
    cpuView.ptr += srvStride;
    device.CreateShaderResourceView(mDepth.Get(), &ownerView, cpuView);
    cpuView.ptr += srvStride;
    mCompositeView = gpuBase;

    // [3..4]: Coverage, Owner for BuildEntityTilesPS
    device.CreateShaderResourceView(mCoverage.Get(), nullptr, cpuView);
    cpuView.ptr += srvStride;
    device.CreateShaderResourceView(mDepth.Get(), &ownerView, cpuView);
    cpuView.ptr += srvStride;
    mTileInputView = {gpuBase.ptr + 3ull * srvStride};

    // [5]: Tiles for QueueOutlineTilesCS
    device.CreateShaderResourceView(mTiles.Get(), nullptr, cpuView);
    mTileMapView = {gpuBase.ptr + 5ull * srvStride};

    hr = createTileBuildPipeline(device, fullscreenVertex, tilesPixel, mTileRoot, mTilePipeline);
    if (FAILED(hr)) return hr;

    hr = createTileQueuePipeline(device, queueTilesCompute, mQueueTilesRoot, mQueueTilesPipeline, mDrawTiles);
    if (FAILED(hr)) return hr;

    for (size_t style = 0; style < outlinePixels.size(); ++style) {
        hr = createOutlineCompositePipeline(
            device, outlineTileVertex, outlinePixels[style], sceneFormat, mOutlineRoot, mOutlinePipelines[style]
        );
        if (FAILED(hr)) return hr;
    }

    mDescription = coverage;
    return S_OK;
}

void GlowMaskPass::begin(ID3D12GraphicsCommandList& list, bool reverseDepth) const {
    transition(list, *mCoverage.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    transition(list, *mDepth.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    clear(list, reverseDepth);
}

void GlowMaskPass::clear(ID3D12GraphicsCommandList& list, bool reverseDepth) const {
    constexpr float transparent[4]{};
    list.ClearRenderTargetView(mRtv->GetCPUDescriptorHandleForHeapStart(), transparent, 0, nullptr);
    list.ClearDepthStencilView(
        mDsv->GetCPUDescriptorHandleForHeapStart(),
        D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL,
        reverseDepth ? 0.0f : 1.0f,
        0,
        0,
        nullptr
    );
}

void GlowMaskPass::redraw(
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
) const {
    const auto target = mRtv->GetCPUDescriptorHandleForHeapStart();
    const auto depth  = mDsv->GetCPUDescriptorHandleForHeapStart();
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.OMSetStencilRef(stencil);
    list.SetPipelineState(&maskPipeline);
    list.DrawIndexedInstanced(indices, 1, startIndex, baseVertex, instance);
    list.SetPipelineState(&scenePipeline);
    list.OMSetRenderTargets(1, &sceneTarget, FALSE, &sceneDepth);
    list.OMSetStencilRef(sceneStencil);
}

void GlowMaskPass::composite(
    ID3D12GraphicsCommandList&  list,
    D3D12_CPU_DESCRIPTOR_HANDLE sceneTarget,
    std::span<UINT const, 256>  palette,
    bool                        reverseDepth,
    bool                        darkEdge,
    bool                        halo,
    std::array<float, 2>        widthProjection,
    float                       widthScale,
    float                       haloIntensity
) const {
    const float clampedWidthScale    = std::clamp(widthScale, 0.5f, 2.0f);
    const float clampedHaloIntensity = std::clamp(haloIntensity, 0.0f, 2.0f);
    const UINT  maxLineR             = clampedWidthScale > 1.5f ? 4u : (clampedWidthScale > 1.0f ? 3u : 2u);
    const UINT  maxRadius            = halo ? (maxLineR + 2u) : (darkEdge ? (maxLineR + 1u) : maxLineR);

    transition(list, *mCoverage.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    transition(list, *mDepth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

    const auto           heap = mSrv.Get();
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list.SetDescriptorHeaps(1, &heap);

    // 1. Build 8x8 tile bounds + uniform-owner interior metadata
    transition(list, *mTiles.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto           tileWidth  = (width() + tileSide - 1) / tileSide;
    const auto           tileHeight = (height() + tileSide - 1) / tileSide;
    const D3D12_VIEWPORT tileViewport{0.0f, 0.0f, static_cast<float>(tileWidth), static_cast<float>(tileHeight), 0.0f, 1.0f};
    const D3D12_RECT     tileScissor{0, 0, static_cast<LONG>(tileWidth), static_cast<LONG>(tileHeight)};
    list.RSSetViewports(1, &tileViewport);
    list.RSSetScissorRects(1, &tileScissor);
    list.OMSetRenderTargets(1, &mTileTarget, FALSE, nullptr);
    list.SetPipelineState(mTilePipeline.Get());
    list.SetGraphicsRootSignature(mTileRoot.Get());
    list.SetGraphicsRootDescriptorTable(0, mTileInputView);
    list.DrawInstanced(3, 1, 0, 0);
    transition(list, *mTiles.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

    // 2. Compact active non-interior tiles into indirect draw worklist
    transition(list, *mWorklist.Get(), worklistReadState, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(mWorklist.Get(), 0, mEmptyDraw.Get(), 0, sizeof(D3D12_DRAW_ARGUMENTS));
    transition(list, *mWorklist.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list.SetPipelineState(mQueueTilesPipeline.Get());
    list.SetComputeRootSignature(mQueueTilesRoot.Get());
    list.SetComputeRootDescriptorTable(0, mTileMapView);
    list.SetComputeRoot32BitConstant(1, maxRadius, 0);
    list.SetComputeRootUnorderedAccessView(2, mWorklist->GetGPUVirtualAddress());
    list.Dispatch((tileWidth + tileQueueGroupSide - 1) / tileQueueGroupSide, (tileHeight + tileQueueGroupSide - 1) / tileQueueGroupSide, 1);
    transition(list, *mWorklist.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, worklistReadState);

    // 3. Direct outline composite from 1x mask over active tiles onto sceneTarget
    const UINT slot = mPaletteSlot;
    mPaletteSlot    = (slot + 1u) % kPaletteSlots;
    std::memcpy(mPaletteMapped + slot * paletteStrideBytes, palette.data(), palette.size_bytes());

    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()), 0.0f, 1.0f};
    const D3D12_RECT     scissor{0, 0, static_cast<LONG>(width()), static_cast<LONG>(height())};
    list.RSSetViewports(1, &viewport);
    list.RSSetScissorRects(1, &scissor);
    list.OMSetRenderTargets(1, &sceneTarget, FALSE, nullptr);

    const unsigned style = (clampedWidthScale > 1.0f ? 4u : 0u) | static_cast<unsigned>(darkEdge)
                         | (static_cast<unsigned>(halo) << 1u);
    list.SetPipelineState(mOutlinePipelines[style].Get());
    list.SetGraphicsRootSignature(mOutlineRoot.Get());

    const struct {
        UINT  reverseDepth;
        float widthBias;
        float widthSlope;
        UINT  maxOwner;
        float widthScale;
        float haloIntensity;
    } outlineParams{reverseDepth ? 1u : 0u, widthProjection[0], widthProjection[1], kMaxOwners, clampedWidthScale, clampedHaloIntensity};
    const UINT surfaceSize[]{width(), height()};

    list.SetGraphicsRootDescriptorTable(0, mCompositeView);
    list.SetGraphicsRoot32BitConstants(1, 6, &outlineParams, 0);
    list.SetGraphicsRootConstantBufferView(2, mPaletteUpload->GetGPUVirtualAddress() + slot * paletteStrideBytes);
    list.SetGraphicsRootShaderResourceView(3, mWorklist->GetGPUVirtualAddress());
    list.SetGraphicsRoot32BitConstants(4, 2, surfaceSize, 0);
    list.ExecuteIndirect(mDrawTiles.Get(), 1, mWorklist.Get(), 0, nullptr, 0);
}

bool GlowMaskPass::drawBlockGroups(
    ID3D12GraphicsCommandList&          list,
    ID3D12Device&                       device,
    std::array<float, 16> const&        viewProj,
    std::span<core::BlockVertex const>  vertices,
    std::span<uint32_t const>           indices,
    std::span<BlockMaskDraw const>      draws
) const {
    if (!ready() || !mBlockPipeline || !mBlockRoot || vertices.empty() || indices.empty() || draws.empty()) {
        return false;
    }
    const UINT64 vbBytes = vertices.size_bytes();
    const UINT64 ibBytes = indices.size_bytes();
    if (vbBytes == 0 || ibBytes == 0 || vbBytes > UINT_MAX || ibBytes > UINT_MAX) {
        return false;
    }

    auto& slot = mBlockSlots[mBlockSlot];
    mBlockSlot = (mBlockSlot + 1u) % kBlockUploadSlots;
    slot.retiredVb.Reset();
    slot.retiredIb.Reset();
    if (!ensureBlockUploadBuffer(device, slot.vb, slot.vbMapped, slot.vbCap, slot.retiredVb, vbBytes)) return false;
    if (!ensureBlockUploadBuffer(device, slot.ib, slot.ibMapped, slot.ibCap, slot.retiredIb, ibBytes)) return false;

    std::memcpy(slot.vbMapped, vertices.data(), static_cast<size_t>(vbBytes));
    std::memcpy(slot.ibMapped, indices.data(), static_cast<size_t>(ibBytes));

    const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width()), static_cast<float>(height()), 0.0f, 1.0f};
    const D3D12_RECT     scissor{0, 0, static_cast<LONG>(width()), static_cast<LONG>(height())};
    const auto           target = mRtv->GetCPUDescriptorHandleForHeapStart();
    const auto           depth  = mDsv->GetCPUDescriptorHandleForHeapStart();
    list.RSSetViewports(1, &viewport);
    list.RSSetScissorRects(1, &scissor);
    list.OMSetRenderTargets(1, &target, FALSE, &depth);
    list.SetPipelineState(mBlockPipeline.Get());
    list.SetGraphicsRootSignature(mBlockRoot.Get());
    list.SetGraphicsRoot32BitConstants(0, 16, viewProj.data(), 0);
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    const D3D12_VERTEX_BUFFER_VIEW vbv{
        slot.vb->GetGPUVirtualAddress(), static_cast<UINT>(vbBytes), sizeof(core::BlockVertex)
    };
    const D3D12_INDEX_BUFFER_VIEW ibv{
        slot.ib->GetGPUVirtualAddress(), static_cast<UINT>(ibBytes), DXGI_FORMAT_R32_UINT
    };
    list.IASetVertexBuffers(0, 1, &vbv);
    list.IASetIndexBuffer(&ibv);

    for (auto const& d : draws) {
        if (d.indexCount == 0 || d.stencilRef == 0) continue;
        list.OMSetStencilRef(d.stencilRef);
        list.DrawIndexedInstanced(d.indexCount, 1, d.startIndex, 0, 0);
    }
    return true;
}

} // namespace glow::render
