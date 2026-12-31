export module kivovik.worker_video;

import std;
import kivovik.desktop_exchange;
import kivovik.video;

namespace kivovik::sign_in {
using namespace kivovik::host;

export class WorkerVideo {
public:
    explicit WorkerVideo(DesktopExchange& exchange, CaptureBackend backend = CaptureBackend::dxgi,
                         std::function<bool()> authorizeDxgi = {})
        : exchange(exchange), data(exchange.state()), backend(backend), authorizeDxgi(std::move(authorizeDxgi)) {}

    ~WorkerVideo()
    {
        if (selected != ScreenId{}) selectDesktopMonitor(0);
    }

    bool pipelined() const { return desktop.pipelineStats().has_value(); }
    void discardCapture() { desktop.suspendCapture(); }

    Reply process(const Request& request)
    {
        Reply reply{};
        try {
            if (request.operation == Operation::suspend || request.operation == Operation::pause) {
                desktop.suspendCapture();
                desktop.setSettings({});
                if (request.operation == Operation::suspend) {
                    capabilities.reset();
                    data.presented = false;
                }
                return {.accepted = 1};
            }
            if (request.operation == Operation::selectScreen) {
                ScreenId screen{};
                std::memcpy(&screen, data.modes.data(), sizeof(screen));
                if (screen != ScreenId{} && (!data.user || (!screen.physical() && screen.slot() < 0))) return {};
                if (screen == ScreenId{} && selected == screen) return {.accepted = 1};
                desktop.suspendCapture();
                // The SYSTEM input worker and the tray drag target both need this even when the other captures.
                display::selectScreen(screen);
                selected = screen;
                return {.accepted = 1};
            }
            const bool user = data.user.load();
            if (!capabilities) {
                capabilities = desktop.capabilities(diagnostics, &data.encoders, backend);
            } else if (user != userModes) {
                // The same DXGI worker can survive unlock. Keep its codec probe.
                desktop.refreshDisplayModes(*capabilities);
            }
            userModes = user;
            if (request.operation == Operation::capabilities) return offer();
            if (request.operation == Operation::screens) {
                const auto& screens = capabilities->screens;
                if (screens.size() > maxPhysicalScreens) return {};
                if (!screens.empty()) std::memcpy(data.modes.data(), screens.data(), screens.size() * sizeof(ScreenInfo));
                return {.accepted = 1, .payloadSize = std::uint32_t(screens.size())};
            }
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
    CaptureBackend backend;
    std::function<bool()> authorizeDxgi;
    DesktopVideo desktop;
    ScreenId selected;
    std::optional<VideoCapabilities> capabilities;
    bool userModes{};
    std::string diagnostics;

    Reply offer()
    {
        data.supportsScreens = true;
        const auto& caps = *capabilities;
        const auto count = std::min<std::size_t>(caps.resolutions.size(), maxModes);
        std::copy_n(caps.resolutions.begin(), count, data.modes.begin());
        Reply reply{.accepted = 1, .payloadSize = std::uint32_t(count), .size = caps.display,
            .hardware = caps.hardwareCodecs, .software = caps.softwareCodecs, .paired = caps.paired444Codecs,
            .dxgi = caps.canUseDxgi, .wgc = caps.canUseWgc,
            .h264Roi = caps.canUseH264Roi, .hevcRoi = caps.canUseHevcRoi,
            .native444Codecs = caps.native444Codecs, .virtualDisplay = caps.canUseVirtualDisplay,
            .localCursor = caps.canRenderLocalCursor && data.user, .canSelectEncodeSkipping = caps.canSelectEncodeSkipping};
        std::copy_n(diagnostics.data(), std::min(diagnostics.size(), reply.error.size() - 1), reply.error.data());
        return reply;
    }

    Reply capture(const Request& request)
    {
        VideoCaptureRate rate{.outputOnly = request.operation == Operation::output};
        if (!rate.outputOnly) {
            if (request.codec > std::to_underlying(VideoCodec::av1)
                || request.preference > std::to_underlying(EncoderPreference::software)
                || request.preserveEncodeFrames > 1
                || request.captureBackend > std::to_underlying(CaptureBackend::dxgi)
                || request.targetBitrate < minEncoderBitrate || request.targetBitrate > maxVideoBitrate
                || request.captureRate < 1 || request.captureRate > maxDesktopFrameRate
                || request.minQp < 0 || request.minQp > 255) return {};
            VideoSettings settings{.bitrate = request.bitrate, .display = request.display,
                .codec = VideoCodec(request.codec), .preference = EncoderPreference(request.preference),
                .localCursor = data.user && request.localCursor, .frameRate = request.frameRate, .chroma444 = request.chroma != 0,
                .capture = CaptureBackend(request.captureBackend), .roiEnabled = request.roi != 0,
                .native444 = request.native444 != 0, .allowEncodeSkipping = !request.preserveEncodeFrames};
            if (!supportedVideoSettings(*capabilities, settings))
                throw std::runtime_error("当前 Windows 桌面不支持当前画面设置。");
            rate = VideoCaptureRate{.bitrate = request.targetBitrate, .frameRate = request.captureRate,
                .minQp = request.minQp, .pendingMs = request.pendingMs, .budget = request.budget,
                .outputReady = [this] { exchange.signal(Signal::output); }, .retryHardware = request.retryHardware != 0,
                .regionalChroma = request.regional != 0};
            if (authorizeDxgi && backend == CaptureBackend::dxgi) {
                rate.authorizeDxgi = authorizeDxgi;
                rate.observeDxgi = [this](DxgiObservation sample) {
                    if (!data.dxgi.push(sample)) ++data.skippedDxgi;
                };
            }
            settings.screen = selected;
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
        reply.native444Codecs = frame->native444 ? codecBit(frame->codec) : 0;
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
        reply.writePipelineTiming(*frame);
        data.produced = slot + 1;
        return reply;
    }
};
}
