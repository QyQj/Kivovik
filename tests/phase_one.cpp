#include <QCoreApplication>
#include <QNetworkDatagram>
#include <QUdpSocket>
#include <QDir>
#include <QStandardPaths>
#include <QNetworkProxy>
#include <QSettings>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <windows.h>
#include <timeapi.h>

import std;
import kivovik.session;
import kivovik.desktop_exchange;
import kivovik.congestion;
import kivovik.transport;
import kivovik.stream_transport;
import kivovik.tests;

using namespace kivovik;
using namespace std::chrono_literals;
using namespace kivovik::tests;

extern "C" void checkChromaGpu(kivovik::VideoCodec codec);
extern "C" void checkNv12ChromaGpu();
extern "C" void checkDiscoveryRecords() noexcept(false);
extern "C" void checkDisplayTopology();
extern "C" void checkAmfRoi();
extern "C" void checkHevcRoi();
extern "C" void checkDesktopChangesGpu();
extern "C" void checkV2GpuPreprocess();
extern "C++" void checkRegionQuality();
extern "C++" void checkRegionalRectangles();
extern "C" void checkV2GsoTransport();

namespace {
void checkAckedTrafficRemainsSaturated()
{
    using namespace kivovik::stream;
    const std::array<std::byte, 32> secret{std::byte{1}};
    const UdpTransportConfig config{"127.0.0.1", deriveSessionKeys(secret)};
    QUdpSocket relay;
    relay.setProxy(QNetworkProxy::NoProxy);
    const QHostAddress loopback = QHostAddress::LocalHost;
    require(relay.bind(loopback, 0), "Bind feedback test relay on loopback");
    std::atomic<std::uint32_t> acknowledgedFrame{};
    UdpGsoSender sender(config, {config.localAddress, relay.localPort()},
        {.feedback = [&](SenderFeedback feedback) { acknowledgedFrame = feedback.wire.lastCompletedFrame; }});
    UdpReceiver receiver(config);
    require(receiver.start({config.localAddress, relay.localPort()}), "Start feedback test receiver on loopback");
    sender.setPacingRate(100'000'000);

    const auto pump = [&] {
        if (!relay.hasPendingDatagrams()) relay.waitForReadyRead(1);
        while (relay.hasPendingDatagrams()) {
            const auto packet = relay.receiveDatagram();
            const auto port = packet.senderPort() == sender.localPort() ? receiver.localPort() : sender.localPort();
            require(relay.writeDatagram(packet.data(), loopback, port) == packet.data().size(), "Relay a loopback packet");
        }
        while (receiver.takeFrame()) {}
    };
    const auto setupDeadline = std::chrono::steady_clock::now() + 2s;
    while (!(sender.videoReady() && receiver.videoReady()) && std::chrono::steady_clock::now() < setupDeadline)
        pump();
    require(sender.videoReady() && receiver.videoReady(), "Establish the loopback media path");

    constexpr double currentBps = 1'000'000;
    require(sender.enqueue({1, {640, 360, 640, 360, 60, idrCodecFlag}, std::vector<std::byte>(30'000)}),
        "Queue a complete IDR for the delivery window");
    // Leave the datagrams in the relay socket until the sender drains its queue.
    const auto sendDeadline = std::chrono::steady_clock::now() + 1s;
    auto unacked = sender.traffic(currentBps);
    while ((unacked.pending != 0us || unacked.sentBps < 0.65 * currentBps)
        && std::chrono::steady_clock::now() < sendDeadline) {
        std::this_thread::sleep_for(1ms);
        unacked = sender.traffic(currentBps);
    }
    require(unacked.pending == 0us && unacked.sentBps >= 0.65 * currentBps && !unacked.appLimited && unacked.awaitingAck,
        "Recently sent unacknowledged packets keep the drained sender active");

    const auto ackDeadline = std::chrono::steady_clock::now() + 150ms;
    while (acknowledgedFrame != 1 && std::chrono::steady_clock::now() < ackDeadline) pump();
    const auto acked = sender.traffic(currentBps);
    require(acknowledgedFrame == 1 && acked.pending == 0us && acked.sentBps >= 0.65 * currentBps
        && !acked.appLimited && !acked.awaitingAck, "A drained sender with recent traffic stays saturated after ACK");

    const auto at61 = sender.traffic(acked.sentBps / 0.61);
    const auto at59 = sender.traffic(acked.sentBps / 0.59);
    require(!at61.appLimited && at59.appLimited && !at61.awaitingAck && !at59.awaitingAck,
        "A drained send window at 61 percent qualifies for a probe while 59 percent stays application limited");

    const auto videoStart = std::chrono::steady_clock::now();
    constexpr auto framePeriod = 33'333us;
    for (std::uint32_t frame = 2; frame <= 9; ++frame) {
        const auto scheduledAt = videoStart + (frame - 2) * framePeriod;
        while (std::chrono::steady_clock::now() < scheduledAt) pump();
        require(sender.enqueue({frame, {640, 360, 640, 360, 30, idrCodecFlag}, std::vector<std::byte>(3'400)}),
            "Queue a small 30 FPS frame on the loopback path");
    }
    const auto frameAckDeadline = std::chrono::steady_clock::now() + 60ms;
    while (acknowledgedFrame != 9 && std::chrono::steady_clock::now() < frameAckDeadline) pump();
    constexpr double recoveryBps = 805'000;
    const auto frameAcked = sender.traffic(recoveryBps);
    require(acknowledgedFrame == 9 && frameAcked.pending == 0us && frameAcked.sentBps >= 0.65 * recoveryBps
        && !frameAcked.awaitingAck && !frameAcked.appLimited, "30 FPS sender stays saturated between acknowledged frames");

    using namespace kivovik::congestion;
    EjyCc cc({.userCapBps = 1'150'000, .targetFps = 30});
    cc.onFeedback(0us, {.rtt = 35ms, .receivedPackets = 36, .lostPackets = 4, .maxLossRun = 4}, unacked);
    require(cc.decision().currentBps == recoveryBps, "Create the 0.805 Mbps recovery rate");
    for (auto now = 200ms; now <= 375ms; now += 25ms) {
        cc.tick(now, frameAcked);
        require(cc.decision().signal == CongestionSignal::None, "The frame ACK prevents spurious feedback timeouts");
    }
    require(cc.decision().state == State::Probe, "Repeated frame ACKs preserve Cruise saturation through the next probe");
    const auto probeBps = cc.decision().pacingBps;
    for (auto now = 400ms; now <= 675ms; now += 25ms) {
        const auto bytes = static_cast<std::uint64_t>(probeBps / 320);
        cc.onFeedback(now, {.rtt = 35ms, .delivery = {bytes, 25ms, 25ms}, .receivedPackets = 3}, frameAcked);
    }
    require(cc.decision().state == State::Cruise && cc.decision().currentBps == probeBps,
        "The in-flight queue emptying at each frame ACK does not interrupt the probe");
    std::cout << "v2 UDP delivery: 30 FPS, " << frameAcked.sentBps
              << " bps in the send window, fully acknowledged, probe climbed to " << probeBps << " bps.\n";
}

void checkDecoderResetDuringLtr()
{
    Session controller(L"idr-controller"), host(L"idr-host", {}, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Start the recovery host on loopback");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    const auto settings = host.status().videoSettings;
    constexpr int width = 640, height = 360;
    SoftwareVideoEncoder encoder(width, height, {.bitrate = 3'000'000});
    std::vector<std::uint32_t> image(width * height, 0xff345678u);
    auto idr = encoder.encode(image);
    require(idr && idr->keyFrame, "Encode the initial IDR");
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open the recovery UDP path");
    host.sendDesktopFrame(*idr);
    std::optional<EncodedVideoFrame> received;
    const auto take = [&] { received = controller.takeDesktopFrame(); return received.has_value(); };
    waitFor(controller, host, take, "Receive the first IDR");
    require(received->keyFrame, "Establish the decoder before reset");

    image.front() = 0xffe00000u;
    auto inFlight = encoder.encode(image);
    require(inFlight && !inFlight->keyFrame, "Encode an in-flight non-IDR access unit");
    inFlight->ltrRecovery = true;
    inFlight->encoder = VideoEncoder::hardware;
    require(controller.invalidateVideoDecoder() && !controller.invalidateVideoDecoder(),
        "Repeated display invalidation shares one pending decoder refresh");
    const auto hardRequest = [&] {
        const auto rate = host.prepareCaptureRate(settings);
        return rate.recovery && rate.recovery->requiresIdr();
    };
    waitFor(controller, host, hardRequest, "Receive LOSS_RECOVER with no previous decoder picture");
    for (int i = 0; i < 2; ++i) {
        auto rejected = *inFlight;
        rejected.ltrRecovery = false;
        host.sendDesktopFrame(rejected);
    }
    host.sendDesktopFrame(*inFlight);
    require(hardRequest(), "The host must retain the hard IDR request after sending in-flight LTR");
    const auto observeUntil = std::chrono::steady_clock::now() + 160ms;
    waitFor(controller, host, [&] {
        require(!controller.takeDesktopFrame(), "The receiver must keep waiting after a complete LTR");
        return std::chrono::steady_clock::now() >= observeUntil;
    }, "Keep polling through a hard recovery retry");

    SoftwareVideoEncoder replacement(width, height, {.bitrate = 3'000'000});
    idr = replacement.encode(image);
    require(idr && idr->keyFrame, "Encode a new IDR for the reset decoder");
    host.sendDesktopFrame(*idr);
    require(!host.prepareCaptureRate(settings).recovery, "The enqueued IDR satisfies the hard request");
    waitFor(controller, host, take, "Deliver a true IDR after discarding the in-flight LTR");
    VideoDecoder decoder;
    require(received->timing.number == 5 && received->keyFrame && received->bytes == idr->bytes
        && decoder.decode(*received).has_value(),
        "The controller resumes decoding on the new IDR");
    const std::array cases{
        std::tuple{17, 0, 17, false},
        std::tuple{0, 0, 150, false},
        std::tuple{780, 0, 284, true},
        std::tuple{120, 0, 284, false},
        std::tuple{662, 8, 618, true},
        std::tuple{662, 40, 618, false},
    };
    for (const auto& [sourceGap, queueWait, sendInterval, expectSourceWait] : cases) {
        auto following = replacement.encode(image);
        require(following && !following->keyFrame, "Encode a prediction after hard recovery");
        std::this_thread::sleep_for(std::chrono::milliseconds(sendInterval));
        EncodedVideoFrame workerFrame;
        workerFrame.pipelineTiming.emplace();
        if (sourceGap) workerFrame.timing.host.emplace().sourceGapMs = sourceGap;
        host::Reply reply{};
        reply.writePipelineTiming(workerFrame);
        reply.readPipelineTiming(*following);
        require(!reply.picked && following->pipelineTiming && following->timing.host
                && following->timing.host->sourceGapMs == sourceGap, "Preserve the pipeline source interval across desktop IPC");
        following->timing.host->sendQueueWaitMs = queueWait;
        host.sendDesktopFrame(*following);
        waitFor(controller, host, take, "Deliver a prediction with source timing after hard recovery");
        require(received->timing.host.has_value(), "Receive host frame timing");
        const auto& timing = *received->timing.host;
        const PresentationTiming presentation{.frame = received->timing, .outputGapMs = received->timing.arrivalGapMs};
        const bool cadence = sourceGap > 0 && sourceGap < 90;
        if (cadence) {
            require(timing.sourceGapMs == sourceGap && presentation.confirmedSourceGapMs() == 0,
                "Preserve short source intervals without reporting a source stall");
        } else if (expectSourceWait) {
            require(std::abs(timing.sendGapMs - sendInterval) <= 20 && timing.sourceGapMs == timing.sendGapMs
                && presentation.confirmedSourceGapMs() == timing.sendGapMs && presentation.gapEvent() == "source_wait"
                && presentation.longestStage() == "source_update_gap",
                queueWait ? "Preserve source wait across a short send queue wait"
                          : "Clamp a source wait following an ROI refinement frame");
        } else {
            require(timing.sourceGapMs == 0 && presentation.confirmedSourceGapMs() == 0
                && presentation.gapEvent() == "stall", "Preserve a gap with substantial delay outside source waiting");
        }
        require(decoder.decode(*received).has_value(), "The recovered decoder continues presenting predictions");
        std::cout << "v2 source wait: sourceGap=" << sourceGap << " ms, sendQueueWait=" << queueWait
            << " ms, wireGap=" << timing.sourceGapMs << " ms, event=" << (cadence ? "normal" : presentation.gapEvent()) << '\n';
    }
    controller.setVideoPaused(true);
    waitFor(controller, host, [&] { return !host.needsDesktopFrame(); }, "Stop capture on minimize");
    controller.setVideoPaused(false);
    waitFor(controller, host, [&] { return host.needsDesktopFrame() && hardRequest(); },
        "Restoring a presentation requires an independent image");
    // An LTR in flight may refer to pictures dropped while the view was paused.
    host.sendDesktopFrame(*inFlight);
    require(hardRequest(), "A pre-pause LTR cannot satisfy the resume request");
    const auto resumedUntil = std::chrono::steady_clock::now() + 100ms;
    waitFor(controller, host, [&] {
        require(!controller.takeDesktopFrame(), "Do not return an in-flight LTR after restoring the window");
        return std::chrono::steady_clock::now() >= resumedUntil;
    }, "Wait for the in-flight LTR after resume");
    host.sendDesktopFrame(*idr);
    waitFor(controller, host, take, "Deliver the independent picture after restore");
    require(received->keyFrame && received->bytes == idr->bytes && decoder.decode(*received) && !hardRequest(),
        "Resume presentation only on a decodable IDR");
    std::cout << "v2 decoder reset: hard request survives in-flight LTR and true IDR resumes video.\n";
}

void checkLtrDistanceLimit(int distance)
{
    const auto suffix = std::to_wstring(distance);
    Session controller(L"ltr-controller-" + suffix), host(L"ltr-host-" + suffix, {}, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Start the LTR range test host");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    const auto settings = host.status().videoSettings;
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open the LTR range test UDP path");

    EncodedVideoFrame idr{640, 360, {std::byte{1}}, true, VideoEncoder::hardware};
    idr.markedLtrSlot = 0;
    idr.ltrToken = 1;
    host.sendDesktopFrame(idr);
    waitFor(controller, host, [&] { return controller.takeDesktopFrame().has_value(); }, "Deliver the marked reference");

    const EncodedVideoFrame large{640, 360, std::vector<std::byte>(60'000, std::byte{1}), false, VideoEncoder::hardware};
    const EncodedVideoFrame small{640, 360, {std::byte{1}}, false, VideoEncoder::hardware};
    host.sendDesktopFrame(large);
    std::this_thread::sleep_for(5ms);
    host.sendDesktopFrame(small);
    host.sendDesktopFrame(small);
    require(!host.needsDesktopFrame(), "Fill both queue slots behind the paced access unit");
    for (int i = 0; i < distance - 2; ++i) host.sendDesktopFrame(small);

    std::uint32_t completed = 1;
    waitFor(controller, host, [&] {
        while (auto frame = controller.takeDesktopFrame()) completed = static_cast<std::uint32_t>(frame->timing.number);
        return completed >= 4;
    }, "Drain the three queued access units");
    require(completed == 4, "No rejected access unit reached the receiver");
    host.sendDesktopFrame(small);
    std::optional<VideoRecovery> recovery;
    waitFor(controller, host, [&] {
        recovery = host.prepareCaptureRate(settings).recovery;
        return recovery.has_value();
    }, "Signal soft recovery after a wire frame ID gap");
    require(distance <= maxH264LtrRecoveryDistance ? recovery->confirmedLtr[0] == 1 && recovery->ltrDistance == distance
                                                  : recovery->requiresIdr(), "Select LTR at distance 8 and ForceKeyFrame at distance 9");
    std::cout << "v2 session recovery distance " << distance << ": " << (recovery->requiresIdr() ? "ForceKeyFrame" : "LTR")
        << " after queue rejections.\n";
}

void checkDrsFrameHeader()
{
    Session controller(L"drs-controller"), host(L"drs-host", {}, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Start a DRS test host on loopback");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open the DRS UDP connection");
    constexpr DisplayResolution source{1280, 720}, encoded{640, 360};
    SoftwareVideoEncoder encoder(encoded.width, encoded.height, {.bitrate = 3'000'000});
    auto frame = encoder.encode(std::vector<std::uint32_t>(encoded.width * encoded.height, 0xff556677));
    require(frame && frame->keyFrame, "Produce an IDR for the DRS wire round-trip");
    frame->sourceWidth = source.width;
    frame->sourceHeight = source.height;
    frame->drsAtLowestTier = true;
    host.sendDesktopFrame(*frame);
    std::optional<EncodedVideoFrame> received;
    waitFor(controller, host, [&] { received = controller.takeDesktopFrame(); return received.has_value(); },
        "Receive the scaled H.264 IDR from the UDP session");
    require(received->sourceWidth == source.width && received->sourceHeight == source.height
        && received->width == encoded.width && received->height == encoded.height && received->bytes == frame->bytes,
        "FrameHeader preserves different native and encoded dimensions on loopback");
    VideoDecoder decoder;
    const auto image = decoder.decode(*received);
    require(image && image->pixels && image->sourceWidth == source.width && image->sourceHeight == source.height
        && image->width == encoded.width && image->height == encoded.height,
        "Software decode preserves native dimensions and presents at encoded dimensions");
    frame->sourceWidth = encoded.width - 2;
    host.sendDesktopFrame(*frame);
    waitFor(controller, host, [&] {
        require(!controller.takeDesktopFrame(), "Reject an encoded width greater than the source width");
        return controller.status().state == SessionState::idle;
    }, "Reject invalid source dimensions at the video session boundary");
    std::cout << "v2 DRS session: 1280x720 source / 640x360 encoded round-trip, software decode and invalid-size rejection passed.\n";
}
}

int main(int argc, char** argv)
{
    if (argc >= 2 && std::string_view(argv[1]) == "--probe-video-hardware") {
        const std::string_view stage = argc == 3 ? argv[2] : "wgc";
        const auto stall = qgetenv("KIVOVIK_TEST_STALLED_HARDWARE");
        if (stall == "1" || (stall == "av1" && stage == "av1")) std::this_thread::sleep_for(15s);
        if (stall == "av1") {
            // Simulate a pending first image, two valid encoders and a hung optional backend.
            if (stage == "wgc" || stage == "dxgi") return 0x100 | 2 | 4 | 32;
            return 0x100 | int(stage == "h264" || stage == "hevc");
        }
        if (stall == "wgc" || stall == "dxgi") {
            if (stage == "wgc" || stage == "dxgi")
                return stage == stall.constData() ? int(0x80070005u) : 0x100 | 2 | 4 | 32;
            return 0x100 | int(stage == "h264" || stage == "hevc" || stage == "roi" || stage == "hevc-roi");
        }
        return DesktopVideo::probeHardware(stage);
    }
    if (argc == 2 && std::string_view(argv[1]) == "--audio-loopback") {
        try {
            checkLocalAudio();
            checkAudioLoopback();
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--v2-hw-codecs") {
        qputenv("QT_FORCE_STDERR_LOGGING", "1");
        try {
            checkV2HwCodecs();
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    if (argc == 2 && std::string_view(argv[1]) == "--v2-gpu-preprocess") {
        try {
            checkRegionQuality();
            checkRegionalRectangles();
            checkV2GpuPreprocess();
            checkV2CapturePipeline();
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
    const QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const QTemporaryDir settings(QDir::current().filePath("kivovik-test-XXXXXX"));
    if (!settings.isValid()) return 1;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings.path());
    QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::HttpProxy, "127.0.0.1", 1));
    try {
        const SessionRuntime runtime;
        require(QString::fromStdWString(streamLogDirectory()) == QCoreApplication::applicationDirPath() + "/logs",
                "Open diagnostics in the executable's logs directory");
        if (argc == 2 && app.arguments().contains("--audio-session")) {
            checkAudioSessions();
            checkAudioLoopback(true);
            return 0;
        }
        if (app.arguments().contains("--startup-desktop") && !app.arguments().contains("--stall-hardware")) {
            checkLockedDesktop();
            for (const auto failed : {"wgc", "dxgi"}) {
                qputenv("KIVOVIK_TEST_STALLED_HARDWARE", failed);
                std::string diagnostics;
                DesktopVideo desktop;
                const auto caps = desktop.capabilities(diagnostics);
                auto refreshed = caps;
                refreshed.display = {};
                refreshed.resolutions.clear();
                desktop.refreshDisplayModes(refreshed);
                require(refreshed.display == caps.display && refreshed.resolutions == caps.resolutions
                    && refreshed.hardwareCodecs == caps.hardwareCodecs && refreshed.softwareCodecs == caps.softwareCodecs
                    && refreshed.canUseDxgi == caps.canUseDxgi && refreshed.canUseWgc == caps.canUseWgc,
                    "Refresh current display modes without changing the capture and codec probe");
                std::string isolatedError;
                const auto backend = std::string_view(failed) == "wgc" ? CaptureBackend::dxgi : CaptureBackend::wgc;
                const auto isolated = DesktopVideo{}.capabilities(isolatedError, nullptr, backend);
                require(isolatedError.empty() && isolated.canUseWgc == caps.canUseWgc
                        && isolated.canUseDxgi == caps.canUseDxgi && isolated.hardwareCodecs == caps.hardwareCodecs,
                        "The service and tray each test only their own capture API");
                qunsetenv("KIVOVIK_TEST_STALLED_HARDWARE");
                const bool dxgi = std::string_view(failed) == "wgc";
                const auto blocked = dxgi ? CaptureBackend::wgc : CaptureBackend::dxgi;
                const VideoSettings requested{.preference = EncoderPreference::hardware, .capture = blocked, .roiEnabled = true};
                const auto selected = selectVideoPreferences(requested, caps);
                require(caps.canUseDxgi == dxgi && caps.canUseWgc != dxgi && selected.capture != blocked
                        && selected.roiEnabled && supportedVideoSettings(caps, selected) && !supportedVideoSettings(caps, requested)
                        && caps.supportsAmfRoi(VideoCodec::h264) && caps.supportsAmfRoi(VideoCodec::hevc)
                        && caps.paired444Codecs == (codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc))
                        && diagnostics.contains(failed) && diagnostics.contains("0x80070005"),
                        "One failed capture backend must preserve the other, AMD ROI, paired 4:4:4 and diagnostics");
            }
        }
        std::jthread encoders;
        if (app.arguments().contains("--startup-desktop") && !app.arguments().contains("--stall-hardware"))
            encoders = DesktopVideo::prepareEncoders(QDir::temp().filePath("Kivovik-startup-test").toStdWString());
        checkPasteDirectory();
        checkVideoLabResult();
        checkSettings();
        checkLocalAudio();
        checkGameMouseMotion();
        checkKeyboardRoute();
        checkAmdSync();
        const bool softwareOnly = app.arguments().contains("--software-only");
        if (softwareOnly) checkPresentationQueue();
        if (softwareOnly && !app.arguments().contains("--startup-desktop")) {
            qputenv("KIVOVIK_TEST_STALLED_HARDWARE", "av1");
            auto partial = DesktopVideo::prepareEncoders(settings.path().toStdWString());
            partial.join();
            std::string error;
            const auto caps = DesktopVideo{}.capabilities(error);
            qunsetenv("KIVOVIK_TEST_STALLED_HARDWARE");
            require(!QDir(settings.path()).exists("video-encoders.cache"),
                    "Do not persist an incomplete hardware check");
            require(error.empty() && caps.canUseDxgi && caps.canRenderLocalCursor
                    && caps.hardwareCodecs == (codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc))
                    && caps.paired444Codecs == caps.hardwareCodecs,
                    "A slow optional encoder must not discard working capture or codecs");
        }
        if (app.arguments().contains("--startup-desktop")) {
            const bool av1 = app.arguments().contains("--av1");
            const bool hevc = app.arguments().contains("--hevc");
            const bool stalled = app.arguments().contains("--stall-hardware");
            const bool fullChroma = !softwareOnly && !stalled && app.arguments().contains("--444");
            if (av1 || hevc || fullChroma) {
                const auto codec = av1 ? VideoCodec::av1 : hevc ? VideoCodec::hevc : VideoCodec::h264;
                checkDesktopStartup(stalled, VideoSettings{.bitrate = 8'000'000, .codec = codec,
                    .preference = (softwareOnly || stalled) ? EncoderPreference::software : EncoderPreference::hardware,
                    .localCursor = true, .frameRate = 60,
                    .chroma444 = fullChroma,
                    .capture = stalled ? CaptureBackend::wgc : CaptureBackend::dxgi});
            } else if (stalled) {
                checkDesktopStartup(true, VideoSettings{.bitrate = 2'000'000,
                    .preference = EncoderPreference::software, .localCursor = true, .frameRate = 30});
            } else {
                checkDesktopStartup(false);
            }
            return 0;
        }
        if (app.arguments().contains("--amf-roi")) {
            if (app.arguments().contains("--hevc")) {
                checkV2RoiRefiner();
                checkHevcRoi();
                checkChromaSession();
                checkDesktopStartup(false, VideoSettings{.bitrate = 30'000'000, .codec = VideoCodec::hevc,
                    .preference = EncoderPreference::hardware, .localCursor = true, .frameRate = 90,
                    .capture = CaptureBackend::dxgi, .roiEnabled = true});
                return 0;
            }
            checkDesktopChangesGpu();
            checkAmfRoi();
            VideoSettings settings{.bitrate = 2'000'000, .preference = EncoderPreference::hardware,
                .localCursor = true, .frameRate = 90, .capture = CaptureBackend::dxgi, .roiEnabled = true};
            checkDesktopStartup(false, settings);
            settings.roiEnabled = false;
            settings.frameRate = 30;
            checkDesktopStartup(false, settings);
            return 0;
        }
        if (!softwareOnly && app.arguments().contains("--hardware-desktop")) {
            const bool chroma444 = app.arguments().contains("--444");
            const auto codec = app.arguments().contains("--hevc") ? VideoCodec::hevc
                : app.arguments().contains("--av1") ? VideoCodec::av1 : VideoCodec::h264;
            if (chroma444) {
                checkChromaGpu(codec);
                checkChromaSession();
            } else checkNv12ChromaGpu();
            const bool verified = checkHardwareDesktop(chroma444, codec, app.arguments().contains("--dxgi"),
                                                        app.arguments().contains("--capture-motion"));
            if (chroma444) checkRefinementSamples(codec);
            std::cout << (verified ? "Hardware desktop capture, decode and keyframe checks passed.\n"
                                  : "The selected hardware codec is not available at both endpoints.\n");
            return 0;
        }
        checkConnectionMetrics();
        checkRateGuidance();
        checkAudioSessions();
        checkSessionReconnect();
        checkClipboard();
        checkFileDrag();
        checkFileTransfer();
        checkV2CodecBackends();
        checkNeutralText(softwareOnly);
        checkDiscoveryRecords();
        checkV2FecPmtu();
        if (softwareOnly) {
            checkV2EjyCc();
            checkV2RoiRefiner();
            checkV2Drs();
            checkDrsFrameHeader();
            checkDecoderResetDuringLtr();
            checkLtrDistanceLimit(maxH264LtrRecoveryDistance);
            checkLtrDistanceLimit(maxH264LtrRecoveryDistance + 1);
        }
        {
            // The loopback timestamps packets when the polling test thread reads them.
            const auto period = timeBeginPeriod(1);
            const auto restore = qScopeGuard([period] {
                if (period == TIMERR_NOERROR) timeEndPeriod(1);
            });
            checkV2GsoTransport();
            if (softwareOnly) checkAckedTrafficRemainsSaturated();
        }
        checkV2WireCrypto();
        checkInputLanes();
        if (!softwareOnly) checkSessionLifecycle();
        checkDefaultAuthorization();
        checkLockedDesktop();
        checkDisplayTopology();
        checkInputRejection();
        checkChromaSession();
        if (!softwareOnly) checkBackgroundHost();
        std::cout << (softwareOnly ? "Software encode, session, input and transport checks passed.\n"
                                   : "Session, input and desktop frame checks passed.\n");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
