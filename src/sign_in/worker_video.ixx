export module kivovik.worker_video;

import std;
import kivovik.desktop_exchange;
import kivovik.video;

namespace kivovik::sign_in {
using namespace kivovik::host;

export class WorkerVideo {
public:
    explicit WorkerVideo(DesktopExchange& exchange) : exchange(exchange), data(exchange.state()) {}

    Reply process(const Request& request)
    {
        Reply reply{};
        try {
            if (request.operation == Operation::suspend) {
                desktop.suspendCapture();
                desktop.setSettings({});
                capabilities.reset();
                data.presented = false;
                return {.accepted = 1};
            }
            if (!capabilities) {
                std::string diagnostics;
                capabilities = desktop.capabilities(diagnostics, &data.encoders);
            }
            if (request.operation == Operation::capabilities) return offer();
            if (request.operation == Operation::capture || request.operation == Operation::output) return capture(request);
            return {};
        } catch (const std::exception& error) {
            const std::string_view message(error.what());
            std::copy_n(message.data(), std::min(message.size(), reply.error.size() - 1), reply.error.data());
            return reply;
        }
    }

private:
    DesktopExchange& exchange;
    DesktopData& data;
    DesktopVideo desktop;
    std::optional<VideoCapabilities> capabilities;

    Reply offer()
    {
        const auto& caps = *capabilities;
        const auto count = std::min<std::size_t>(caps.resolutions.size(), maxModes);
        std::copy_n(caps.resolutions.begin(), count, data.modes.begin());
        return {.accepted = 1, .payloadSize = std::uint32_t(count), .size = caps.display,
            .hardware = caps.hardwareCodecs, .software = caps.softwareCodecs, .paired = caps.paired444Codecs,
            .dxgi = caps.canUseDxgi, .h264Roi = caps.canUseH264Roi, .hevcRoi = caps.canUseHevcRoi,
            .nativeHevc = caps.nativeHevc444, .virtualDisplay = caps.canUseVirtualDisplay,
            .localCursor = caps.canRenderLocalCursor && data.user};
    }

    Reply capture(const Request& request)
    {
        VideoCaptureRate rate{.outputOnly = request.operation == Operation::output};
        if (!rate.outputOnly) {
            if (request.codec > std::to_underlying(VideoCodec::av1)
                || request.preference > std::to_underlying(EncoderPreference::software)
                || request.captureBackend > std::to_underlying(CaptureBackend::dxgi)
                || request.targetBitrate < minEncoderBitrate || request.targetBitrate > maxVideoBitrate
                || request.captureRate < 1 || request.captureRate > maxDesktopFrameRate
                || request.minQp < 0 || request.minQp > 255) return {};
            VideoSettings settings{.bitrate = request.bitrate, .display = request.display,
                .codec = VideoCodec(request.codec), .preference = EncoderPreference(request.preference),
                .localCursor = data.user && request.localCursor, .frameRate = request.frameRate, .chroma444 = request.chroma != 0,
                .capture = CaptureBackend(request.captureBackend), .roiEnabled = request.roi != 0,
                .nativeHevc444 = request.nativeHevc != 0};
            if (!supportedVideoSettings(*capabilities, settings))
                throw std::runtime_error("当前 Windows 桌面不支持当前画面设置。");
            rate = VideoCaptureRate{.bitrate = request.targetBitrate, .frameRate = request.captureRate,
                .minQp = request.minQp, .pendingMs = request.pendingMs, .budget = request.budget,
                .outputReady = [this] { exchange.signal(Signal::output); }, .retryHardware = request.retryHardware != 0,
                .regionalChroma = request.regional != 0};
            settings.bitrate = rate.bitrate;
            desktop.setSettings(settings);
            if (request.refresh && !desktop.requestIndependentRefresh(request.recovery)) desktop.restartEncoder();
        }
        std::optional<CapturePickup> pickup;
        std::string error;
        const auto frame = desktop.capture(pickup, error, rate);
        Reply reply{.accepted = 1};
        reply.newImage = desktop.capturedNewImage();
        if (pickup) {
            reply.picked = true;
            reply.pickup = *pickup;
        }
        if (auto stats = desktop.pipelineStats()) {
            reply.hasStats = true;
            reply.stats = *stats;
        }
        if (!frame || frame->bytes.empty()) {
            if (!error.empty()) throw std::runtime_error(error);
            return reply;
        }
        const auto slot = data.produced.load();
        if (frame->bytes.size() > maxDesktopFrameBytes || slot - data.consumed.load() >= data.video.size())
            throw std::runtime_error("共享帧超出传输上限。");
        std::ranges::copy(frame->bytes, data.video[slot % data.video.size()].begin());
        reply.payloadSize = std::uint32_t(frame->bytes.size());
        reply.slot = slot;
        reply.size = {frame->width, frame->height};
        reply.hardware = frame->encoder == VideoEncoder::hardware;
        reply.nativeHevc = frame->nativeHevc444;
        reply.codec = std::to_underlying(frame->codec);
        reply.keyFrame = frame->keyFrame;
        reply.streamStart = frame->streamStart;
        reply.chroma = frame->chroma444;
        reply.localCursor = frame->localCursor;
        reply.encodeTimeUs = frame->encodeTimeUs;
        reply.frameRate = frame->frameRate;
        reply.source = {frame->sourceWidth, frame->sourceHeight};
        reply.lowestTier = frame->drsAtLowestTier;
        reply.usedMainReference = frame->usedMainReference;
        reply.ltrRecovery = frame->ltrRecovery;
        reply.hasBudget = frame->appliedBudget.has_value();
        reply.markedLtrSlot = frame->markedLtrSlot;
        reply.ltrToken = frame->ltrToken;
        reply.budget = frame->appliedBudget.value_or(congestion::RateDecision{});
        if (frame->pipelineTiming) {
            reply.hasTiming = true;
            reply.timing = *frame->pipelineTiming;
        }
        data.produced = slot + 1;
        return reply;
    }
};
}
