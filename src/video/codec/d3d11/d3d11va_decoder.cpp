module;
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <QLoggingCategory>
#include <QScopeGuard>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
}

module kivovik.video;

import :ffmpeg;
import :h264_au_tracker;
import :d3d11va_video_context_proxy;
import std;

namespace kivovik {
namespace {
using Microsoft::WRL::ComPtr;
constexpr char convertNv12[] = R"(
Texture2DArray<float> luma : register(t0);
Texture2DArray<float2> chroma : register(t1);
RWTexture2D<float4> rgba : register(u0);

[numthreads(16, 16, 1)]
void convert(uint3 pixel : SV_DispatchThreadID)
{
    uint width, height;
    rgba.GetDimensions(width, height);
    if (pixel.x >= width || pixel.y >= height) return;
    float y = (luma.Load(int4(pixel.xy, 0, 0)) * 255 - 16) / 219;
    float2 uv = (chroma.Load(int4(pixel.xy / 2, 0, 0)) * 255 - 128) / 224;
    rgba[pixel.xy] = float4(saturate(y + float3(1.5748 * uv.y,
        -0.187324 * uv.x - 0.468124 * uv.y, 1.8556 * uv.x)), 1);
}
)";

class D3d11vaDecoder final : public VideoDecoderBackend {
public:
    D3d11vaDecoder(VideoCodec format, ID3D11Device& device)
        : format_(format), device_(&device), pending_(allocated(av_frame_alloc())),
          latest_(allocated(av_frame_alloc())), packet_(allocated(av_packet_alloc()))
    {
        device_->GetImmediateContext(&context_);
        check(context_.As(&threads_), "Share D3D11 video context");
        threads_->SetMultithreadProtected(TRUE);
        ffmpegDevice_ = format == VideoCodec::h264
            ? deviceContext(device, makeD3d11vaVideoContextProxy(*context_.Get(), tracker_).Get())
            : deviceContext(device);
    }
    bool decodePacket(std::span<const std::byte> accessUnit, const FrameMeta& meta) override
    {
        if (meta.codec != format_ || !validVideoSize(meta.encodedWidth, meta.encodedHeight)
            || accessUnit.empty() || accessUnit.size() > maxDesktopFrameBytes)
            throw KeyFrameRequired("Invalid D3D11VA access unit");
        checkDevice();
        const auto distance = meta.frameId && meta_.frameId ? meta.frameId - meta_.frameId : 0u;
        const auto start = Clock::now();
        const DisplayResolution size{meta.encodedWidth, meta.encodedHeight};
        try {
            if (!decoder_ || size != size_ || meta.streamStart) {
                if (!meta.isKeyFrame) throw KeyFrameRequired("D3D11VA requires an independent key frame at the new encoded size");
                configure(size);
            }
            decode(accessUnit, meta.isKeyFrame, distance);
        } catch (const KeyFrameRequired&) {
            decoder_.reset();
            av_frame_unref(latest_.get());
            throw;
        } catch (const std::runtime_error& error) {
            checkDevice();
            if (!meta.isKeyFrame) {
                av_frame_unref(latest_.get());
                throw KeyFrameRequired(error.what());
            }
            if (!shaderSurfaces_ || decoder_) throw;
            qInfo("D3D11VA decoder rejected shader-readable surfaces; retrying with VideoProcessor");
            preferShader_ = false;
            configure(size);
            decode(accessUnit, true, 0);
        }
        meta_ = meta;
        decodeTimeUs_ = elapsedUs(start);
        return true;
    }
    DecodedPresentFrame presentLatest(int sourceWidth, int sourceHeight) override
    {
        if (!latest_->buf[0]) return {};
        checkDevice();
        const auto start = Clock::now();
        auto& texture = *reinterpret_cast<ID3D11Texture2D*>(latest_->data[0]);
        const auto slice = static_cast<UINT>(reinterpret_cast<std::uintptr_t>(latest_->data[1]));
        D3D11_TEXTURE2D_DESC desc{};
        texture.GetDesc(&desc);
        if (desc.Format != DXGI_FORMAT_NV12 || desc.Width < UINT(size_.width)
            || desc.Height < UINT(size_.height) || slice >= desc.ArraySize)
            throw std::runtime_error("Unexpected D3D11VA NV12 surface");
        auto slot = nextSlot();
        if (!slot) return {};
        auto& rgba = *static_cast<ID3D11Texture2D*>(slot.get());

        threads_->Enter();
        const auto unlock = qScopeGuard([&] { threads_->Leave(); });
        if (shaderSurfaces_) {
            try {
                compute(texture, slice, rgba);
            } catch (const std::runtime_error& failure) {
                checkDevice();
                qInfo("D3D11VA shader conversion unavailable: %s", failure.what());
                shaderSurfaces_ = false;
            }
        }
        if (!shaderSurfaces_) videoProcess(texture, slice, desc, rgba);
        checkDevice();
        if (!std::exchange(reportedPath_, true))
            qInfo("D3D11VA presentation: %s", shaderSurfaces_ ? "compute shader direct read" : "VideoProcessor");
        return {.width = size_.width, .height = size_.height,
            .sourceWidth = sourceWidth > 0 ? sourceWidth : (meta_.sourceWidth > 0 ? meta_.sourceWidth : size_.width),
            .sourceHeight = sourceHeight > 0 ? sourceHeight : (meta_.sourceHeight > 0 ? meta_.sourceHeight : size_.height),
            .decodeTimeUs = decodeTimeUs_ + elapsedUs(start), .hardwareDecoded = true,
            .d3d11RgbaTexture = std::move(slot)};
    }
private:
    void checkDevice() const { check(device_->GetDeviceRemovedReason(), "D3D11VA display device lost"); }
    static AVPixelFormat chooseFormat(AVCodecContext* decoder, const AVPixelFormat* choices)
    {
        auto& self = *static_cast<D3d11vaDecoder*>(decoder->opaque);
        while (*choices != AV_PIX_FMT_NONE && *choices != AV_PIX_FMT_D3D11) ++choices;
        if (*choices == AV_PIX_FMT_NONE) return AV_PIX_FMT_NONE;
        for (const bool shader : {true, false}) {
            if (shader && !self.preferShader_) continue;
            AVBufferRef* frames = nullptr;
            if (avcodec_get_hw_frames_parameters(decoder, decoder->hw_device_ctx, *choices, &frames) < 0) break;
            Buffer owner(frames);
            auto* params = reinterpret_cast<AVHWFramesContext*>(frames->data);
            if (shader) static_cast<AVD3D11VAFramesContext*>(params->hwctx)->BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            if (av_hwframe_ctx_init(frames) < 0) continue;
            self.shaderSurfaces_ = shader;
            av_buffer_unref(&decoder->hw_frames_ctx);
            decoder->hw_frames_ctx = owner.release();
            return *choices;
        }
        return AV_PIX_FMT_NONE;
    }

    void configure(DisplayResolution size)
    {
        av_frame_unref(latest_.get());
        av_frame_unref(pending_.get());
        decoder_.reset();
        tracker_ = {};
        slots_ = {};
        slotIndex_ = 0;
        processor_.Reset();
        enumerator_.Reset();
        shaderSurfaces_ = false;
        reportedPath_ = false;
        const auto* codec = decoderFor(format_, true);
        if (!codec) throw std::runtime_error("FFmpeg decoder unavailable");
        decoder_.reset(allocated(avcodec_alloc_context3(codec)));
        decoder_->thread_count = 1;
        decoder_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        decoder_->max_pixels = static_cast<std::int64_t>(size.width + 128) * (size.height + 128);
        decoder_->opaque = this;
        decoder_->hw_device_ctx = allocated(av_buffer_ref(ffmpegDevice_.get()));
        decoder_->get_format = chooseFormat;
        avCheck(avcodec_open2(decoder_.get(), codec, nullptr), "Open D3D11VA decoder");
        size_ = size;
    }
    void decode(std::span<const std::byte> bytes, bool idr, unsigned distance)
    {
        if (format_ != VideoCodec::h264) {
            if (!idr && distance > 1) throw KeyFrameRequired("Missing reference frame");
            auto invalidate = qScopeGuard([&] { decoder_.reset(); });
            if (!receiveD3d11vaPicture(*decoder_, *packet_, *pending_, bytes, size_.width, size_.height))
                throw std::runtime_error("D3D11VA produced no low-delay picture");
            checkDevice();
            invalidate.dismiss();
            std::swap(latest_, pending_);
            av_frame_unref(pending_.get());
            return;
        }
        const auto previous = tracker_;
        auto rollback = qScopeGuard([&] { tracker_ = previous; });
        const auto status = tracker_.prepare(bytes, idr, distance);
        if (status != H264AuTracker::Result::accepted)
            throw KeyFrameRequired(status == H264AuTracker::Result::needsIdr
                ? "D3D11VA requires an IDR after a missing access unit" : "Invalid D3D11VA access unit header");
        // FFmpeg submits picture parameters synchronously with thread_count=1.
        auto invalidate = qScopeGuard([&] { decoder_.reset(); });
        const bool received = receiveD3d11vaPicture(*decoder_, *packet_, *pending_, bytes, size_.width, size_.height);
        checkDevice();
        if (!received) {
            if (tracker_.patched) throw KeyFrameRequired("D3D11VA requires an IDR after LTR produced no picture");
            throw std::runtime_error("D3D11VA produced no H.264 picture");
        }
        invalidate.dismiss();
        rollback.dismiss();
        std::swap(latest_, pending_);
        av_frame_unref(pending_.get());
    }

    std::shared_ptr<void> nextSlot()
    {
        for (std::size_t remaining = slots_.size(); remaining; --remaining) {
            auto& slot = slots_[slotIndex_];
            slotIndex_ = (slotIndex_ + 1) % slots_.size();
            if (!slot) {
                const D3D11_TEXTURE2D_DESC desc{.Width = static_cast<UINT>(size_.width),
                    .Height = static_cast<UINT>(size_.height), .MipLevels = 1, .ArraySize = 1,
                    .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
                    .BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS};
                ComPtr<ID3D11Texture2D> texture;
                check(device_->CreateTexture2D(&desc, nullptr, &texture), "Allocate pooled RGBA display texture");
                slot = std::shared_ptr<void>(texture.Detach(), [](ID3D11Texture2D* texture) { texture->Release(); });
            }
            if (slot.use_count() == 1) return slot;
        }
        return {};
    }

    void compute(ID3D11Texture2D& texture, UINT slice, ID3D11Texture2D& rgba)
    {
        if (!shader_) {
            check(device_.As(&planeDevice_), "Get D3D11 planar SRV support");
            ComPtr<ID3DBlob> code;
            check(D3DCompile(convertNv12, sizeof(convertNv12) - 1, "NV12 to RGBA", nullptr, nullptr, "convert",
                "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr), "Compile NV12 display shader");
            check(device_->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader_),
                "Create NV12 display shader");
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC1 desc{};
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipLevels = desc.Texture2DArray.ArraySize = 1;
        desc.Texture2DArray.FirstArraySlice = slice;
        desc.Format = DXGI_FORMAT_R8_UNORM;
        ComPtr<ID3D11ShaderResourceView1> luma, chroma;
        check(planeDevice_->CreateShaderResourceView1(&texture, &desc, &luma), "Bind decoder luma slice");
        desc.Format = DXGI_FORMAT_R8G8_UNORM;
        desc.Texture2DArray.PlaneSlice = 1;
        check(planeDevice_->CreateShaderResourceView1(&texture, &desc, &chroma), "Bind decoder chroma slice");
        ComPtr<ID3D11UnorderedAccessView> output;
        check(device_->CreateUnorderedAccessView(&rgba, nullptr, &output), "Bind RGBA display target");
        ID3D11ShaderResourceView* planes[]{luma.Get(), chroma.Get()};
        ID3D11UnorderedAccessView* targets[]{output.Get()};
        context_->CSSetShader(shader_.Get(), nullptr, 0);
        context_->CSSetShaderResources(0, 2, planes);
        context_->CSSetUnorderedAccessViews(0, 1, targets, nullptr);
        context_->Dispatch((size_.width + 15) / 16, (size_.height + 15) / 16, 1);
        planes[0] = planes[1] = nullptr;
        targets[0] = nullptr;
        context_->CSSetShaderResources(0, 2, planes);
        context_->CSSetUnorderedAccessViews(0, 1, targets, nullptr);
        context_->CSSetShader(nullptr, nullptr, 0);
    }

    void videoProcess(ID3D11Texture2D& texture, UINT slice, const D3D11_TEXTURE2D_DESC& desc, ID3D11Texture2D& rgba)
    {
        if (!processor_) {
            check(device_.As(&videoDevice_), "Get D3D11 video device");
            check(context_.As(&videoContext_), "Get D3D11 video context");
            const D3D11_VIDEO_PROCESSOR_CONTENT_DESC content{
                .InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, .InputFrameRate = {60, 1},
                .InputWidth = desc.Width, .InputHeight = desc.Height, .OutputFrameRate = {60, 1},
                .OutputWidth = static_cast<UINT>(size_.width), .OutputHeight = static_cast<UINT>(size_.height),
                .Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED};
            check(videoDevice_->CreateVideoProcessorEnumerator(&content, &enumerator_), "Enumerate NV12 display conversions");
            check(videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_), "Create display video processor");
            const RECT visible{0, 0, size_.width, size_.height};
            videoContext_->VideoProcessorSetStreamSourceRect(processor_.Get(), 0, TRUE, &visible);
            videoContext_->VideoProcessorSetStreamDestRect(processor_.Get(), 0, TRUE, &visible);
            videoContext_->VideoProcessorSetOutputTargetRect(processor_.Get(), TRUE, &visible);
            videoContext_->VideoProcessorSetStreamAutoProcessingMode(processor_.Get(), 0, FALSE);
            videoContext_->VideoProcessorSetStreamColorSpace1(processor_.Get(), 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
            videoContext_->VideoProcessorSetOutputColorSpace1(processor_.Get(), DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        }
        const D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{
            .ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D, .Texture2D = {.ArraySlice = slice}};
        const D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D};
        ComPtr<ID3D11VideoProcessorInputView> input;
        ComPtr<ID3D11VideoProcessorOutputView> output;
        check(videoDevice_->CreateVideoProcessorInputView(&texture, enumerator_.Get(), &inputDesc, &input), "Open NV12 decoder slice");
        check(videoDevice_->CreateVideoProcessorOutputView(&rgba, enumerator_.Get(), &outputDesc, &output), "Open RGBA display target");
        D3D11_VIDEO_PROCESSOR_STREAM stream{};
        stream.Enable = TRUE;
        stream.pInputSurface = input.Get();
        check(videoContext_->VideoProcessorBlt(processor_.Get(), output.Get(), 0, 1, &stream), "Convert NV12 with VideoProcessor");
    }

    VideoCodec format_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11Multithread> threads_;
    H264AuTracker tracker_;
    Buffer ffmpegDevice_;
    Context decoder_;
    Frame pending_, latest_;
    Packet packet_;
    DisplayResolution size_;
    FrameMeta meta_;
    std::uint32_t decodeTimeUs_ = 0;
    std::array<std::shared_ptr<void>, 8> slots_;
    std::size_t slotIndex_ = 0;
    bool preferShader_ = true, shaderSurfaces_ = false, reportedPath_ = false;
    ComPtr<ID3D11Device3> planeDevice_;
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext1> videoContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
};
}
std::unique_ptr<VideoDecoderBackend> makeD3d11vaDecoder(VideoCodec format, void* d3d11DisplayDevice)
{
    auto* device = static_cast<ID3D11Device*>(d3d11DisplayDevice);
    if (!device || !usesVideoPipeline(format)) return {};
    check(device->GetDeviceRemovedReason(), "D3D11VA display device lost");
    return std::make_unique<D3d11vaDecoder>(format, *device);
}
}
