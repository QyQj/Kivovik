module;
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.stream_transport;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkBackgroundHost()
{
    constexpr ScreenId mainScreen{0xffff'fffdu, 1, 0}, secondScreen{0xffff'fffdu, 1, 1};
    std::atomic<int> moves = 0;
    std::atomic<bool> delayCapture = false;
    std::atomic<bool> oversizedFrame = false;
    std::atomic<bool> rejectMinimumBitrate = false;
    std::atomic<bool> burstFrames = false;
    int burstIndex = 0;
    int outputsAfterOverflow = -1;
    std::atomic<int> firstLocalCursor{-1};
    constexpr std::uint32_t highBitrate = 30'000'000;
    constexpr int paddedFrameRate = 45, rejectedFrameRate = 90, fastFrameRate = 120;
    const auto matchesBudget = [](const VideoSettings& settings, unsigned wireBitrate) {
        return settings.bitrate >= 0.8 * wireBitrate && settings.bitrate < wireBitrate;
    };
    const std::vector paddedH264{std::byte{0}, std::byte{0}, std::byte{1}, std::byte{0x65}, std::byte{0x80},
                                 std::byte{0}, std::byte{0}, std::byte{1}, std::byte{12}, std::byte{0xff}, std::byte{0x80}};
    std::atomic<int> notifications = 0;
    SessionService host(L"background-host", [&](InputEvent event) {
        if (event.kind == InputKind::absoluteMove) ++moves;
        return true;
    }, [&](VideoSettings settings, VideoCaptureRate) -> std::optional<EncodedVideoFrame> {
        if (!settings.allowEncodeSkipping) return {};
        int unseen = -1;
        firstLocalCursor.compare_exchange_strong(unseen, int(settings.localCursor));
        if (delayCapture.exchange(false)) std::this_thread::sleep_for(1050ms);
        // EjyCC can temporarily spend more than 20% on burst payback. Reject only the requested switch.
        if (settings.bitrate <= minVideoBitrate && rejectMinimumBitrate.exchange(false))
            throw std::runtime_error("Encoder rejected the requested bitrate");
        const auto byte = static_cast<std::byte>(settings.bitrate / 1'000'000);
        const bool oneOversized = oversizedFrame.exchange(false);
        const std::size_t size = (settings.frameRate == rejectedFrameRate || oneOversized) ? maxDesktopFrameBytes + 1
            : burstFrames ? (burstIndex++ % 12 == 0 ? 150'000 : 1'000)
            : settings.frameRate == fastFrameRate ? 6'000
            : matchesBudget(settings, 6'000'000) ? 64'000
            : matchesBudget(settings, 8'000'000) ? 25'000 : 1;
        const auto encoder = settings.preference == EncoderPreference::software ? VideoEncoder::software : VideoEncoder::hardware;
        const auto display = settings.display == DisplayResolution{1280, 720} || settings.display == DisplayResolution{}
            ? DisplayResolution{2560, 1440} : evenVideoSize(settings.display);
        auto bytes = settings.frameRate == paddedFrameRate ? paddedH264 : std::vector<std::byte>(size, byte);
        bool key = size != 1'000;
        if (oneOversized) outputsAfterOverflow = 0;
        else if (outputsAfterOverflow >= 0) {
            key = outputsAfterOverflow++ == 3;
            bytes = {key ? std::byte{0xa5} : std::byte{0x7e}};
            if (key) outputsAfterOverflow = -1;
        }
        return EncodedVideoFrame{display.width, display.height, std::move(bytes),
                                 key, encoder, false, settings.codec, 1200, false, settings.frameRate};
    }, {.display = {2560, 1440}, .resolutions = {{2560, 1440}, {1600, 900}, {1280, 720}},
        .hardwareCodecs = allVideoCodecs, .softwareCodecs = codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc),
        .canUseDxgi = true, .canUseVirtualDisplay = true, .canSelectEncodeSkipping = true,
        .screens = {{mainScreen, {2560, 1440}, 60000, true}, {secondScreen, {2560, 1440}, 59940, false}}});
    SessionService controller(L"background-controller");
    const auto port = freePort();
    host.call([&](Session& current) {
        require(current.captureBitrate({highBitrate}) < defaultVideoBitrate,
                "Start a high-limit session at the safe EjyCC startup rate");
        require(current.setListening(true, port, ListenScope::loopback), "Start the background host");
        current.setAudioSharing(false);
    });
    controller.call([&](Session& current) {
        current.setDecoderCapabilities(codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc));
        current.connect({"127.0.0.1", port}, host.deviceId(), {.display = {1280, 800},
                        .codec = VideoCodec::av1, .localCursor = true, .capture = CaptureBackend::dxgi});
    });

    const auto wait = [](auto check, const char* message) {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        do {
            if (check()) return;
            std::this_thread::sleep_for(2ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error(message);
    };
    wait([&] {
        return host.snapshot().status.state == SessionState::pairing
            && controller.snapshot().status.state == SessionState::pairing;
    }, "Pair the background session threads");
    controller.call([](Session& current) { current.confirmPairing(true); });
    host.call([](Session& current) { current.confirmPairing(true); });
    wait([&] {
        return host.snapshot().status.state == SessionState::hosting
            && controller.snapshot().status.state == SessionState::controlling;
    }, "Open the background video stream");
    wait([&] { return host.snapshot().videoEncoder == VideoEncoder::hardware; },
         "Expose the host encoder mode after video starts");
    wait([&] { return controller.snapshot().status.videoCapabilities.has_value(); },
         "Publish authenticated host display and codec capabilities");
    const auto capabilities = *controller.snapshot().status.videoCapabilities;
    require(capabilities.display == DisplayResolution{2560, 1440}
         && capabilities.resolutions == std::vector<DisplayResolution>{{2560, 1440}, {1600, 900}, {1280, 720}},
            "Offer the resolutions supported by the host display");
    require(!(capabilities.hardwareCodecs & codecBit(VideoCodec::av1)), "Hide formats the controller cannot decode");
    wait([&] {
        const auto snapshot = controller.snapshot(true);
        return snapshot.frame && snapshot.frame->width == 2560 && snapshot.frame->height == 1440
            && snapshot.frame->encodeTimeUs == 1200 && snapshot.status.videoRoundTrip.has_value();
    }, "Receive the native frame and measured TLS round trip");
    const auto initial = controller.snapshot().status;
    require(firstLocalCursor == 1 && initial.initialVideoNegotiated && initial.videoSettings.localCursor
            && initial.videoSettings.codec == VideoCodec::h264 && initial.videoSettings.display == DisplayResolution{}
            && initial.videoSettings.capture == CaptureBackend::dxgi,
            "Apply the supported startup preferences to the first capture");
    delayCapture = true;
    PresentationTiming stall;
    wait([&] {
        const auto snap = controller.snapshot(true);
        if (!snap.frame || !snap.frame->timing.host || snap.frame->timing.host->captureWorkMs < 1000) return false;
        stall.frame = snap.frame->timing;
        stall.outputGapMs = stall.frame.arrivalGapMs;
        return true;
    }, "Receive the host timing for a one-second capture stall");
    require(stall.frame.host->captureWorkMs >= 1000 && stall.frame.arrivalGapMs >= 950
            && stall.longestStage() == "capture", "Distinguish blocked capture from transport delay");
    controller.call([&](Session& s) { s.reportPresentation(stall, "stall"); });
    const auto id = QString::fromStdString(controller.snapshot().status.traceId);
    const auto hasEvent = [&](bool hostLog, const char* event, const char* stage, int extraMs = -1) {
        bool found = false;
        visitSessionLog(hostLog ? "host.jsonl" : "controller.jsonl", id, [&](const QJsonObject& row) {
            if (row.value("event").toString() == event && row.value("frame").toInteger() == stall.frame.number
                && row.value("stage").toString() == stage && row.value("outputGapBeyondSourceMs").toInt(-1) == extraMs)
                found = true;
        });
        return found;
    };
    wait([&] { return hasEvent(false, "stall", "capture") && hasEvent(true, "peer_stall", "capture"); },
         "Find the same measured stall in both live logs");
    PresentationTiming networkGap;
    networkGap.frame.host.emplace().sendGapMs = 17;
    networkGap.frame.arrivalGapMs = 1010;
    require(networkGap.longestStage() == "delivery_gap", "Compare frame spacing across independent clocks");
    networkGap.frame.host->sendGapMs = 110;
    networkGap.frame.host->sourceGapMs = 110;
    networkGap.frame.number = stall.frame.number;
    networkGap.outputGapMs = networkGap.frame.arrivalGapMs = 110;
    require(networkGap.gapEvent() == "source_wait", "Keep a confirmed desktop wait out of the stall count");
    controller.call([&](Session& s) { s.reportPresentation(networkGap, networkGap.gapEvent()); });
    networkGap.outputGapMs = networkGap.frame.arrivalGapMs = 169;
    require(networkGap.gapEvent() == "stall" && networkGap.longestStage() == "delivery_gap",
            "Report 59 ms of delivery delay after a 110 ms wait for a source frame");
    controller.call([&](Session& s) { s.reportPresentation(networkGap, networkGap.gapEvent()); });
    wait([&] { return hasEvent(false, "source_wait", "source_update_gap", 0)
                   && hasEvent(false, "stall", "delivery_gap", 59) && hasEvent(true, "peer_stall", "delivery_gap", 59); },
         "Record the desktop wait locally and the additional delivery delay on both ends");
    require(!hasEvent(true, "peer_stall", "source_update_gap", 0), "Keep ordinary source waits out of host stall reports");
    networkGap.frame.arrivalGapMs = 110;
    networkGap.outputGapMs = 160;
    require(networkGap.longestStage() == "output_gap", "Keep an unexplained 50 ms output delay visible");
    networkGap.outputGapMs = 112;
    networkGap.decodeWorkMs = 55;
    require(networkGap.longestStage() == "decode", "Keep independent decoder work visible during idle intervals");
    networkGap.decodeWorkMs = 0;
    networkGap.swapWaitMs = 50;
    require(networkGap.longestStage() == "window_swap", "Report a delayed swap following an ordinary source wait");
    networkGap.swapWaitMs = 0;
    networkGap.skippedOutputFrames = 1;
    require(networkGap.gapEvent() == "stall", "Require consecutive output frames to account for a whole gap");
    networkGap.skippedOutputFrames = 0;
    networkGap.frame.host->imagesWithoutOutput = 1;
    require(networkGap.longestStage() == "encoder_pending", "Keep pending encoder output visible");
    networkGap.frame.host->imagesWithoutOutput = 0;
    networkGap.frame.host->sendGapMs = 140;
    require(networkGap.gapEvent() == "stall", "Keep a host interval that disagrees with the source");
    networkGap.outputGapMs = networkGap.frame.arrivalGapMs = 30'000;
    networkGap.frame.host->sourceGapMs = networkGap.frame.host->sendGapMs = 30'000;
    require(networkGap.gapEvent() == "source_wait", "Recognize a long interval between desktop updates");
    networkGap.frame.host.reset();
    require(networkGap.longestStage() == "receive_gap", "Leave the sender unknown when timing is absent");
    networkGap.frame.arrivalGapMs = 16;
    networkGap.uiWaitMs = 700;
    require(networkGap.longestStage() == "ui_dispatch", "Identify a stalled GUI callback");
    networkGap.swapWaitMs = 850;
    require(networkGap.longestStage() == "window_swap", "Separate window swap from decoder completion");

    controller.onUpdate([&] { ++notifications; });
    wait([&] { return notifications.load() != 0; }, "Notify the consumer of the existing session");
    require(controller.takeUpdate().status.state == SessionState::controlling, "Read the published session");
    std::binary_semaphore workerEntered{0}, resumeWorker{0};
    std::atomic<bool> workerTimedOut = false;
    controller.post([&](Session&) {
        workerEntered.release();
        workerTimedOut = !resumeWorker.try_acquire_for(1s);
    });
    workerEntered.acquire();
    controller.requestDesktopFrame(true);
    const auto cached = controller.takeUpdate();
    resumeWorker.release();
    require(!workerTimedOut && cached.status.state == SessionState::controlling,
            "Read published state and request video without waiting for a busy session thread");
    wait([&] { return controller.takeUpdate().frame.has_value(); }, "Deliver one asynchronously requested frame");
    require(!controller.takeUpdate().frame, "Do not return a video frame twice");

    burstFrames = true;
    std::chrono::steady_clock::time_point largeReceived{};
    int followingFrames = 0;
    auto shortestGap = 1s + 0ms;
    wait([&] {
        const auto snapshot = controller.snapshot(true);
        if (!snapshot.frame) return false;
        const auto now = std::chrono::steady_clock::now();
        if (snapshot.frame->bytes.size() == 150'000) largeReceived = now;
        else if (largeReceived != std::chrono::steady_clock::time_point{} && snapshot.frame->bytes.size() == 1'000) {
            shortestGap = std::min(shortestGap, std::chrono::duration_cast<std::chrono::milliseconds>(now - largeReceived));
            largeReceived = {};
            ++followingFrames;
        }
        return followingFrames == 3;
    }, "Receive large keyframes followed by small frames at 12 Mbps");
    burstFrames = false;
    require(shortestGap < 80ms, "Deliver the next small frame promptly after the paced large frame");
    require(capabilities.canSelectFrameRate && VideoSettings{}.frameRate == 60, "Offer a 60 fps default");
    auto fixedRate = capabilities;
    fixedRate.canSelectFrameRate = false;
    require(supportedVideoSettings(fixedRate, {}) && !supportedVideoSettings(fixedRate, {.frameRate = 30}),
            "Keep fixed-rate peers at their advertised default");
    require(!validVideoSettings({.frameRate = 0}) && !validVideoSettings({.frameRate = 145}),
            "Reject frame rates outside the selectable range");
    require(!VideoSettings{}.localCursor && capabilities.canRenderLocalCursor, "Negotiate local cursor display");
    require(validCursorGeometry(48, 32, 47, 0) && !validCursorGeometry(48, 32, 48, 0)
            && !validCursorGeometry(257, 32, 0, 0), "Validate cursor size and hotspot");
    require(!supportedVideoSettings(capabilities, {defaultVideoBitrate, {1234, 567}}),
            "Reject resolutions outside the host list");

    const VideoSettings virtualSettings{.display = {2026, 1140}, .virtualDisplay = VirtualDisplayMode{73500, 10, true, true}};
    require(capabilities.canUseVirtualDisplay && supportedVideoSettings(capabilities, virtualSettings)
            && !supportedVideoSettings(VideoCapabilities{}, virtualSettings), "Negotiate custom virtual output explicitly");
    auto odd = virtualSettings;
    odd.display = {2025, 1139};
    require(supportedVideoSettings(capabilities, odd) && evenVideoSize(odd.display) == DisplayResolution{2024, 1138}
            && !validVideoSize(odd.display.width, odd.display.height), "Separate virtual output dimensions from video alignment");
    odd.preference = EncoderPreference::hardware;
    require(!supportedVideoSettings(capabilities, odd), "Never silently downgrade a hardware-only stream");
    require(!validVirtualDisplay({47, 1140}, {}) && !validVirtualDisplay({8192, 8192}, {})
            && !validVirtualDisplay({1920, 1080}, {60000, 8, true})
            && !validVirtualDisplay({1920, 1080}, {0}) && !validVirtualDisplay({1920, 1080}, {1000001})
            && !validVirtualDisplay({1920, 1080}, {60000, 12}), "Reject invalid virtual display modes");
    require(selectVideoPreferences(virtualSettings, capabilities).display == DisplayResolution{}
            && !selectVideoPreferences(virtualSettings, capabilities).virtualDisplay,
            "Do not silently activate a private output at session startup");
    const auto applyAndObserve = [&](VideoSettings selected, auto matchesFrame, const char* message) {
        controller.call([&](Session& current) { current.requestVideoSettings(selected); });
        // The first UDP frame may arrive before the TLS response. Require both in either order.
        bool observed = false;
        wait([&] {
            const auto snapshot = controller.snapshot(true);
            if (snapshot.frame && matchesFrame(*snapshot.frame)) observed = true;
            return observed && !snapshot.status.videoSettingsPending && snapshot.status.videoSettings == selected
                && host.snapshot().status.videoSettings == selected;
        }, message);
    };
    require(capabilities.screens.size() == 2 && capabilities.screens[1].id == secondScreen
            && capabilities.screens[1].refreshMilliHz == 59940, "Retain distinct sources with the same dimensions");
    auto tabs = controller.snapshot().status.videoSettings;
    const auto switchScreen = [&](ScreenId target) {
        tabs.selectScreen(target);
        const auto previous = controller.snapshot().status.screenFirstFrame;
        applyAndObserve(tabs, [](const auto& frame) { return frame.keyFrame && frame.streamStart; },
                        "A confirmed tab change starts an independent stream on the existing connection");
        const auto confirmed = controller.snapshot().status;
        require(confirmed.screenFirstFrame && confirmed.screenFirstFrame != previous && confirmed.traceId == initial.traceId,
                "Associate the first frame with its screen without reconnecting");
    };
    switchScreen(secondScreen);
    tabs.outputs[0] = {{2560, 1440}, {144000, 10, true}, secondScreen};
    switchScreen(ScreenId::virtualScreen(0));
    tabs.outputs[7] = {{1920, 1080}, {120000}};
    switchScreen(ScreenId::virtualScreen(7));
    auto mismatchTabs = tabs;
    mismatchTabs.outputs[7].size = {1280, 720};
    mismatchTabs.selectScreen(tabs.screen);
    controller.call([&](Session& current) { current.requestVideoSettings(mismatchTabs); });
    wait([&] {
        const auto snapshot = controller.snapshot(true);
        return !snapshot.status.videoSettingsPending && !snapshot.status.videoSettingsMessage.empty()
            && snapshot.status.videoSettings == tabs && host.snapshot().status.videoSettings == tabs
            && snapshot.frame && snapshot.frame->width == tabs.display.width;
    }, "A failed resize restores the active tab and leaves the replaced physical screen intact");
    switchScreen(mainScreen);
    require(!tabs.virtualDisplay && tabs.hasVirtualOutputs() && !selectVideoPreferences(tabs, capabilities).hasVirtualOutputs(),
            "Physical capture retains other outputs only within the active session");
    auto invalid = tabs;
    invalid.selectScreen(secondScreen);
    require(!supportedVideoSettings(capabilities, invalid), "Reject capture of a replaced physical source");
    invalid.selectScreen({1, 1, 7});
    require(!supportedVideoSettings(capabilities, invalid), "Reject an unadvertised source");
    invalid = tabs;
    invalid.outputs[7].replaces = secondScreen;
    require(!supportedVideoSettings(capabilities, invalid), "Reject two replacements for one source");
    invalid = tabs;
    invalid.outputs[7].mode.privacy = true;
    require(!supportedVideoSettings(capabilities, invalid), "Never expose sibling outputs in privacy mode");
    tabs.outputs[0] = {};
    switchScreen(secondScreen);
    tabs.outputs[7] = {};
    switchScreen({});
    const auto beforeSkipping = controller.snapshot().status.videoSettings;
    auto ordered = beforeSkipping;
    ordered.allowEncodeSkipping = false;
    controller.call([ordered](Session& current) { current.requestVideoSettings(ordered); });
    wait([&] {
        const auto status = controller.snapshot(true).status;
        return !status.videoSettingsPending && status.videoSettings == ordered && host.snapshot().status.videoSettings == ordered;
    }, "Confirm encoder backpressure on a static desktop without waiting for a picture");
    applyAndObserve(beforeSkipping, [](const auto&) { return true; }, "Resume motion with encoder replacement enabled");
    odd.preference = EncoderPreference::software;
    auto resized = virtualSettings;
    resized.display = {1920, 1080};
    for (const auto& selected : {virtualSettings, resized, odd, VideoSettings{}}) {
        const auto size = selected.virtualDisplay ? evenVideoSize(selected.display) : capabilities.display;
        applyAndObserve(selected, [&](const auto& frame) {
            return frame.streamStart && frame.width == size.width && frame.height == size.height;
        }, "Confirm the initial, updated or restored output over loopback");
        if (selected == virtualSettings) {
            auto mismatch = selected;
            mismatch.display = {1280, 720}; // This source deliberately returns 2560x1440 for this request.
            mismatch.virtualDisplay->privacy = false;
            controller.call([&](Session& current) { current.requestVideoSettings(mismatch); });
            wait([&] {
                const auto snapshot = controller.snapshot(true);
                return !snapshot.status.videoSettingsPending && !snapshot.status.videoSettingsMessage.empty()
                    && snapshot.status.videoSettings == selected && host.snapshot().status.videoSettings == selected
                    && snapshot.frame && snapshot.frame->width == selected.display.width;
            }, "A rejected live resize retains the confirmed private display and resumes its frames");
        }
    }

    controller.call([](Session& current) {
        current.chooseMode(MouseMode::desktop);
        current.acquireInput();
    });
    wait([&] { return controller.snapshot().status.capture == CaptureState::captured; }, "Capture background input");

    for (bool encrypted : {false, true, false}) {
        controller.call([encrypted](Session& current) { current.requestVideoEncryption(encrypted); });
        wait([&] {
            const auto snapshot = controller.snapshot(true);
            return !snapshot.status.videoSettingsPending && snapshot.status.videoEncrypted == encrypted
                && snapshot.frame && snapshot.frame->bytes.size() == 1;
        }, "Receive video after toggling encryption during input capture");
        require(controller.snapshot().status.capture == CaptureState::captured, "Retain input capture across a transport change");
    }

    {
        const VideoSettings settings{.bitrate = highBitrate, .frameRate = paddedFrameRate};
        applyAndObserve(settings, [&](const auto& frame) {
            return frame.streamStart && std::ranges::equal(frame.bytes, std::span(paddedH264).first(5));
        }, "Send only the coded picture at the selected encoder target");
        wait([&] {
            bool sampled = false;
            visitSessionLog("host.jsonl", id, [&](const QJsonObject& row) {
                if (row.value("event").toString() != "sample"
                    || row.value("bitrateLimit").toInteger() != highBitrate
                    || row.value("fpsLimit").toInt() != paddedFrameRate) return;
                const auto encoder = row.value("encoderBudgetBps").toInteger();
                require(encoder > 0 && encoder < row.value("pacingBps").toInteger()
                        && encoder == row.value("targetBitrate").toInteger(),
                        "Report the EjyCC wire pace and the encoder budget independently");
                sampled = true;
            });
            return sampled;
        }, "Sample the unified bitrate during a sparse high-limit stream");
    }

    const VideoSettings capped{.bitrate = 8'000'000, .frameRate = 30};
    applyAndObserve(capped, [](const auto& frame) {
        return frame.streamStart && frame.frameRate == 30 && frame.bytes.size() == 25'000;
    }, "Apply the reduced encoder budget at 8 Mbps and 30 fps");
    const auto capStart = std::chrono::steady_clock::now();
    int cappedFrames = 0;
    wait([&] {
        if (controller.snapshot(true).frame) ++cappedFrames;
        return cappedFrames == 30;
    }, "Deliver 30 complete frames at 8 Mbps");
    const auto cappedElapsed = std::chrono::steady_clock::now() - capStart;
    std::cout << "30 frames at 8 Mbps in " << std::chrono::duration_cast<std::chrono::milliseconds>(cappedElapsed).count() << " ms\n";
    require(cappedElapsed >= 950ms && cappedElapsed <= 1160ms, "Sustain near 30 fps without exceeding the capture cap");

    const VideoSettings fastCapture{.bitrate = highBitrate, .frameRate = fastFrameRate};
    applyAndObserve(fastCapture, [](const auto& frame) {
        return frame.streamStart && frame.frameRate == fastFrameRate;
    }, "Apply the 120 fps capture rate");
    const auto fastStart = std::chrono::steady_clock::now();
    int fastFrames = 0;
    wait([&] {
        if (controller.snapshot(true).frame) ++fastFrames;
        return fastFrames == 120;
    }, "Deliver 120 frames after a frame rate change");
    const auto fastElapsed = std::chrono::steady_clock::now() - fastStart;
    std::cout << "120 frames at a 120 fps cap in " << std::chrono::duration_cast<std::chrono::milliseconds>(fastElapsed).count() << " ms\n";
    require(fastElapsed >= 950ms && fastElapsed <= 1150ms, "Sustain near 120 fps without accumulating timer drift");

    constexpr VideoSettings reduced{6'000'000};
    int reducedTargetFrames = 0;
    applyAndObserve(reduced, [&](const auto& frame) {
        if (frame.bytes.size() != 64'000) return false;
        if (reducedTargetFrames == 0)
            require(frame.streamStart && frame.keyFrame, "Start the changed stream with a keyframe");
        return ++reducedTargetFrames == 3;
    }, "Apply the new encoder target on the existing connection");
    require(controller.snapshot().status.capture == CaptureState::captured, "Keep input captured while changing bitrate");

    for (const VideoSettings rejected : {VideoSettings{minVideoBitrate},
            VideoSettings{.bitrate = maxVideoBitrate, .frameRate = rejectedFrameRate}}) {
        rejectMinimumBitrate = rejected.bitrate == minVideoBitrate;
        controller.call([rejected](Session& current) { current.requestVideoSettings(rejected); });
        bool restarted = false;
        wait([&] {
            const auto snapshot = controller.snapshot(true);
            restarted |= snapshot.frame && snapshot.frame->streamStart;
            return restarted && !snapshot.status.videoSettingsMessage.empty() && snapshot.status.videoSettings == reduced;
        }, "Reject an encoder error or oversized keyframe and resume the previous stream");
        require(!rejectMinimumBitrate, "Exercise the encoder failure at the minimum configured bitrate");
    }

    wait([&] {
        bool sampled = false;
        visitSessionLog("host.jsonl", id, [&](const QJsonObject& row) {
            if (row.value("event").toString() != "sample" || row.value("bitrateLimit").toInteger() != reduced.bitrate) return;
            const auto pace = row.value("pacingBps").toInteger();
            require(pace > 0 && pace <= reduced.bitrate, "Keep ordinary pacing within the configured limit even with oversized keyframes");
            sampled |= row.value("sentWireBps").toInteger() > 0;
        });
        return sampled;
    }, "Sample the reduced UDP pace while oversized keyframes are being sent");

    controller.call([](Session& current) { current.requestVideoSettings({6'000'000, {1280, 720}}); });
    wait([&] {
        const auto snapshot = controller.snapshot(true);
        return !snapshot.status.videoSettingsMessage.empty() && snapshot.status.videoSettings == reduced
            && snapshot.frame && snapshot.frame->keyFrame && !snapshot.frame->streamStart && snapshot.frame->width == 2560;
    }, "Reject a resolution change when the capture still produces the old size");

    auto localCursor = reduced;
    localCursor.localCursor = true;
    auto previous = reduced;
    for (const auto changed : {localCursor, reduced,
                              VideoSettings{6'000'000, {1600, 900}},
                              VideoSettings{6'000'000, {1600, 900}, VideoCodec::hevc},
                              VideoSettings{6'000'000, {1600, 900}, VideoCodec::hevc, EncoderPreference::software},
                              VideoSettings{6'000'000, {}, VideoCodec::hevc, EncoderPreference::software}}) {
        const bool newStream = encoderParametersChanged(previous, changed) || previous.display != changed.display
            || previous.preference != changed.preference;
        applyAndObserve(changed, [&](const auto& frame) {
            return frame.streamStart == newStream && frame.codec == changed.codec && frame.localCursor == changed.localCursor
                && frame.width == (changed.display.width ? changed.display.width : 2560)
                && frame.height == (changed.display.height ? changed.display.height : 1440)
                && (frame.encoder == VideoEncoder::software) == (changed.preference == EncoderPreference::software);
        }, "Switch one setting at a time and return to native resolution");
        require(controller.snapshot().status.capture == CaptureState::captured, "Keep input captured while switching video");
        previous = changed;
    }

    oversizedFrame = true;
    wait([&] {
        const auto snapshot = controller.snapshot(true);
        if (!snapshot.frame) return false;
        const auto& frame = *snapshot.frame;
        require(!frame.bytes.empty() && frame.bytes.front() != std::byte{0x7e},
                "Keep the last picture and suppress predictions after an oversized frame");
        if (frame.bytes.front() != std::byte{0xa5}) return false;
        return snapshot.status.state == SessionState::controlling && !frame.streamStart && frame.keyFrame;
    }, "Resume the existing stream with an independent frame after an oversized output");

    int frames = 0;
    std::jthread peer([&](std::stop_token stop) {
        while (!stop.stop_requested()) {
            if (controller.snapshot(true).frame) ++frames;
            controller.post([](Session& current) { current.sendInput({InputKind::absoluteMove, 24000, 24000}); });
            std::this_thread::sleep_for(25ms);
        }
    });

    // The main event loop does no work for longer than both session timeouts.
    std::this_thread::sleep_for(5400ms);
    peer.request_stop();
    peer.join();
    require(frames > 2 && moves > 2, "Keep producing video and applying input while the GUI is blocked");
    require(host.snapshot().status.state == SessionState::hosting
            && controller.snapshot().status.state == SessionState::controlling,
            "Keep the background host connected through a GUI stall");

    controller.call([](Session&) { std::this_thread::sleep_for(220ms); });
    wait([&] {
        bool sampled = false, resumed = false;
        visitSessionLog("controller.jsonl", id, [&](const QJsonObject& row) {
            const auto event = row.value("event").toString();
            sampled |= event == "controller_pause" && row.value("sessionGapMs").toInt() >= 75;
            resumed |= event == "session_gap" && row.value("beforeUpdateMs").toInt() >= 200;
        });
        return sampled && resumed;
    }, "Observe a blocked session independently and log the interrupted tick on resume");
}
}
