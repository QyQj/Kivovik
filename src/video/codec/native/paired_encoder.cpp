module;
#include <d3d11_4.h>
#include <wrl/client.h>
#include <QScopeGuard>

module kivovik.video:paired_encoder;
import kivovik.video;
import :d3d11_encoder;
import :frame_payload;
import std;

namespace kivovik {
// One encoder and reference chain for both pictures. The encode thread owns the
// two staging textures until the synchronous hardware submissions have finished.
class PairedEncoder final : public VideoEncoderBackend {
public:
    PairedEncoder(std::unique_ptr<VideoEncoderBackend> backend, const EncoderConfig& config)
        : encoder_(std::move(backend)), packer_(*static_cast<ID3D11Device*>(config.nativeD3d11Device))
    {
        auto* device = static_cast<ID3D11Device*>(config.nativeD3d11Device);
        Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        if (FAILED(context.As(&threads_))) throw std::runtime_error("Cannot lock D3D11 for chroma packing");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = config.width;
        desc.Height = config.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        for (auto& surface : surfaces_) {
            ID3D11Texture2D* texture = nullptr;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)))
                throw std::runtime_error("Cannot allocate paired NV12 textures");
            surface = EncoderSurface(texture, [](ID3D11Texture2D* value) { value->Release(); });
        }
    }

    EncoderBackendCaps caps() const noexcept override
    {
        return {.inputMemory = EncoderInputMemory::GpuD3d11Rgb,
            .supportsLiveBitrate = encoder_->caps().supportsLiveBitrate,
            .reportsFrameQp = encoder_->caps().reportsFrameQp};
    }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> destination) override
    {
        if (!input.gpuD3d11RgbTexture || destination.size() <= chromaSubframeHeaderBytes) return {};
        {
            threads_->Enter();
            const auto unlock = qScopeGuard([&] { threads_->Leave(); });
            packer_.pack(*static_cast<ID3D11Texture2D*>(input.gpuD3d11RgbTexture), surfaces_);
        }
        auto buffer = destination.subspan(chromaSubframeHeaderBytes);
        auto main = encoder_->encode({.gpuD3d11Nv12Texture = surfaces_[0].get()}, params, buffer);
        if (!main || !main->isHardware || main->needsInput || !main->payloadBytes || main->payloadBytes >= buffer.size()) return {};
        buffer = buffer.subspan(main->payloadBytes);
        // Keep the rate controls stable across the pair. Only the main picture starts a refresh.
        auto auxParams = params;
        auxParams.refMode = ReferenceMode::NormalP;
        const auto aux = encoder_->encode({.gpuD3d11Nv12Texture = surfaces_[1].get()}, auxParams, buffer);
        if (!aux || !aux->isHardware || aux->needsInput || !aux->payloadBytes || aux->payloadBytes > buffer.size()) return {};
        writeChromaSizes(destination, main->payloadBytes, aux->payloadBytes);
        main->payloadBytes += chromaSubframeHeaderBytes + aux->payloadBytes;
        main->encodeTimeUs += aux->encodeTimeUs;
        // A zero limit denotes an unrestricted picture, including a forced IDR.
        main->maxAuBytes = main->maxAuBytes && aux->maxAuBytes ? main->maxAuBytes + aux->maxAuBytes : 0;
        main->qpReported = main->qpReported && aux->qpReported;
        if (main->qpReported) {
            main->avgQp = static_cast<std::uint8_t>((main->avgQp + aux->avgQp + 1) / 2);
            main->maxQp = std::max(main->maxQp, aux->maxQp);
        }
        return main;
    }

private:
    std::unique_ptr<VideoEncoderBackend> encoder_;
    Chroma444Packer packer_;
    EncoderSurfaces surfaces_;
    Microsoft::WRL::ComPtr<ID3D11Multithread> threads_;
};
}
