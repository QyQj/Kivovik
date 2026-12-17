module kivovik.video;

import :encoder_backend;
import std;

namespace kivovik {
namespace {
class SoftwareProvider final : public EncoderProvider {
public:
    std::string_view name() const noexcept override { return "Software"; }
    std::uint32_t vendorId() const noexcept override { return 0; }
    bool isHardware() const noexcept override { return false; }
    bool supports(VideoCodec codec) const noexcept override { return usesVideoPipeline(codec); }
    std::unique_ptr<VideoEncoderBackend> create(const EncoderConfig& config) override
    {
        switch (config.codec) {
        case VideoCodec::h264: return makeLibx264Encoder(config);
        case VideoCodec::hevc:
        case VideoCodec::av1: return makeSoftwareFfmpegEncoder(config);
        default: return {};
        }
    }
};
}

std::unique_ptr<EncoderProvider> makeSoftwareProvider()
{
    return std::make_unique<SoftwareProvider>();
}
}
