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
        : encoder_(std::move(backend)), regional_(config.regionalChroma),
          weightSize_(config.regionalWeights ? encoder_->caps().roiBlockSize : 0),
          packer_(*static_cast<ID3D11Device*>(config.nativeD3d11Device))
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
            .roiBlockSize = weightSize_,
            .supportsLiveBitrate = encoder_->caps().supportsLiveBitrate,
            .reportsFrameQp = encoder_->caps().reportsFrameQp,
            .maxRoiRectangles = encoder_->caps().maxRoiRectangles};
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
        const bool refresh = params.refMode == ReferenceMode::ForceKeyFrame;
        bool regional = regional_ && !refresh && !params.auxTiles.empty();
        const bool sendMain = !regional || std::ranges::any_of(params.mainTiles, [](auto word) { return word != 0; });
        const auto mapBytes = regional ? 2 * params.auxTiles.size_bytes() : 0;
        if (destination.size() <= chromaSubframeHeaderBytes + mapBytes) return {};
        auto buffer = destination.subspan(chromaSubframeHeaderBytes + mapBytes);
        std::optional<std::array<EncodeFrameResult, 2>> pair;
        if (!regional_ && params.refMode == ReferenceMode::NormalP)
            pair = encoder_->encodeNv12Pair(surfaces_[0].get(), surfaces_[1].get(), params, buffer);

        const auto picture = [&](int index, const EncodeFrameParams& request) -> std::optional<EncodeFrameResult> {
            auto result = pair ? std::optional{(*pair)[index]}
                               : encoder_->encode({.gpuD3d11Nv12Texture = surfaces_[index].get()}, request, buffer);
            if (!result || !result->isHardware || result->needsInput || !result->payloadBytes
                || result->payloadBytes > buffer.size()) return {};
            return result;
        };

        EncodeFrameResult result;
        std::size_t mainSize = 0, auxSize = 0;
        if (sendMain) {
            auto request = params;
            if (!regional) request.roiBlocks = {};
            if (regional && encoder_->caps().maxLtrFrames >= 2) {
                if (afterAux_ && mainSlot_ >= 0) {
                    request.refMode = ReferenceMode::RecoverFromLtr;
                    request.ltrSlot = static_cast<std::uint8_t>(mainSlot_);
                } else {
                    request.refMode = ReferenceMode::MarkLtr;
                    request.ltrSlot = mainSlot_ == 0 ? 1 : 0;
                }
            }
            auto main = picture(0, request);
            if (!main) return {};
            result = *main;
            result.usedMainReference = request.refMode == ReferenceMode::RecoverFromLtr
                && (main->referencedLtrMask & (1u << request.ltrSlot));
            if (refresh || main->isKeyFrame || main->markedLtrSlot >= 0) mainSlot_ = main->markedLtrSlot;
            afterAux_ = false;
            mainSize = main->payloadBytes;
            if (regional && main->isKeyFrame) {
                // A driver-initiated IDR must also refresh both cached views.
                std::memmove(destination.data() + chromaSubframeHeaderBytes, buffer.data(), mainSize);
                regional = false;
                buffer = destination.subspan(chromaSubframeHeaderBytes);
            }
            buffer = buffer.subspan(mainSize);
        }
        if (!regional || params.sendAux) {
            auto request = params;
            request.refMode = ReferenceMode::NormalP;
            if (regional_) request.minQp = 0;
            request.roiBlocks = regional ? params.auxRoiBlocks : std::span<const RoiBlockClass>{};
            const auto aux = picture(1, request);
            if (!aux) return {};
            auxSize = aux->payloadBytes;
            afterAux_ = true;
            if (!sendMain) {
                if (aux->isKeyFrame) {
                    // An auxiliary IDR cannot restart the desktop. Replace it with a complete refresh.
                    request.refMode = ReferenceMode::ForceKeyFrame;
                    return encode(input, request, destination);
                }
                result = *aux;
            } else {
                result.encodeTimeUs += aux->encodeTimeUs;
                result.maxAuBytes = result.maxAuBytes && aux->maxAuBytes ? result.maxAuBytes + aux->maxAuBytes : 0;
                result.qpReported &= aux->qpReported;
                if (result.qpReported) {
                    result.avgQp = static_cast<std::uint8_t>((result.avgQp + aux->avgQp + 1) / 2);
                    result.maxQp = std::max(result.maxQp, aux->maxQp);
                }
            }
            result.auxRoiAttached = aux->roiAttached;
            if (aux->isKeyFrame) mainSlot_ = -1;
        }
        // Paired LTRs are local prediction hints, never transport recovery points.
        result.markedLtrSlot = -1;
        result.referencedLtrMask = 0;
        writeChromaSizes(destination, mainSize, auxSize);
        if (regional) {
            destination[0] |= std::byte{0x80};
            auto maps = destination.subspan(chromaSubframeHeaderBytes, mapBytes);
            const auto half = mapBytes / 2;
            if (sendMain) std::memcpy(maps.data(), params.mainTiles.data(), half);
            else std::memset(maps.data(), 0, half);
            std::memcpy(maps.data() + half, params.auxTiles.data(), half);
        }
        result.auxiliaryBytes = auxSize;
        result.payloadBytes = chromaSubframeHeaderBytes + (regional ? mapBytes : 0) + mainSize + auxSize;
        return result;
    }

private:
    std::unique_ptr<VideoEncoderBackend> encoder_;
    bool regional_;
    std::uint16_t weightSize_;
    bool afterAux_ = false;
    int mainSlot_ = -1;
    Chroma444Packer packer_;
    EncoderSurfaces surfaces_;
    Microsoft::WRL::ComPtr<ID3D11Multithread> threads_;
};
}
