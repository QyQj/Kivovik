module;
extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

module kivovik.video;

import :ffmpeg;
import std;

namespace kivovik {
namespace {
class FfmpegPixelDecoder final : public VideoDecoderBackend {
public:
    FfmpegPixelDecoder(VideoCodec format, const AVCodec* codec)
        : format_(format), context_(allocated(avcodec_alloc_context3(codec))),
          pending_(allocated(av_frame_alloc())), latest_(allocated(av_frame_alloc())),
          packet_(allocated(av_packet_alloc()))
    {
        context_->thread_count = 1;
        context_->flags |= AV_CODEC_FLAG_LOW_DELAY;
        // FFmpeg checks padded allocation dimensions before reporting the cropped picture.
        context_->max_pixels = desktopFrameMaxPixels + 256 * desktopFrameMaxDimension;
        avCheck(avcodec_open2(context_.get(), codec, nullptr), codec->name);
    }

    bool decodePacket(std::span<const std::byte> accessUnit, const FrameMeta& meta) override
    {
        if (meta.codec != format_ || !validVideoSize(meta.encodedWidth, meta.encodedHeight)
            || accessUnit.empty() || accessUnit.size() > maxDesktopFrameBytes) return false;

        if (format_ != VideoCodec::h264 && !meta.isKeyFrame && meta.frameId && meta_.frameId
            && meta.frameId - meta_.frameId > 1)
            throw KeyFrameRequired("Missing video decoder reference frame");
        const auto start = Clock::now();
        av_packet_unref(packet_.get());
        if (av_new_packet(packet_.get(), static_cast<int>(accessUnit.size())) < 0) return false;
        std::memcpy(packet_->data, accessUnit.data(), accessUnit.size());
        const int submitted = avcodec_send_packet(context_.get(), packet_.get());
        av_packet_unref(packet_.get());

        if (submitted < 0 || avcodec_receive_frame(context_.get(), pending_.get()) < 0) return false;
        if (!matchesDecodedSize(*pending_, context_->codec_id, meta.encodedWidth, meta.encodedHeight)
            || (pending_->flags & AV_FRAME_FLAG_CORRUPT) || pending_->decode_error_flags != 0) {
            av_frame_unref(pending_.get());
            return false;
        }

        if (meta.native444 && pending_->format != AV_PIX_FMT_YUV444P) return false;
        std::swap(latest_, pending_);
        av_frame_unref(pending_.get());
        meta_ = meta;
        decodeTimeUs_ = elapsedUs(start);
        return true;
    }

    DecodedPresentFrame presentLatest(int sourceWidth, int sourceHeight) override
    {
        if (!latest_->buf[0]) return {};
        const auto start = Clock::now();
        // Keep the decoded strides and convert only the visible rectangle.
        const int width = meta_.encodedWidth;
        const int height = meta_.encodedHeight;
        const auto format = static_cast<AVPixelFormat>(latest_->format);
        scaler_.reset(sws_getCachedContext(scaler_.release(), width, height, format,
            width, height, AV_PIX_FMT_BGRA, SWS_POINT, nullptr, nullptr, nullptr));
        const auto* bt709 = sws_getCoefficients(SWS_CS_ITU709);
        if (!scaler_ || sws_setColorspaceDetails(scaler_.get(), bt709, 0, bt709, 1, 0, 1 << 16, 1 << 16) < 0)
            return {};

        auto pixels = pixelBuffer(static_cast<std::size_t>(width) * height);
        std::uint8_t* dst[]{reinterpret_cast<std::uint8_t*>(pixels.get()), nullptr, nullptr, nullptr};
        const int stride[]{width * 4, 0, 0, 0};
        if (sws_scale(scaler_.get(), latest_->data, latest_->linesize, 0, height, dst, stride) != height) return {};
        return {.width = width, .height = height,
            .sourceWidth = sourceWidth > 0 ? sourceWidth : (meta_.sourceWidth > 0 ? meta_.sourceWidth : width),
            .sourceHeight = sourceHeight > 0 ? sourceHeight : (meta_.sourceHeight > 0 ? meta_.sourceHeight : height),
            .decodeTimeUs = decodeTimeUs_ + elapsedUs(start), .pixels = std::move(pixels)};
    }

private:
    std::shared_ptr<std::uint32_t[]> pixelBuffer(std::size_t pixels)
    {
        if (pixels != bufferPixels_) {
            buffers_ = {};
            bufferPixels_ = pixels;
        }
        const auto allocation = pixels + AV_INPUT_BUFFER_PADDING_SIZE / sizeof(std::uint32_t);
        for (auto& buffer : buffers_) {
            if (!buffer) buffer = std::make_shared_for_overwrite<std::uint32_t[]>(allocation);
            if (buffer.use_count() == 1) return buffer;
        }
        // Both pooled buffers can still be held by the presentation thread.
        return std::make_shared_for_overwrite<std::uint32_t[]>(allocation);
    }

    VideoCodec format_;
    Context context_;
    Frame pending_;
    Frame latest_;
    Packet packet_;
    std::unique_ptr<SwsContext, decltype(&sws_freeContext)> scaler_{nullptr, sws_freeContext};
    std::array<std::shared_ptr<std::uint32_t[]>, 2> buffers_;
    std::size_t bufferPixels_ = 0;
    FrameMeta meta_;
    std::uint32_t decodeTimeUs_ = 0;
};
}

std::unique_ptr<VideoDecoderBackend> makeSoftwareDecoder(VideoCodec format)
{
    if (!usesVideoPipeline(format)) return {};
    const auto* codec = decoderFor(format, false);
    return codec ? std::make_unique<FfmpegPixelDecoder>(format, codec) : nullptr;
}

}
