module;
#include <windows.h>
#include <d3d11_4.h>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libswscale/swscale.h>
}

module kivovik.video;

import :ffmpeg;
import :ffmpeg_encoder;
import :cpu_pixels;
import std;

namespace kivovik {

struct SoftwareVideoEncoder::Impl : Encoder {
    Frame input{allocated(av_frame_alloc())};
    std::vector<BYTE> nv12;
    std::unique_ptr<SwsContext, decltype(&sws_freeContext)> converter{nullptr, sws_freeContext};
    Impl(int w, int h, VideoSettings settings) : Encoder(w, h, settings, nullptr)
    {
        if (settings.nativeHevc444) return;
        input->width = w;
        input->height = h;
        input->format = context->pix_fmt;
        avCheck(av_frame_get_buffer(input.get(), 32), "Allocate software encoder image");
    }

    // Synthetic HEVC pictures for capability checks and software tests only.
    std::optional<EncodedVideoFrame> encodeReference444(const uint8_t* bgra, int stride, bool refresh = false)
    {
        if (!converter) {
            input->width = width;
            input->height = height;
            input->format = context->pix_fmt;
            avCheck(av_frame_get_buffer(input.get(), 32), "Allocate native 4:4:4 picture");
            converter.reset(sws_getContext(width, height, AV_PIX_FMT_BGRA, width, height, context->pix_fmt,
                SWS_POINT | SWS_FULL_CHR_H_INP | SWS_FULL_CHR_H_INT, nullptr, nullptr, nullptr));
            const auto* matrix = sws_getCoefficients(SWS_CS_ITU709);
            if (!converter || sws_setColorspaceDetails(converter.get(), matrix, 1, matrix, 0, 0, 1 << 16, 1 << 16) < 0)
                throw std::runtime_error("Configure BT.709 4:4:4 conversion");
        }
        avCheck(av_frame_make_writable(input.get()), "Reuse native 4:4:4 picture");
        const uint8_t* planes[]{bgra, nullptr, nullptr, nullptr};
        const int strides[]{stride, 0, 0, 0};
        if (sws_scale(converter.get(), planes, strides, 0, height, input->data, input->linesize) != height)
            throw std::runtime_error("Convert BGRA to native 4:4:4");
        return Encoder::encode(*input, refresh);
    }

    std::optional<EncodedVideoFrame> encodeNv12(const CpuNv12View& image, bool refresh)
    {
        if (settings.chroma444) throw std::invalid_argument("NV12 input cannot supply full chroma");
        const auto valid = [&](std::span<const std::byte> plane, std::size_t stride, int rows) {
            return stride >= width && plane.size() >= width && stride <= (plane.size() - width) / (rows - 1);
        };
        if (image.width != width || image.height != height || !valid(image.yPlane, image.yStride, height)
            || !valid(image.uvPlane, image.uvStride, height / 2)) throw std::invalid_argument("Invalid NV12 planes");
        avCheck(av_frame_make_writable(input.get()), "Reuse encoder image");
        for (int y = 0; y < height; ++y)
            std::memcpy(input->data[0] + y * input->linesize[0], image.yPlane.data() + y * image.yStride, width);
        for (int y = 0; y < height / 2; ++y) {
            const auto* uv = reinterpret_cast<const BYTE*>(image.uvPlane.data() + y * image.uvStride);
            for (int x = 0; x < width / 2; ++x) {
                input->data[1][y * input->linesize[1] + x] = *uv++;
                input->data[2][y * input->linesize[2] + x] = *uv++;
            }
        }
        return Encoder::encode(*input, refresh);
    }
};

SoftwareVideoEncoder::SoftwareVideoEncoder(int width, int height, VideoSettings settings)
    : impl(std::make_unique<Impl>(width, height, settings)) {}
SoftwareVideoEncoder::~SoftwareVideoEncoder() = default;

bool SoftwareVideoEncoder::supportsIndependentRefresh() const { return impl->supportsIndependentRefresh(); }

bool SoftwareVideoEncoder::tryUpdateBitrate(unsigned bitrate)
{
    if (bitrate < minEncoderBitrate || bitrate > maxVideoBitrate || impl->settings.codec != VideoCodec::h264)
        return false;
    // libx264 reads bitrate and VBV changes from its codec context on the next frame.
    impl->setRate(bitrate);
    return true;
}

std::optional<EncodedVideoFrame> SoftwareVideoEncoder::encode(std::span<const std::uint32_t> bgra, bool refresh)
{
    if (bgra.size() != std::size_t(impl->width) * impl->height) throw std::invalid_argument("Invalid BGRA input size");
    if (impl->settings.nativeHevc444)
        return impl->encodeReference444(reinterpret_cast<const BYTE*>(bgra.data()), impl->width * 4, refresh);
    impl->nv12.resize(bgra.size() * 3 / 2);
    toNv12(bgra, impl->nv12.data(), impl->width, impl->height);
    return encodeNv12(std::as_bytes(std::span(impl->nv12)), refresh);
}

std::optional<EncodedVideoFrame> SoftwareVideoEncoder::encodeNv12(std::span<const std::byte> nv12, bool refresh)
{
    auto view = CpuNv12View::fromContiguous(nv12, impl->width, impl->height);
    if (!view || nv12.size() != view->yPlane.size() + view->uvPlane.size()) throw std::invalid_argument("Invalid NV12 input size");
    return impl->encodeNv12(*view, refresh);
}

std::optional<EncodedVideoFrame> SoftwareVideoEncoder::encodeNv12(const CpuNv12View& nv12, bool refresh)
{
    return impl->encodeNv12(nv12, refresh);
}
}
