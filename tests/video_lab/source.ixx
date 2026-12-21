export module video_lab.source;
import video_lab.pattern;
import video_lab.options;
import kivovik.video;
import std;

namespace lab {
using namespace kivovik;
using namespace std::chrono_literals;

export class Source {
public:
    explicit Source(const Options& options)
        : settings(options.video), fixedBitrate(options.fixedBitrate), gpuInput(options.gpuInput),
          luid(options.adapters[options.encoder].luid),
          encoder(std::format("#{} {} (LUID {})", options.encoder, options.adapters[options.encoder].vendor, luid)) {}

    VideoCapabilities capabilities() const
    {
        const auto bit = codecBit(settings.codec);
        return {.display = settings.display, .hardwareCodecs = bit, .softwareCodecs = 0,
                .canRenderLocalCursor = false, .paired444Codecs = settings.chroma444 ? bit : 0u};
    }

    std::optional<EncodedVideoFrame> capture(VideoSettings requested, bool forceKeyFrame)
    {
        // The session may request default settings after rejecting the first frame.
        // Keep the actual adapter failure until the operator starts a new run.
        if (!failure.empty()) throw std::runtime_error(failure);
        try {
            return encode(requested, forceKeyFrame);
        } catch (const std::exception& error) {
            failure = encoder + " " + error.what();
            throw std::runtime_error(failure);
        }
    }

private:
    std::optional<EncodedVideoFrame> encode(VideoSettings requested, bool forceKeyFrame)
    {
        if (requested.display != settings.display || requested.codec != settings.codec || requested.chroma444 != settings.chroma444
            || requested.frameRate != settings.frameRate || requested.preference != EncoderPreference::hardware)
            throw std::runtime_error("协商结果与发送端配置不符，请检查两端分辨率、编码格式、帧率和色度支持");
        const auto targetBps = fixedBitrate ? settings.bitrate : requested.bitrate;
        if (!pipeline) {
            CapturePipelineOptions config{
                .encoder = {.frameRate = settings.frameRate, .bitrateBps = targetBps,
                    .codec = settings.codec, .preference = EncoderPreference::hardware,
                    .pairedChroma = settings.chroma444},
                .offscreenAdapterLuid = luid};
            if (gpuInput) config.drawOffscreen = gpuPattern(settings.frameRate);
            pipeline.emplace(std::move(config));
        }
        const auto size = settings.display;
        const auto index = sequence++;
        if (!forceKeyFrame && index % (12 * settings.frameRate) > 10 * settings.frameRate)
            return {};
        pipeline->setEncoderRate(targetBps, 0);
        if (forceKeyFrame && index) pipeline->requestReference(ReferenceMode::ForceKeyFrame, 0);
        if (gpuInput) pipeline->submitGpuFrame(size, index);
        else pipeline->submitBgra(size, pattern(size, settings.frameRate, index));
        auto output = pipeline->waitFrame(index == 0 ? 4s : 1s);
        if (!output) throw std::runtime_error(index == 0
            ? "硬件编码器启动超时，4 秒内没有首帧" : "硬件编码器 1 秒内没有输出画面");
        if (!output->result.isHardware)
            throw std::runtime_error("编码回退到了软件，所选显卡的硬件编码测试失败");
        const auto bytes = output->payload();
        EncodedVideoFrame frame{size.width, size.height, {bytes.begin(), bytes.end()},
            output->result.isKeyFrame, VideoEncoder::hardware, output->streamStart, settings.codec};
        frame.frameRate = settings.frameRate;
        frame.encodeTimeUs = output->result.encodeTimeUs;
        frame.pipelineTiming = output->timing;
        frame.pipelineTiming->labFixedBitrate = fixedBitrate;
        frame.pipelineTiming->labGpuPattern = gpuInput;
        frame.pipelineTiming->labTargetBps = targetBps;
        frame.pipelineTiming->labAppliedBps = output->result.appliedBitrateBps;
        frame.chroma444 = settings.chroma444;
        frame.sourceWidth = size.width;
        frame.sourceHeight = size.height;
        return frame;
    }

    VideoSettings settings;
    bool fixedBitrate;
    bool gpuInput;
    std::uint64_t luid;
    std::string encoder;
    std::string failure;
    std::uint64_t sequence = 0;
    std::optional<CapturePipeline> pipeline;
};
}
