#include "render/GlowMaskTypes.h"

#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>

namespace glow::render {

bool probeAndInstallD3D12Hooks() {
    const auto d3d12 = GetModuleHandleW(L"d3d12.dll");
    const auto create =
        d3d12 ? reinterpret_cast<decltype(&D3D12CreateDevice)>(GetProcAddress(d3d12, "D3D12CreateDevice")) : nullptr;
    Microsoft::WRL::ComPtr<ID3D12Device>              device;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator>    allocator;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
    if (!create || FAILED(create(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))
        || FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)))
        || FAILED(device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)
        ))) {
        return false;
    }
    installD3D12Hooks(device.Get(), list.Get());
    return true;
}

} // namespace glow::render
