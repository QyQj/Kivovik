module;
#include <d3d11_4.h>
#include <winrt/base.h>

module kivovik.video:capture_source;
import std;
import kivovik.video;
import :gpu_nv12_fused;
import :capture_gpu;

namespace kivovik {
struct CaptureSourceFrame {
    winrt::com_ptr<ID3D11Texture2D> texture;
    DisplayResolution size;
    FusedCursor cursor;
    // Reprocessing a retained texture must not advance the desktop image time.
    std::chrono::steady_clock::time_point acquiredAt = std::chrono::steady_clock::now();
};

winrt::com_ptr<ID3D11Texture2D> createBgraTexture(CaptureGpu& gpu, DisplayResolution size,
    std::span<const std::uint32_t> pixels = {}, UINT extraBindFlags = 0)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | extraBindFlags;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), desc.Width * 4, 0};
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::check_hresult(gpu.device().CreateTexture2D(&desc, pixels.empty() ? nullptr : &data, texture.put()));
    return texture;
}

winrt::com_ptr<ID3D11ShaderResourceView> createBgraView(CaptureGpu& gpu, ID3D11Texture2D& texture)
{
    winrt::com_ptr<ID3D11ShaderResourceView> view;
    winrt::check_hresult(gpu.device().CreateShaderResourceView(&texture, nullptr, view.put()));
    return view;
}
}
