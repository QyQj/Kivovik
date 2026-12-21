module;
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <QScopeGuard>

module video_lab.adapters;
import std;

namespace lab {
using Microsoft::WRL::ComPtr;

static bool isRenderAdapter(LUID luid)
{
    // An indirect display can advertise its rendering GPU's name with a separate LUID.
    D3DKMT_OPENADAPTERFROMLUID open{};
    open.AdapterLuid = luid;
    if (D3DKMTOpenAdapterFromLuid(&open) < 0) return false;
    const auto close = qScopeGuard([&] {
        D3DKMT_CLOSEADAPTER handle{open.hAdapter};
        D3DKMTCloseAdapter(&handle);
    });
    D3DKMT_ADAPTERTYPE type{};
    D3DKMT_QUERYADAPTERINFO query{open.hAdapter, KMTQAITYPE_ADAPTERTYPE, &type, sizeof(type)};
    return D3DKMTQueryAdapterInfo(&query) >= 0 && type.RenderSupported
        && !type.IndirectDisplayDevice && !type.SoftwareDevice;
}

std::vector<Adapter> enumerateAdapters()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        throw std::runtime_error("无法创建 DXGI 工厂");
    std::vector<Adapter> result;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> gpu;
        const HRESULT hr = factory->EnumAdapters1(i, &gpu);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(hr) || FAILED(gpu->GetDesc1(&desc)))
            throw std::runtime_error("无法枚举 DXGI 显卡");
        if (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) continue;
        if (!isRenderAdapter(desc.AdapterLuid)) continue;
        Adapter adapter{std::bit_cast<std::uint64_t>(desc.AdapterLuid), desc.Description};
        switch (desc.VendorId) {
        case 0x8086: adapter.vendor = "intel"; adapter.encoder = L"Intel QSV"; break;
        case 0x10de: adapter.vendor = "nvidia"; adapter.encoder = L"NVENC"; break;
        case 0x1002: adapter.vendor = "amd"; adapter.encoder = L"AMF"; break;
        default: continue;
        }
        if (std::ranges::find(result, adapter.luid, &Adapter::luid) == result.end())
            result.push_back(std::move(adapter));
    }
    return result;
}

bool textureMatches(void* nativeTexture, std::uint64_t luid)
{
    ComPtr<ID3D11Device> device;
    static_cast<ID3D11Texture2D*>(nativeTexture)->GetDevice(&device);
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc{};
    return SUCCEEDED(device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter))
        && SUCCEEDED(adapter->GetDesc(&desc)) && std::bit_cast<std::uint64_t>(desc.AdapterLuid) == luid;
}
}
