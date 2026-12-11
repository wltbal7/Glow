#include "core/MarkTypes.h"
#include "render/GlowMaskPass.h"
#include "render/GlowShaderBytes.inc"

#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <numeric>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using glow::render::GlowMaskPass;

namespace {

constexpr char const* kDrawVS = R"(
struct VSOut { float4 pos : SV_Position; };
cbuffer DrawParams : register(b0) {
    float4 Rect; // x0, y0, x1, y1 in NDC
    float  Depth;
    float3 Pad;
};
VSOut main(uint vid : SV_VertexID) {
    float2 uv = float2((vid == 1 || vid == 2 || vid == 4) ? 1.0 : 0.0,
                       (vid == 2 || vid == 4 || vid == 5) ? 1.0 : 0.0);
    VSOut o;
    o.pos = float4(lerp(Rect.x, Rect.z, uv.x), lerp(Rect.y, Rect.w, uv.y), Depth, 1.0);
    return o;
}
)";

constexpr char const* kDrawPS = R"(
float4 main() : SV_Target { return float4(0.0, 0.0, 0.0, 1.0); }
)";

int gFailures = 0;

void check(bool cond, char const* msg, int line) {
    if (!cond) {
        std::cerr << "[FAIL] line " << line << ": " << msg << "\n";
        ++gFailures;
    }
}
#define CHECK(c) check((c), #c, __LINE__)

void transition(
    ID3D12GraphicsCommandList& list,
    ID3D12Resource&            res,
    D3D12_RESOURCE_STATES      before,
    D3D12_RESOURCE_STATES      after
) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type       = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {&res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    list.ResourceBarrier(1, &b);
}

ComPtr<ID3DBlob> compileInline(char const* hlsl, char const* profile) {
    // Use d3dcompiler_47 at runtime for simple test mesh vertex/pixel shader.
    using CompileFn = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, void const*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    static auto* mod = LoadLibraryW(L"d3dcompiler_47.dll");
    static auto  fn  = mod ? reinterpret_cast<CompileFn>(GetProcAddress(mod, "D3DCompile")) : nullptr;
    if (!fn) return {};
    ComPtr<ID3DBlob> code, errs;
    if (FAILED(fn(hlsl, std::strlen(hlsl), nullptr, nullptr, nullptr, "main", profile, 0, 0, &code, &errs))) {
        if (errs) std::cerr << static_cast<char const*>(errs->GetBufferPointer()) << "\n";
        return {};
    }
    return code;
}

struct TestDevice {
    ComPtr<ID3D12Device>              device;
    ComPtr<ID3D12CommandQueue>        queue;
    ComPtr<ID3D12CommandAllocator>    alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence>               fence;
    HANDLE                            fenceEvent{};
    UINT64                            fenceVal{};
    ComPtr<ID3D12RootSignature>       drawRoot;
    ComPtr<ID3D12PipelineState>       drawPsoFwd;
    ComPtr<ID3D12PipelineState>       drawPsoRev;

    ~TestDevice() {
        if (fenceEvent) CloseHandle(fenceEvent);
    }

    bool init(IDXGIAdapter* adapter) {
        if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) return false;
        D3D12_COMMAND_QUEUE_DESC qd{D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)))) return false;
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list)))) return false;
        list->Close();
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) return false;
        fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        D3D12_ROOT_PARAMETER rp{};
        rp.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        rp.Constants     = {0, 0, 8};
        D3D12_ROOT_SIGNATURE_DESC rsd{1, &rp, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
        ComPtr<ID3DBlob>          ser;
        if (FAILED(D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &ser, nullptr))) return false;
        if (FAILED(device->CreateRootSignature(0, ser->GetBufferPointer(), ser->GetBufferSize(), IID_PPV_ARGS(&drawRoot)))) return false;

        auto vs = compileInline(kDrawVS, "vs_5_0");
        auto ps = compileInline(kDrawPS, "ps_5_0");
        if (!vs || !ps) return false;

        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature                        = drawRoot.Get();
        pso.VS                                    = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pso.PS                                    = {ps->GetBufferPointer(), ps->GetBufferSize()};
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALPHA;
        pso.SampleMask                            = UINT_MAX;
        pso.RasterizerState.FillMode              = D3D12_FILL_MODE_SOLID;
        pso.RasterizerState.CullMode              = D3D12_CULL_MODE_NONE;
        pso.DepthStencilState.DepthEnable         = TRUE;
        pso.DepthStencilState.DepthWriteMask      = D3D12_DEPTH_WRITE_MASK_ALL;
        pso.DepthStencilState.DepthFunc           = D3D12_COMPARISON_FUNC_LESS_EQUAL;
        pso.DepthStencilState.StencilEnable       = TRUE;
        pso.DepthStencilState.StencilReadMask     = 0xFF;
        pso.DepthStencilState.StencilWriteMask    = 0xFF;
        pso.DepthStencilState.FrontFace           = {
            D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_REPLACE, D3D12_COMPARISON_FUNC_ALWAYS
        };
        pso.DepthStencilState.BackFace = pso.DepthStencilState.FrontFace;
        pso.PrimitiveTopologyType      = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.NumRenderTargets           = 1;
        pso.RTVFormats[0]              = glow::render::maskCoverageFormat(*device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0});
        pso.DSVFormat                  = DXGI_FORMAT_D24_UNORM_S8_UINT;
        pso.SampleDesc                 = {1, 0};
        if (FAILED(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&drawPsoFwd)))) return false;
        pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        return SUCCEEDED(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&drawPsoRev)));
    }

    void waitGpu() {
        const UINT64 v = ++fenceVal;
        queue->Signal(fence.Get(), v);
        if (fence->GetCompletedValue() < v) {
            fence->SetEventOnCompletion(v, fenceEvent);
            WaitForSingleObject(fenceEvent, INFINITE);
        }
    }
};

struct DrawQuad {
    int   x0, y0, x1, y1; // pixel coords
    float depth;
    UINT  owner;
};

void recordQuad(
    ID3D12GraphicsCommandList& list,
    UINT                       w,
    UINT                       h,
    DrawQuad const&            q
) {
    const float ndc[8]{
        2.0f * q.x0 / w - 1.0f, 1.0f - 2.0f * q.y1 / h,
        2.0f * q.x1 / w - 1.0f, 1.0f - 2.0f * q.y0 / h,
        q.depth, 0.0f, 0.0f, 0.0f
    };
    list.OMSetStencilRef(q.owner);
    list.SetGraphicsRoot32BitConstants(0, 8, ndc, 0);
    list.DrawInstanced(6, 1, 0, 0);
}

bool initPass(TestDevice& td, GlowMaskPass& pass, UINT w, UINT h, bool reverseDepth) {
    using namespace glow::render;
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
    return SUCCEEDED(pass.initialize(
        *td.device.Get(),
        w,
        h,
        DXGI_FORMAT_R8G8B8A8_UNORM,
        reverseDepth,
        {fullscreenTriangleVertex, sizeof(fullscreenTriangleVertex)},
        {buildEntityTiles, sizeof(buildEntityTiles)},
        {queueOutlineTiles, sizeof(queueOutlineTiles)},
        {outlineTileVertex, sizeof(outlineTileVertex)},
        outlines,
        DXGI_FORMAT_UNKNOWN,
        {blockMaskVertex, sizeof(blockMaskVertex)},
        {solidMeshCoveragePixel, sizeof(solidMeshCoveragePixel)}
    ));
}

std::array<float, 16> makeOrthoViewProj(
    float x0,
    float y0,
    float x1,
    float y1,
    float zNear,
    float zFar,
    bool  reverseDepth
) noexcept {
    const float sx = 2.0f / (x1 - x0);
    const float tx = -(x1 + x0) / (x1 - x0);
    const float sy = 2.0f / (y1 - y0);
    const float ty = -(y1 + y0) / (y1 - y0);
    const float sz = reverseDepth ? (-1.0f / (zFar - zNear)) : (1.0f / (zFar - zNear));
    const float tz = reverseDepth ? (zFar / (zFar - zNear)) : (-zNear / (zFar - zNear));
    return {
        sx,   0.0f, 0.0f, 0.0f,
        0.0f, sy,   0.0f, 0.0f,
        0.0f, 0.0f, sz,   0.0f,
        tx,   ty,   tz,   1.0f
    };
}

void appendBoxMesh(
    float                               minX,
    float                               minY,
    float                               minZ,
    float                               maxX,
    float                               maxY,
    float                               maxZ,
    std::vector<glow::core::BlockVertex>& verts,
    std::vector<uint32_t>&              indices
) {
    auto emitQuad = [&](glow::core::BlockVertex a,
                        glow::core::BlockVertex b,
                        glow::core::BlockVertex c,
                        glow::core::BlockVertex d) {
        const uint32_t base = static_cast<uint32_t>(verts.size());
        verts.push_back(a);
        verts.push_back(b);
        verts.push_back(c);
        verts.push_back(d);
        indices.push_back(base + 0u);
        indices.push_back(base + 1u);
        indices.push_back(base + 2u);
        indices.push_back(base + 0u);
        indices.push_back(base + 2u);
        indices.push_back(base + 3u);
    };
    const glow::core::BlockVertex v000{minX, minY, minZ};
    const glow::core::BlockVertex v100{maxX, minY, minZ};
    const glow::core::BlockVertex v010{minX, maxY, minZ};
    const glow::core::BlockVertex v110{maxX, maxY, minZ};
    const glow::core::BlockVertex v001{minX, minY, maxZ};
    const glow::core::BlockVertex v101{maxX, minY, maxZ};
    const glow::core::BlockVertex v011{minX, maxY, maxZ};
    const glow::core::BlockVertex v111{maxX, maxY, maxZ};
    emitQuad(v000, v001, v011, v010);
    emitQuad(v101, v100, v110, v111);
    emitQuad(v000, v100, v101, v001);
    emitQuad(v011, v111, v110, v010);
    emitQuad(v100, v000, v010, v110);
    emitQuad(v001, v101, v111, v011);
}

void runCorrectnessSuite(TestDevice& td, char const* label) {
    constexpr UINT W = 256, H = 256;
    std::cout << "--- D3D12 Correctness (" << label << ") ---\n";

    // Create wall background pattern and readback buffer
    D3D12_HEAP_PROPERTIES defHeap{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_HEAP_PROPERTIES upHeap{D3D12_HEAP_TYPE_UPLOAD, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_HEAP_PROPERTIES rbHeap{D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};

    D3D12_RESOURCE_DESC rtDesc{};
    rtDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rtDesc.Width            = W;
    rtDesc.Height           = H;
    rtDesc.DepthOrArraySize = 1;
    rtDesc.MipLevels        = 1;
    rtDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtDesc.SampleDesc       = {1, 0};
    rtDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

    ComPtr<ID3D12Resource> sceneRt, wallUpload, readback;
    CHECK(SUCCEEDED(td.device->CreateCommittedResource(
        &defHeap, D3D12_HEAP_FLAG_NONE, &rtDesc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&sceneRt)
    )));

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64                             uploadBytes{};
    td.device->GetCopyableFootprints(&rtDesc, 0, 1, 0, &footprint, nullptr, nullptr, &uploadBytes);

    D3D12_RESOURCE_DESC bufDesc{};
    bufDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufDesc.Width            = uploadBytes;
    bufDesc.Height           = 1;
    bufDesc.DepthOrArraySize = 1;
    bufDesc.MipLevels        = 1;
    bufDesc.SampleDesc       = {1, 0};
    bufDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    CHECK(SUCCEEDED(td.device->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&wallUpload))));
    CHECK(SUCCEEDED(td.device->CreateCommittedResource(&rbHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));

    std::vector<uint32_t> wallPixels(W * H);
    for (UINT y = 0; y < H; ++y) {
        for (UINT x = 0; x < W; ++x) {
            uint8_t r = static_cast<uint8_t>((x * 3 + y * 5) & 0x7F);
            uint8_t g = static_cast<uint8_t>((x * 7 + y * 2) & 0x7F);
            uint8_t b = static_cast<uint8_t>((x * 11 + y * 13) & 0x7F);
            wallPixels[y * W + x] = 0xFF000000u | (uint32_t{b} << 16) | (uint32_t{g} << 8) | r;
        }
    }
    {
        void* p{};
        wallUpload->Map(0, nullptr, &p);
        auto* dst = static_cast<uint8_t*>(p);
        for (UINT y = 0; y < H; ++y) {
            std::memcpy(dst + y * footprint.Footprint.RowPitch, &wallPixels[y * W], W * 4);
        }
        wallUpload->Unmap(0, nullptr);
    }

    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    D3D12_DESCRIPTOR_HEAP_DESC   rtvInfo{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    CHECK(SUCCEEDED(td.device->CreateDescriptorHeap(&rtvInfo, IID_PPV_ARGS(&rtvHeap))));
    const auto sceneRtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    td.device->CreateRenderTargetView(sceneRt.Get(), nullptr, sceneRtv);

    auto renderMixedAndRead = [&](GlowMaskPass&                                  pass,
                                  std::vector<DrawQuad> const&                   quads,
                                  std::array<float, 16> const&                   viewProj,
                                  std::vector<glow::core::BlockVertex> const&    blockVerts,
                                  std::vector<uint32_t> const&                   blockIndices,
                                  std::vector<GlowMaskPass::BlockMaskDraw> const& blockDraws,
                                  std::array<UINT, 256> const&                   palette,
                                  bool                                           revDepth,
                                  bool                                           darkEdge,
                                  bool                                           halo,
                                  std::array<float, 2>                           widthProj,
                                  float                                          widthScale = 1.0f,
                                  float                                          haloIntensity = 1.0f) {
        td.alloc->Reset();
        td.list->Reset(td.alloc.Get(), nullptr);

        // Reset sceneRt to wall texture
        transition(*td.list.Get(), *sceneRt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource        = sceneRt.Get();
        dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource       = wallUpload.Get();
        srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint = footprint;
        td.list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        transition(*td.list.Get(), *sceneRt.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_RENDER_TARGET);

        pass.begin(*td.list.Get(), revDepth);
        if (!quads.empty()) {
            const auto maskRtv = pass.coverageRtv();
            const auto maskDsv = pass.depthDsv();
            const D3D12_VIEWPORT vp{0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};
            const D3D12_RECT     sc{0, 0, static_cast<LONG>(W), static_cast<LONG>(H)};
            td.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            td.list->RSSetViewports(1, &vp);
            td.list->RSSetScissorRects(1, &sc);
            td.list->OMSetRenderTargets(1, &maskRtv, FALSE, &maskDsv);
            td.list->SetPipelineState(revDepth ? td.drawPsoRev.Get() : td.drawPsoFwd.Get());
            td.list->SetGraphicsRootSignature(td.drawRoot.Get());
            for (auto const& q : quads) recordQuad(*td.list.Get(), W, H, q);
        }
        if (!blockDraws.empty()) {
            CHECK(pass.drawBlockGroups(*td.list.Get(), *td.device.Get(), viewProj, blockVerts, blockIndices, blockDraws));
        }

        pass.composite(*td.list.Get(), sceneRtv, palette, revDepth, darkEdge, halo, widthProj, widthScale, haloIntensity);

        transition(*td.list.Get(), *sceneRt.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION rbDst{};
        rbDst.pResource       = readback.Get();
        rbDst.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        rbDst.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION rbSrc{};
        rbSrc.pResource        = sceneRt.Get();
        rbSrc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        rbSrc.SubresourceIndex = 0;
        td.list->CopyTextureRegion(&rbDst, 0, 0, 0, &rbSrc, nullptr);
        transition(*td.list.Get(), *sceneRt.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);

        td.list->Close();
        ID3D12CommandList* lists[]{td.list.Get()};
        td.queue->ExecuteCommandLists(1, lists);
        td.waitGpu();

        std::vector<uint32_t> out(W * H);
        void*                 p{};
        D3D12_RANGE           r{0, static_cast<SIZE_T>(uploadBytes)};
        readback->Map(0, &r, &p);
        auto const* src = static_cast<uint8_t const*>(p);
        for (UINT y = 0; y < H; ++y) std::memcpy(&out[y * W], src + y * footprint.Footprint.RowPitch, W * 4);
        D3D12_RANGE nw{0, 0};
        readback->Unmap(0, &nw);
        return out;
    };

    auto renderAndRead = [&](GlowMaskPass& pass, std::vector<DrawQuad> const& quads, std::array<UINT, 256> const& palette,
                             bool revDepth, bool darkEdge, bool halo, std::array<float, 2> widthProj,
                             float widthScale = 1.0f, float haloIntensity = 1.0f) {
        return renderMixedAndRead(
            pass,
            quads,
            {},
            {},
            {},
            {},
            palette,
            revDepth,
            darkEdge,
            halo,
            widthProj,
            widthScale,
            haloIntensity
        );
    };

    auto pixelRgb = [](uint32_t rgba) -> std::array<int, 3> {
        return {int(rgba & 255u), int((rgba >> 8) & 255u), int((rgba >> 16) & 255u)};
    };
    auto isYellowish = [&](uint32_t rgba) {
        auto [r, g, b] = pixelRgb(rgba);
        return r > 200 && g > 200 && b < 40;
    };
    auto isCyanish = [&](uint32_t rgba) {
        auto [r, g, b] = pixelRgb(rgba);
        return r < 40 && g > 200 && b > 200;
    };

    GlowMaskPass passFwd;
    CHECK(initPass(td, passFwd, W, H, false));

    std::array<UINT, 256> palette{};
    palette[0] = 0x01FFFF00u; // owner 1 = yellow
    palette[1] = 0x0100FFFFu; // owner 2 = cyan

    // 1. Hollow frame (ribcage hole in [60..90, 60..90]) + solid interior block [140..220, 140..220]
    std::vector<DrawQuad> skeletonAndSolid{
        // Hollow ring: outer [40..110, 40..110], inner hole [60..90, 60..90]
        {40,  40,  110, 60,  0.5f, 1},
        {40,  90,  110, 110, 0.5f, 1},
        {40,  60,  60,  90,  0.5f, 1},
        {90,  60,  110, 90,  0.5f, 1},
        // Solid large block spanning many 8x8 interior tiles
        {140, 140, 220, 220, 0.5f, 2}
    };

    for (int style = 0; style < 4; ++style) {
        const bool darkEdge = (style & 1) != 0;
        const bool halo     = (style & 2) != 0;
        auto       img      = renderAndRead(passFwd, skeletonAndSolid, palette, false, darkEdge, halo, {1.5f, 0.0f});

        // Outer edge & inner rib hole edge have yellow pixels
        CHECK(isYellowish(img[40 * W + 39])); // outer left edge
        CHECK(isYellowish(img[60 * W + 60])); // inside rib hole corner
        // Center of rib hole & interior of solid rib bar keep exact wall pixels!
        CHECK(img[75 * W + 75] == wallPixels[75 * W + 75]);
        CHECK(img[50 * W + 75] == wallPixels[50 * W + 75]);
        // Solid block interior tiles [152..208] keep bit-for-bit wall pixels (interior-tile skipping exactness!)
        for (int y = 152; y < 208; y += 7) {
            for (int x = 152; x < 208; x += 7) {
                CHECK(img[y * W + x] == wallPixels[y * W + x]);
            }
        }
        CHECK(isCyanish(img[140 * W + 139]));

        // Check darkEdge/halo radius 3 & 4 behavior at solid block outside (x = 137 is 3px out, x = 136 is 4px out)
        const bool r3DarkOrHalo = img[180 * W + 137] != wallPixels[180 * W + 137];
        const bool r4Halo       = img[180 * W + 136] != wallPixels[180 * W + 136];
        CHECK(r3DarkOrHalo == (darkEdge || halo));
        CHECK(r4Halo == halo);
    }

    // 2. Overlapping depth occlusion flip + peek through hole
    // Owner 1 hollow ring closer (0.3) vs Owner 2 solid [70..130, 70..130] farther (0.6)
    std::vector<DrawQuad> overlapAB{
        {40, 40, 110, 60, 0.3f, 1}, {40, 90, 110, 110, 0.3f, 1},
        {40, 60, 60, 90, 0.3f, 1},  {90, 60, 110, 90, 0.3f, 1},
        {70, 70, 130, 130, 0.6f, 2}
    };
    auto imgAB = renderAndRead(passFwd, overlapAB, palette, false, true, true, {1.5f, 0.0f});
    // At x=69, y=95: inside Owner 1's vertical bar (depth 0.3), Owner 2 (depth 0.6) starts at x=70 -> Owner 1 occludes Owner 2's cyan outline!
    CHECK(imgAB[95 * W + 69] == wallPixels[95 * W + 69]);
    // Inside Owner 1's hole at (x=70, y=69): Owner 2's top edge at y=70 draws cyan!
    CHECK(isCyanish(imgAB[69 * W + 75]));

    // Swap depths (Owner 2 closer at 0.3, Owner 1 farther at 0.6)
    std::vector<DrawQuad> overlapBA{
        {40, 40, 110, 60, 0.6f, 1}, {40, 90, 110, 110, 0.6f, 1},
        {40, 60, 60, 90, 0.6f, 1},  {90, 60, 110, 90, 0.6f, 1},
        {70, 70, 130, 130, 0.3f, 2}
    };
    auto imgBA = renderAndRead(passFwd, overlapBA, palette, false, true, true, {1.5f, 0.0f});
    // Now Owner 2 (0.3) draws cyan at x=69, y=95 OVER Owner 1 (0.6), and Owner 1's hole edge is occluded inside Owner 2!
    CHECK(isCyanish(imgBA[95 * W + 69]));
    CHECK(imgBA[90 * W + 80] == wallPixels[90 * W + 80]);

    // 3. Reverse depth + distance width scaling
    GlowMaskPass passRev;
    CHECK(initPass(td, passRev, W, H, true));
    // Slope/bias yielding width 1.8 at normalizedDepth 0.2 and 0.4 at normalizedDepth 0.9
    // width = bias + d * slope -> 1.8 = b + 0.2s, 0.4 = b + 0.9s => s = -2.0, b = 2.2
    std::vector<DrawQuad> nearFar{
        {30,  30,  70,  70,  0.8f, 1}, // revDepth 0.8 => normalized 0.2 (near, width 1.8)
        {130, 30,  170, 70,  0.1f, 2}  // revDepth 0.1 => normalized 0.9 (far, width 0.4)
    };
    auto imgNF = renderAndRead(passRev, nearFar, palette, true, false, false, {2.2f, -2.0f});
    // 2px out from near entity (x=28, y=50) has coverage > 0, whereas 2px out from far entity (x=128, y=50) is 0!
    CHECK(imgNF[50 * W + 28] != wallPixels[50 * W + 28]);
    CHECK(imgNF[50 * W + 128] == wallPixels[50 * W + 128]);
    // 1px out from far entity (x=129, y=50) is still visible with sub-pixel coverage!
    CHECK(imgNF[50 * W + 129] != wallPixels[50 * W + 129]);

    // 4. Client WidthScale (0.5x thinner, 2.0x thicker out to 4..6 px) & HaloIntensity modulation
    {
        auto imgWideLine = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, false, {2.0f, 0.0f}, 2.0f, 1.0f);
        // At WidthScale=2.0 with nWidth=4.0: 4px out from solid block x=140 -> x=136 is solid cyan, x=135 is untouched wall
        CHECK(isCyanish(imgWideLine[180 * W + 136]));
        CHECK(imgWideLine[180 * W + 135] == wallPixels[180 * W + 135]);
        // Interior tiles of [140..220, 140..220] remain untouched
        CHECK(imgWideLine[180 * W + 180] == wallPixels[180 * W + 180]);

        auto imgWideAll = renderAndRead(passFwd, skeletonAndSolid, palette, false, true, true, {2.0f, 0.0f}, 2.0f, 1.0f);
        // With darkEdge + halo at 2.0x width: r5 (x=135) has dark edge, r6 (x=134) has halo, r7 (x=133) is untouched wall
        CHECK(imgWideAll[180 * W + 135] != wallPixels[180 * W + 135]);
        CHECK(imgWideAll[180 * W + 134] != wallPixels[180 * W + 134]);
        CHECK(imgWideAll[180 * W + 133] == wallPixels[180 * W + 133]);

        auto imgThin = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, false, {1.5f, 0.0f}, 0.5f, 1.0f);
        // At WidthScale=0.5 with nWidth=0.75: 1px out (x=139) is modified, 2px out (x=138) is untouched wall
        CHECK(imgThin[180 * W + 139] != wallPixels[180 * W + 139]);
        CHECK(imgThin[180 * W + 138] == wallPixels[180 * W + 138]);

        auto channelSum = [&](uint32_t rgba) {
            auto [r, g, b] = pixelRgb(rgba);
            return r + g + b;
        };
        auto imgHaloZero   = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, true, {2.0f, 0.0f}, 1.0f, 0.0f);
        auto imgHaloNormal = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, true, {2.0f, 0.0f}, 1.0f, 1.0f);
        auto imgHaloBoost  = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, true, {2.0f, 0.0f}, 1.0f, 2.0f);
        // At x=136 (4px out, halo-only ring) over dark wall, HaloIntensity controls tint monotonically
        CHECK(imgHaloZero[180 * W + 136] == wallPixels[180 * W + 136]);
        CHECK(channelSum(imgHaloNormal[180 * W + 136]) > channelSum(imgHaloZero[180 * W + 136]));
        CHECK(channelSum(imgHaloBoost[180 * W + 136]) > channelSum(imgHaloNormal[180 * W + 136]));

        // Per-owner expiry blink alpha quantization in palette bits 25..31 (owner 2 is palette[1])
        std::array<UINT, 256> pulsePalette{};
        pulsePalette[1] = glow::core::packPaletteEntry(0x00, 0xFF, 0xFF, 0.45f);
        auto imgFullLine  = renderAndRead(passFwd, skeletonAndSolid, palette, false, false, false, {2.0f, 0.0f});
        auto imgPulseLine = renderAndRead(passFwd, skeletonAndSolid, pulsePalette, false, false, false, {2.0f, 0.0f});
        // At x=139 (1px out from left edge y=180): full opacity > faded pulse > unoutlined wall
        CHECK(channelSum(imgFullLine[180 * W + 139]) > channelSum(imgPulseLine[180 * W + 139]));
        CHECK(channelSum(imgPulseLine[180 * W + 139]) > channelSum(wallPixels[180 * W + 139]));
    }

    // 5. Block mask vertex shader pipeline: unit cube, L-stair, merge on vs off, entity-block depth, alpha pulse
    {
        const auto vpOrtho = makeOrthoViewProj(0.0f, static_cast<float>(H), static_cast<float>(W), 0.0f, 0.0f, 1.0f, false);
        auto       channelSum = [&](uint32_t rgba) {
            auto [r, g, b] = pixelRgb(rgba);
            return r + g + b;
        };

        // 5a. Unit cube silhouette (no interior fill, clean outer edge)
        {
            std::vector<glow::core::BlockVertex>      verts;
            std::vector<uint32_t>                     indices;
            std::vector<GlowMaskPass::BlockMaskDraw>  draws;
            appendBoxMesh(60.0f, 60.0f, 0.5f, 120.0f, 120.0f, 0.6f, verts, indices);
            draws.push_back({2u, 0u, static_cast<UINT>(indices.size())});

            auto img = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, draws, palette, false, false, false, {1.5f, 0.0f}
            );
            CHECK(isCyanish(img[90 * W + 59]));
            CHECK(img[90 * W + 90] == wallPixels[90 * W + 90]);
        }

        // 5b. Multi-box L-shaped stair in one group (outer L + inner notch, zero horizontal interior seam)
        {
            std::vector<glow::core::BlockVertex>      verts;
            std::vector<uint32_t>                     indices;
            std::vector<GlowMaskPass::BlockMaskDraw>  draws;
            appendBoxMesh(40.0f, 90.0f, 0.5f, 120.0f, 130.0f, 0.6f, verts, indices);
            appendBoxMesh(40.0f, 50.0f, 0.5f, 80.0f, 90.0f, 0.6f, verts, indices);
            draws.push_back({1u, 0u, static_cast<UINT>(indices.size())});

            auto img = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, draws, palette, false, false, false, {1.5f, 0.0f}
            );
            CHECK(isYellowish(img[49 * W + 60])); // top edge of upper step
            CHECK(isYellowish(img[110 * W + 39])); // left edge of stair
            CHECK(isYellowish(img[89 * W + 81])); // inner L notch corner
            CHECK(img[90 * W + 60] == wallPixels[90 * W + 60]);
            CHECK(img[89 * W + 60] == wallPixels[89 * W + 60]);
        }

        // 5c. Adjacent cubes merge on (shared stencil) vs merge off (separate stencils)
        {
            std::vector<glow::core::BlockVertex> verts;
            std::vector<uint32_t>                indices;
            appendBoxMesh(40.0f, 150.0f, 0.5f, 80.0f, 200.0f, 0.6f, verts, indices);
            const UINT countA = static_cast<UINT>(indices.size());
            appendBoxMesh(80.0f, 150.0f, 0.5f, 120.0f, 200.0f, 0.6f, verts, indices);
            const UINT countB = static_cast<UINT>(indices.size()) - countA;

            std::vector<GlowMaskPass::BlockMaskDraw> mergedDraws{
                {2u, 0u, static_cast<UINT>(indices.size())}
            };
            auto imgMerged = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, mergedDraws, palette, false, false, false, {1.5f, 0.0f}
            );
            CHECK(imgMerged[175 * W + 79] == wallPixels[175 * W + 79]);
            CHECK(imgMerged[175 * W + 80] == wallPixels[175 * W + 80]);

            std::array<UINT, 256> sameColorPalette = palette;
            sameColorPalette[2] = palette[1]; // distinct owner 3, same cyan RGB
            std::vector<GlowMaskPass::BlockMaskDraw> splitDraws{
                {2u, 0u, countA},
                {3u, countA, countB}
            };
            auto imgSplit = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, splitDraws, sameColorPalette, false, false, false, {1.5f, 0.0f}
            );
            CHECK(isCyanish(imgSplit[175 * W + 79]) || isCyanish(imgSplit[175 * W + 80]));
        }

        // 5d. Entity vs block mixed depth ordering (flip entity depth vs block depth)
        {
            std::vector<glow::core::BlockVertex> vertsClose;
            std::vector<uint32_t>                idxClose;
            appendBoxMesh(70.0f, 70.0f, 0.3f, 130.0f, 130.0f, 0.4f, vertsClose, idxClose);
            std::vector<GlowMaskPass::BlockMaskDraw> drawsClose{{2u, 0u, static_cast<UINT>(idxClose.size())}};
            std::vector<DrawQuad> entityFar{{40, 40, 110, 110, 0.6f, 1}};
            auto imgBlockFront = renderMixedAndRead(
                passFwd, entityFar, vpOrtho, vertsClose, idxClose, drawsClose, palette, false, true, true, {1.5f, 0.0f}
            );
            CHECK(isCyanish(imgBlockFront[95 * W + 69]));
            CHECK(imgBlockFront[90 * W + 110] == wallPixels[90 * W + 110]);

            std::vector<glow::core::BlockVertex> vertsFar;
            std::vector<uint32_t>                idxFar;
            appendBoxMesh(70.0f, 70.0f, 0.6f, 130.0f, 130.0f, 0.7f, vertsFar, idxFar);
            std::vector<GlowMaskPass::BlockMaskDraw> drawsFar{{2u, 0u, static_cast<UINT>(idxFar.size())}};
            std::vector<DrawQuad> entityClose{{40, 40, 110, 110, 0.3f, 1}};
            auto imgEntityFront = renderMixedAndRead(
                passFwd, entityClose, vpOrtho, vertsFar, idxFar, drawsFar, palette, false, true, true, {1.5f, 0.0f}
            );
            CHECK(imgEntityFront[95 * W + 69] == wallPixels[95 * W + 69]);
            CHECK(isYellowish(imgEntityFront[90 * W + 110]));
        }

        // 5e. Timed block alpha attenuation
        {
            std::vector<glow::core::BlockVertex>      verts;
            std::vector<uint32_t>                     indices;
            std::vector<GlowMaskPass::BlockMaskDraw>  draws;
            appendBoxMesh(60.0f, 60.0f, 0.5f, 120.0f, 120.0f, 0.6f, verts, indices);
            draws.push_back({2u, 0u, static_cast<UINT>(indices.size())});

            std::array<UINT, 256> fullPal{};
            std::array<UINT, 256> fadePal{};
            fullPal[1] = glow::core::packPaletteEntry(0, 255, 255, 1.0f);
            fadePal[1] = glow::core::packPaletteEntry(0, 255, 255, 0.45f);
            auto imgFull = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, draws, fullPal, false, false, false, {2.0f, 0.0f}
            );
            auto imgFade = renderMixedAndRead(
                passFwd, {}, vpOrtho, verts, indices, draws, fadePal, false, false, false, {2.0f, 0.0f}
            );
            CHECK(channelSum(imgFull[90 * W + 59]) > channelSum(imgFade[90 * W + 59]));
            CHECK(channelSum(imgFade[90 * W + 59]) > channelSum(wallPixels[90 * W + 59]));
        }
    }
}

void runGpuBenchmark(TestDevice& td) {
    constexpr UINT W = 2560, H = 1440;
    std::cout << "\n--- RTX 4060 2560x1440 GPU Timestamp Benchmark ---\n";

    GlowMaskPass pass;
    CHECK(initPass(td, pass, W, H, true));

    D3D12_HEAP_PROPERTIES defHeap{D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    D3D12_HEAP_PROPERTIES rbHeap{D3D12_HEAP_TYPE_READBACK, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};

    D3D12_RESOURCE_DESC rtDesc{};
    rtDesc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    rtDesc.Width            = W;
    rtDesc.Height           = H;
    rtDesc.DepthOrArraySize = 1;
    rtDesc.MipLevels        = 1;
    rtDesc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    rtDesc.SampleDesc       = {1, 0};
    rtDesc.Flags            = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    ComPtr<ID3D12Resource> sceneRt;
    CHECK(SUCCEEDED(td.device->CreateCommittedResource(
        &defHeap, D3D12_HEAP_FLAG_NONE, &rtDesc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&sceneRt)
    )));
    ComPtr<ID3D12DescriptorHeap> rtvHeap;
    D3D12_DESCRIPTOR_HEAP_DESC   rtvInfo{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    CHECK(SUCCEEDED(td.device->CreateDescriptorHeap(&rtvInfo, IID_PPV_ARGS(&rtvHeap))));
    const auto sceneRtv = rtvHeap->GetCPUDescriptorHandleForHeapStart();
    td.device->CreateRenderTargetView(sceneRt.Get(), nullptr, sceneRtv);

    D3D12_QUERY_HEAP_DESC qhd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 2, 0};
    ComPtr<ID3D12QueryHeap> queryHeap;
    CHECK(SUCCEEDED(td.device->CreateQueryHeap(&qhd, IID_PPV_ARGS(&queryHeap))));

    D3D12_RESOURCE_DESC qBufDesc{};
    qBufDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
    qBufDesc.Width            = 16;
    qBufDesc.Height           = 1;
    qBufDesc.DepthOrArraySize = 1;
    qBufDesc.MipLevels        = 1;
    qBufDesc.SampleDesc       = {1, 0};
    qBufDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> queryReadback;
    CHECK(SUCCEEDED(td.device->CreateCommittedResource(&rbHeap, D3D12_HEAP_FLAG_NONE, &qBufDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&queryReadback))));

    UINT64 freq{};
    td.queue->GetTimestampFrequency(&freq);

    std::array<UINT, 256> palette{};
    for (size_t i = 0; i < 32; ++i) palette[i] = 0x01FFCC22u;

    // Build 32 armor-stand-like targets (64 draws: body ~60x140 + base/item ~40x40) spread across 2560x1440
    std::vector<DrawQuad> quads32;
    for (int i = 0; i < 32; ++i) {
        int col = i % 8;
        int row = i / 8;
        int x   = 180 + col * 290;
        int y   = 180 + row * 310;
        quads32.push_back({x, y, x + 68, y + 150, 0.5f, static_cast<UINT>(i + 1)});
        quads32.push_back({x + 12, y + 150, x + 56, y + 178, 0.5f, static_cast<UINT>(i + 1)});
    }
    std::vector<DrawQuad> quads1{quads32[0], quads32[1]};

    auto measureCase = [&](char const* name, std::vector<DrawQuad> const& quads, bool darkEdge, bool halo) {
        constexpr int kWarmup = 16;
        constexpr int kRuns   = 120;
        std::vector<double> samples;
        samples.reserve(kRuns);

        for (int iter = 0; iter < kWarmup + kRuns; ++iter) {
            td.alloc->Reset();
            td.list->Reset(td.alloc.Get(), nullptr);

            td.list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
            pass.begin(*td.list.Get(), true);
            const auto maskRtv = pass.coverageRtv();
            const auto maskDsv = pass.depthDsv();
            const D3D12_VIEWPORT vp{0, 0, static_cast<float>(W), static_cast<float>(H), 0, 1};
            const D3D12_RECT     sc{0, 0, static_cast<LONG>(W), static_cast<LONG>(H)};
            td.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            td.list->RSSetViewports(1, &vp);
            td.list->RSSetScissorRects(1, &sc);
            td.list->OMSetRenderTargets(1, &maskRtv, FALSE, &maskDsv);
            td.list->SetPipelineState(td.drawPsoRev.Get());
            td.list->SetGraphicsRootSignature(td.drawRoot.Get());
            for (auto const& q : quads) recordQuad(*td.list.Get(), W, H, q);
            pass.composite(*td.list.Get(), sceneRtv, palette, true, darkEdge, halo, {1.5f, -0.5f});
            td.list->EndQuery(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

            td.list->ResolveQueryData(queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, queryReadback.Get(), 0);
            td.list->Close();
            ID3D12CommandList* lists[]{td.list.Get()};
            td.queue->ExecuteCommandLists(1, lists);
            td.waitGpu();

            if (iter >= kWarmup) {
                UINT64 ts[2]{};
                void*  p{};
                D3D12_RANGE r{0, 16};
                queryReadback->Map(0, &r, &p);
                std::memcpy(ts, p, sizeof(ts));
                D3D12_RANGE nw{0, 0};
                queryReadback->Unmap(0, &nw);
                samples.push_back(static_cast<double>(ts[1] - ts[0]) * 1000.0 / static_cast<double>(freq));
            }
        }
        std::ranges::sort(samples);
        const double mean   = std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size();
        const double median = samples[samples.size() / 2];
        const double p95    = samples[static_cast<size_t>(samples.size() * 0.95)];
        std::cout << "  " << name << ": median=" << median << " ms, mean=" << mean << " ms, p95=" << p95 << " ms\n";
    };

    measureCase("1 target (darkEdge only)", quads1, true, false);
    measureCase("32 targets (line only)", quads32, false, false);
    measureCase("32 targets (darkEdge only [default])", quads32, true, false);
    measureCase("32 targets (halo only)", quads32, false, true);
    measureCase("32 targets (darkEdge + halo)", quads32, true, true);
}

} // namespace

int main() {
    ComPtr<IDXGIFactory4> factory;
    CHECK(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))));

    // 1. WARP software correctness check
    {
        ComPtr<IDXGIAdapter> warp;
        CHECK(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))));
        TestDevice td;
        CHECK(td.init(warp.Get()));
        runCorrectnessSuite(td, "WARP");
    }

    // 2. Hardware GPU correctness + 2560x1440 benchmark
    ComPtr<IDXGIAdapter1> hw;
    for (UINT i = 0; factory->EnumAdapters1(i, &hw) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        hw->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            hw.Reset();
            continue;
        }
        TestDevice td;
        if (td.init(hw.Get())) {
            std::wcout << L"Hardware GPU: " << desc.Description << L"\n";
            runCorrectnessSuite(td, "Hardware");
            runGpuBenchmark(td);
            break;
        }
        hw.Reset();
    }

    if (gFailures == 0) {
        std::cout << "[PASS] All D3D12 mask checks passed.\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " check(s) failed.\n";
    return 1;
}
