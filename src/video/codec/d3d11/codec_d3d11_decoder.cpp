module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
}
#include <wrl/client.h>

module kivovik.video:d3d11_decoder;

import kivovik.video;
import :ffmpeg;
import :d3d11_encoder;
import std;

namespace kivovik {

using Microsoft::WRL::ComPtr;

class D3D11DecoderOutput {
public:
    explicit D3D11DecoderOutput(ID3D11Device* displayDevice)
        : device(displayDevice)
    {
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        ComPtr<ID3D11Multithread> multithread;
        check(device.As(&multithread), "Share the decoder D3D11 context with FFmpeg");
        multithread->SetMultithreadProtected(TRUE);

        ffmpegDevice = deviceContext(*device.Get());
    }
    Buffer ffmpegDevice;
    struct Nv12Surface {
        ComPtr<ID3D11Texture2D> texture;
        UINT slice;
        D3D11_TEXTURE2D_DESC desc;
    };

    static Nv12Surface surfaceOf(const AVFrame& frame, int width, int height)
    {
        Nv12Surface result{reinterpret_cast<ID3D11Texture2D*>(frame.data[0]), static_cast<UINT>(reinterpret_cast<uintptr_t>(frame.data[1])), {}};
        result.texture->GetDesc(&result.desc);
        if (result.desc.Format != DXGI_FORMAT_NV12 || result.desc.Width < static_cast<UINT>(width)
            || result.desc.Height < static_cast<UINT>(height))
            throw std::runtime_error("Unexpected NV12 decoder texture");
        return result;
    }

    std::shared_ptr<void> combine(const AVFrame* main, const AVFrame* aux, int width, int height,
                                  std::span<const std::byte> maps)
    {
        const auto first = surfaceOf(main ? *main : *aux, chroma444Dimension(width), chroma444Dimension(height));
        const auto second = surfaceOf(aux ? *aux : *main, chroma444Dimension(width), chroma444Dimension(height));
        constexpr UINT required = D3D11_BIND_DECODER | D3D11_BIND_SHADER_RESOURCE;
        if ((first.desc.BindFlags & required) != required || (second.desc.BindFlags & required) != required)
            throw std::runtime_error("Paired 4:4:4 requires shader-readable NV12 hardware decoder surfaces");
        if (!compositor) compositor.emplace(*device.Get());
        return compositor->combine(*first.texture.Get(), first.slice, *second.texture.Get(), second.slice, width, height,
            maps, main != nullptr, aux != nullptr);
    }

private:
    ComPtr<ID3D11Device> device;
    std::optional<Chroma444Compositor> compositor;
};
}
