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

    std::optional<EncodedVideoFrame> capture(VideoSettings requested, VideoCaptureRate rate)
    {
        // The session may request default settings after rejecting the first frame.
        // Keep the actual adapter failure until the operator starts a new run.
        if (!failure.empty()) throw std::runtime_error(failure);
        try {
            return encode(requested, std::move(rate));
        } catch (const std::exception& error) {
            failure = encoder + " " + error.what();
            throw std::runtime_error(failure);
        }
    }

private:
    std::optional<EncodedVideoFrame> encode(VideoSettings requested, VideoCaptureRate rate)
    {
        if (requested.display != settings.display || requested.codec != settings.codec || requested.chroma444 != settings.chroma444
            || requested.frameRate != settings.frameRate || requested.preference != EncoderPreference::hardware)
            throw std::runtime_error("协商结果与发送端配置不符，请检查两端分辨率、编码格式、帧率和色度支持");
        if (rate.outputOnly && !pipeline) return {};
        if (!rate.outputOnly && pipeline && rate.regionalChroma != regional) pipeline.reset();
        if (!rate.outputOnly) targetBps = fixedBitrate ? settings.bitrate : requested.bitrate;
        const bool starting = !pipeline;
        if (starting) {
            refreshPending = false;
            regional = rate.regionalChroma;
            CapturePipelineOptions config{
                .encoder = {.frameRate = settings.frameRate, .bitrateBps = targetBps,
                    .codec = settings.codec, .preference = EncoderPreference::hardware,
                    .pairedChroma = settings.chroma444, .regionalChroma = regional},
                .offscreenAdapterLuid = luid, .externallyScheduled = true, .refinement = RefinementMode::automatic,
                .outputReady = std::move(rate.outputReady)};
            if (gpuInput) config.drawOffscreen = gpuPattern(settings.frameRate);
            pipeline.emplace(std::move(config));
        }
        const auto size = settings.display;
        auto output = pipeline->waitFrame(0ms);
        if (!rate.outputOnly) {
            const auto index = sequence++;
            const bool idle = !starting && index % (12 * settings.frameRate) > 10 * settings.frameRate;
            // A hard recovery stays pending in the session until the IDR is sent.
            // Request it once and reuse the retained picture during the still interval.
            if (rate.recovery && !starting && !refreshPending && !(output && output->result.isKeyFrame)) {
                pipeline->requestRecovery({});
                refreshPending = true;
            }
            if (!idle) {
                if (gpuInput) pipeline->submitGpuFrame(size, index);
                else pipeline->submitBgra(size, pattern(size, settings.frameRate, index));
            }
            // During the final two seconds only a fresh budget is submitted.
            // The real scheduler owns delayed color and finite still passes.
            rate.bitrate = targetBps;
            pipeline->requestFrame(rate);
            if (starting && !output) {
                output = pipeline->waitFrame(4s);
                if (!output) throw std::runtime_error("硬件编码器启动超时，4 秒内没有首帧");
            }
        }
        if (!output) return {};
        if (output->result.isKeyFrame) refreshPending = false;
        if (!output->result.isHardware)
            throw std::runtime_error("编码回退到了软件，所选显卡的硬件编码测试失败");
        const auto bytes = output->payload();
        EncodedVideoFrame frame{size.width, size.height, {bytes.begin(), bytes.end()},
            output->result.isKeyFrame, VideoEncoder::hardware, output->streamStart, settings.codec};
        frame.frameRate = settings.frameRate;
        frame.encodeTimeUs = output->result.encodeTimeUs;
        frame.pipelineTiming = output->timing;
        frame.appliedBudget = output->appliedBudget;
        frame.usedMainReference = output->result.usedMainReference;
        frame.pipelineTiming->labFixedBitrate = fixedBitrate;
        frame.pipelineTiming->labGpuPattern = gpuInput;
        frame.pipelineTiming->labTargetBps = !fixedBitrate && output->appliedBudget
            ? static_cast<unsigned>(output->appliedBudget->encoderBps) : targetBps;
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
    bool regional = false;
    bool refreshPending = false;
    unsigned targetBps = 0;
    std::uint64_t sequence = 0;
    std::optional<CapturePipeline> pipeline;
};
}
