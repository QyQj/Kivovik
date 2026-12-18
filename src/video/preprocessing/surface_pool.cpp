module;
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video:surface_pool;
import std;
import kivovik.video;
import :gpu_preprocess_timing;

namespace kivovik {
struct PreprocessedSurface {
    GpuPreprocessTiming timing;
    winrt::com_ptr<ID3D11Texture2D> nv12, rgb;
    std::array<winrt::com_ptr<ID3D11UnorderedAccessView1>, 2> uavs;
    std::array<winrt::com_ptr<ID3D11ShaderResourceView1>, 2> srvs;
};

class SurfacePool {
public:
    static HRESULT createSurface(ID3D11Device3& device, DisplayResolution size, PreprocessedSurface& surface)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.width;
        desc.Height = size.height;
        desc.Format = DXGI_FORMAT_NV12;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (const auto hr = device.CreateTexture2D(&desc, nullptr, surface.nv12.put()); FAILED(hr)) return hr;
        constexpr DXGI_FORMAT formats[]{DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8G8_UNORM};
        for (UINT plane = 0; plane != 2; ++plane) {
            D3D11_UNORDERED_ACCESS_VIEW_DESC1 uav{};
            uav.Format = formats[plane];
            uav.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            uav.Texture2D.PlaneSlice = plane;
            if (const auto hr = device.CreateUnorderedAccessView1(surface.nv12.get(), &uav, surface.uavs[plane].put());
                FAILED(hr)) return hr;
            D3D11_SHADER_RESOURCE_VIEW_DESC1 srv{};
            srv.Format = formats[plane];
            srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            srv.Texture2D.MipLevels = 1;
            srv.Texture2D.PlaneSlice = plane;
            if (const auto hr = device.CreateShaderResourceView1(surface.nv12.get(), &srv, surface.srvs[plane].put());
                FAILED(hr)) return hr;
        }
        return S_OK;
    }

    static void createRgbSurface(ID3D11Device3& device, DisplayResolution size, PreprocessedSurface& surface)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = size.width;
        desc.Height = size.height;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        winrt::check_hresult(device.CreateTexture2D(&desc, nullptr, surface.rgb.put()));
        winrt::check_hresult(device.CreateUnorderedAccessView1(surface.rgb.get(), nullptr, surface.uavs[0].put()));
        winrt::check_hresult(device.CreateShaderResourceView1(surface.rgb.get(), nullptr, surface.srvs[0].put()));
    }

    SurfacePool(ID3D11Device3& device, DisplayResolution size, bool fullChroma = false)
    {
        for (auto& slot : slots_) {
            slot = std::make_shared<PreprocessedSurface>();
            if (fullChroma) createRgbSurface(device, size, *slot);
            else winrt::check_hresult(createSurface(device, size, *slot));
            slot->timing.initialize(device);
        }
    }

    // Only the capture thread acquires. Latest, previous and encoder references
    // keep the slot's atomic shared_ptr reference count above one until released.
    std::shared_ptr<PreprocessedSurface> acquire() const
    {
        for (const auto& slot : slots_) {
            if (slot.use_count() == 1) return slot;
        }
        throw std::logic_error("All four encoder surfaces are in use");
    }

private:
    std::array<std::shared_ptr<PreprocessedSurface>, 4> slots_;
};
}
