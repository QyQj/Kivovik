module kivovik.video;

import std;

namespace kivovik {
namespace {
class SoftwareFfmpegEncoder final : public VideoEncoderBackend {
public:
    explicit SoftwareFfmpegEncoder(const EncoderConfig& config)
        : encoder_(config.width, config.height, {.bitrate = config.bitrateBps, .codec = config.codec,
              .preference = EncoderPreference::software, .frameRate = config.frameRate}),
          bitrate_(config.bitrateBps) {}

    EncoderBackendCaps caps() const noexcept override { return {.inputMemory = EncoderInputMemory::CpuNv12}; }

    std::optional<EncodeFrameResult> encode(const EncodeFrameInput& input, const EncodeFrameParams& params,
        std::span<std::byte> output) override
    {
        const bool refresh = params.refMode == ReferenceMode::ForceKeyFrame || params.refMode == ReferenceMode::RecoverFromLtr;
        const auto frame = encoder_.encodeNv12(input.cpuNv12, refresh);
        if (!frame) return EncodeFrameResult{.needsInput = true};
        const auto bytes = frame->bytesWithoutFiller();
        if (bytes.empty() || bytes.size() > output.size()) return {};
        std::memcpy(output.data(), bytes.data(), bytes.size());
        return EncodeFrameResult{.payloadBytes = bytes.size(), .isKeyFrame = frame->keyFrame,
            .encodeTimeUs = frame->encodeTimeUs, .appliedBitrateBps = bitrate_};
    }

private:
    SoftwareVideoEncoder encoder_;
    unsigned bitrate_;
};
}

std::unique_ptr<VideoEncoderBackend> makeSoftwareFfmpegEncoder(const EncoderConfig& config)
{
    if ((config.codec != VideoCodec::hevc && config.codec != VideoCodec::av1)
        || !validVideoSize(config.width, config.height) || config.frameRate < minDesktopFrameRate
        || config.frameRate > maxDesktopFrameRate || config.bitrateBps < minEncoderBitrate
        || config.bitrateBps > maxVideoBitrate) return {};
    return std::make_unique<SoftwareFfmpegEncoder>(config);
}
}
