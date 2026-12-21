module kivovik.tests;

import std;
import kivovik.session;
import kivovik.audio_transport;
import kivovik.transport;
import kivovik.congestion;

extern "C" void checkAudioPackets() noexcept(false);

namespace kivovik::tests {
namespace {
using namespace std::chrono_literals;
using audio::DeviceStats;
using audio::Devices;
using audio::Frame;

void openDesktop(Session& controller, Session& host)
{
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen for a local audio session");
    connectAndAuthorize(controller, host, port, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Audio tests require an active desktop");
}

void checkAudioBudget()
{
    static_assert(audio::wireRate(false) == 230'400 && audio::wireRate(true) == 262'400);
    using enum audio::Quality;
    static_assert(audio::wireRate(false, smooth) == 115'200 && audio::wireRate(true, smooth, 1) == 196'800);
    static_assert(audio::wireRate(false, standard, 1) == 288'000 && audio::wireRate(true, standard, 2) == 393'600);
    static_assert(audio::wireRate(false, high) == 358'400 && audio::wireRate(true, high, 2) == 585'600);
    for (bool ipv6 : {false, true}) {
        congestion::EjyCc cc({.userCapBps = 8'000'000, .initialBps = 8'000'000, .minEncoderBps = 400'000,
                              .ipv6 = ipv6});
        const auto base = cc.decision();
        const auto peak = cc.burstBudget(true, 10000, 5000);
        const auto reserve = audio::wireRate(ipv6);
        require(cc.reserveWireRate(reserve), "Accept standard audio reservation");
        const auto video = cc.decision();
        require(video.currentBps == base.currentBps && video.wireTargetBps == base.wireTargetBps - reserve
                && video.pacingBps == base.pacingBps - reserve && video.encoderBps < base.encoderBps
                && cc.burstBudget(true, 10000, 5000).peakBps < peak.peakBps, "Reserve before overhead and bursts");
        require(!cc.reserveWireRate(7'600'000) && cc.decision().encoderBps == video.encoderBps,
                "Do not overcommit the encoder minimum");
        require(cc.reserveWireRate(0) && cc.decision().encoderBps == base.encoderBps, "Release the audio reservation");
        for (const double cap : {6'000'000., 10'000'000., 15'000'000.}) {
            congestion::EjyCc limited({.userCapBps = cap, .initialBps = cap, .minEncoderBps = 400'000, .ipv6 = ipv6});
            const auto available = limited.decision().wireTargetBps;
            for (auto quality : {smooth, standard, high}) {
                const auto rate = audio::wireRate(ipv6, quality, audio::profile(quality).maxParity);
                require(limited.reserveWireRate(rate) && limited.decision().wireTargetBps == available - rate
                    && limited.decision().wireTargetBps + rate <= cap, "Charge all audio protection to the shared cap");
            }
        }
    }
}

void checkNoCapability(bool legacyHost)
{
    const auto name = legacyHost ? L"old-host" : L"old-controller";
    const std::optional devices{Devices{}};
    Session controller(std::wstring(name) + L"-c", {}, AuthorizationPolicy::explicitApproval,
                       legacyHost ? devices : std::nullopt);
    Session host(std::wstring(name) + L"-h", {}, AuthorizationPolicy::explicitApproval,
                 legacyHost ? std::nullopt : devices);
    openDesktop(controller, host);
    controller.requestAudio(true);
    require(!controller.status().audioSupported && !host.status().audioSupported
            && !controller.status().audioRequested && !host.status().audioReservedBps && host.needsDesktopFrame(),
            "Missing optional capability keeps the video-only path in either direction");
}

void checkBlockedAudio()
{
    stream::UdpEndpoint silent({"127.0.0.1", stream::UdpReceiveMode::Nonblocking});
    const std::array<std::byte, 64> secret{std::byte{1}};
    auto played = std::make_shared<std::atomic<bool>>();
    Devices devices;
    devices.render = [played](auto, const auto&) { *played = true; return DeviceStats{}; };
    audio::Channel receiver("127.0.0.1");
    receiver.start(false, {"127.0.0.1", silent.localPort()}, secret, devices);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (receiver.state() == audio::LinkState::opening && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    require(receiver.state() == audio::LinkState::timeout && !*played, "No playback without authenticated UDP readiness");
}
}

void checkAudioNetwork();
void checkDelayedAudioStop();

void checkAudioSessions()
{
    AudioSync sync;
    const auto now = std::chrono::steady_clock::now();
    sync.mark(11, 4800, now);
    sync.swapped(10, now);
    require(!sync.measure(now, 4800, now), "Require the matching frame");
    sync.swapped(11, now);
    require(sync.measure(now, 4320, now + 5ms) == 15, "Positive skew means later audio");
    sync.swapped(12, now + 1s);
    sync.mark(12, 52800, now + 1s);
    require(sync.measure(now + 1s, 52800, now + 1015ms) == 15 && sync.targetMs() == 29,
            "Trim the buffer only on consistent video samples");
    require(!sync.measure(now + 4s, 196800, now + 4s) && sync.targetMs() == 30,
            "Expire stale offsets on a static desktop");
    sync.mark(13, 196320, now + 4s);
    sync.swapped(13, now + 4s + 20ms);
    require(sync.measure(now + 4s + 20ms, 196800, now + 4s + 10ms) == -20,
            "Negative skew means earlier audio");
    checkDelayedAudioStop();
    checkAudioNetwork();
    checkAudioPackets();
    checkAudioBudget();
    checkBlockedAudio();
    checkNoCapability(true);
    checkNoCapability(false);

    struct DeviceState {
        std::atomic<unsigned> opened{}, rendered{}, stopped{};
        std::atomic<bool> changeInput{}, changeOutput{}, stall{}, unavailable{}, skipCapture{}, silent{};
    };
    auto state = std::make_shared<DeviceState>();
    auto& [opened, rendered, stopped, changeInput, changeOutput, stall, unavailable, skipCapture, silent] = *state;
    Devices devices;
    devices.capture = [state](std::stop_token stop, const auto& consume) {
        if (state->unavailable) throw std::runtime_error("No output device");
        const auto generation = ++state->opened;
        Frame frame;
        if (generation == 1) {
            for (unsigned i = 0; i < 50; ++i) {
                consume(frame);
                frame.firstSample += audio::samplesPerChannel;
            }
        }
        for (unsigned i = 0; i < 240; ++i)
            frame.samples[2 * i] = float(.1 * std::sin(i * std::numbers::pi / 40));
        while (!stop.stop_requested()) {
            if (state->changeInput.exchange(false)) throw audio::DeviceChanged("capture");
            frame.deviceTime = std::chrono::steady_clock::now() - 5ms;
            frame.rawDeviceTime = frame.deviceTime + 275ms;
            if (state->skipCapture.exchange(false)) frame.firstSample += 12 * audio::samplesPerChannel;
            if (!state->stall) {
                auto captured = frame;
                if (state->silent) captured.samples.fill(0);
                consume(captured);
            }
            frame.firstSample += 240;
            std::this_thread::sleep_for(5ms);
        }
        return DeviceStats{};
    };
    devices.render = [state](std::stop_token stop, const auto& supply) {
        Frame frame;
        while (!stop.stop_requested()) {
            if (state->changeOutput.exchange(false)) throw audio::DeviceChanged("render");
            frame.deviceTime = std::chrono::steady_clock::now() + 10ms;
            if (!supply(frame)) break;
            if (std::ranges::max(frame.samples) > .05f) ++state->rendered;
            std::this_thread::sleep_for(5ms);
        }
        ++state->stopped;
        return DeviceStats{};
    };
    Session controller(L"audio-controller", {}, AuthorizationPolicy::explicitApproval, devices);
    Session host(L"audio-host", [](InputEvent) { return true; }, AuthorizationPolicy::explicitApproval, devices);
    openDesktop(controller, host);
    require(host.status().audioSharing && controller.status().audioAllowed && controller.status().audioRequested,
            "Remote control approval enables sharing and playback by default");
    const auto waitAudio = [&] {
        const auto before = rendered.load();
        waitFor(controller, host, [&] {
            return controller.status().audioActive && controller.status().audioPlaying
                && host.status().audioActive && rendered >= before + 5;
        }, "Receive decoded audio over authenticated UDP");
        require(host.status().audioReservedBps == audio::wireRate(false, controller.status().audioQuality,
                                                                 host.status().audioParity),
                "Reserve negotiated IPv4 audio wire rate");
    };
    const auto waitStopped = [&] {
        waitFor(controller, host, [&] {
            return !controller.status().audioActive && !controller.status().audioPlaying && !host.status().audioReservedBps;
        }, "Stop both workers and release audio bandwidth");
    };
    waitAudio();
    require(opened == 1, "A 250 ms loopback silence correction must not restart the audio device");
    host.publishVideoCapabilities({.display = {1280, 720}});
    waitFor(controller, host, [&] { return controller.status().videoCapabilities.has_value(); }, "Video capabilities");
    controller.requestVideoEncryption(false);
    waitFor(controller, host, [&] { return !controller.status().videoEncrypted; }, "Enable plaintext video only");
    SoftwareVideoEncoder encoder(640, 360);
    auto keyFrame = encoder.encode(std::vector<std::uint32_t>(640 * 360, 0xff3280c0));
    require(keyFrame && keyFrame->keyFrame, "Encode a desktop frame for concurrent audio/video");
    waitFor(controller, host, [&] { return rendered >= 16; }, "Accumulate audio before matching a calibrated capture stamp");
    const auto transferFrame = [&] {
        const auto now = std::chrono::steady_clock::now();
        keyFrame->encodeTiming = VideoEncodeTiming{now, now, now};
        host.sendDesktopFrame(*keyFrame);
        std::optional<EncodedVideoFrame> received;
        waitFor(controller, host, [&] {
            received = controller.takeDesktopFrame();
            return received.has_value();
        }, "Receive desktop video independently of audio");
        require(received->bytes == keyFrame->bytes, "Preserve video payload during audio transitions");
        if (const auto sync = controller.status().audioSync)
            sync->swapped(std::uint32_t(received->timing.number), std::chrono::steady_clock::now());
    };
    keyFrame->pipelineTiming.emplace();
    keyFrame->pipelineTiming->reused = true;
    transferFrame();
    waitAudio();
    require(!controller.status().audioOffsetMs, "A reused image has no new source timestamp");
    keyFrame->pipelineTiming.reset();
    transferFrame();
    waitAudio();
    require(opened == 1, "Video encryption changes do not restart audio");
    waitFor(controller, host, [&] {
        const auto& v = controller.status();
        return v.audioOffsetMs && v.audioSettled && v.audioBufferMs && v.audioWireKbps;
    }, "Match TLS audio time with an actually presented frame and publish playout counters");
    require(std::abs(*controller.status().audioOffsetMs) < 150, "Keep raw loopback QPC out of audio marks");
    capture(controller, host);
    controller.sendInput({InputKind::wheel, 120});
    waitFor(controller, host, [&] {
        const auto& status = controller.status();
        return status.audioPlaying && status.mouseActive && !status.keyboardActive;
    }, "A scroll lights only the mouse alongside playing audio");
    controller.sendInput({InputKind::keyDown, 0x1e});
    silent = true;
    waitFor(controller, host, [&] {
        const auto& status = controller.status();
        return status.audioActive && !status.audioPlaying && !status.mouseActive && status.keyboardActive;
    }, "A held key stays active after the mouse goes idle and the audio stream goes silent");
    silent = false;
    waitAudio();
    controller.releaseInput();
    require(!controller.status().keyboardActive && !controller.status().mouseActive && controller.status().audioPlaying,
            "Releasing input clears both input indicators without interrupting playback");
    controller.setVideoPaused(true);
    waitStopped();
    controller.setVideoPaused(false);
    waitAudio();
    host.setAudioSharing(false);
    waitStopped();
    waitFor(controller, host, [&] { return stopped == 2; }, "Retire both playback generations");
    require(!controller.status().audioRequested && !controller.status().audioAllowed,
            "Revoke live capture without retaining playback");
    controller.requestAudio(true);
    require(!controller.status().audioRequested, "Do not play while the host denies sharing");
    unavailable = true;
    host.setAudioSharing(true);
    waitFor(controller, host, [&] { return !controller.status().audioMessage.empty(); }, "Report failed capture");
    waitStopped();
    require(controller.status().audioRequested, "Keep listening while the capture device is unavailable");
    const auto beforeStall = opened.load();
    stall = true;
    unavailable = false;
    waitFor(controller, host, [&] { return opened > beforeStall; }, "Reopen capture without toggling playback");
    waitStopped();
    require(host.needsDesktopFrame() && controller.status().state == SessionState::controlling, "Keep video after audio failure");
    transferFrame();
    require(controller.status().audioRequested, "Retry when no audio arrived after the handshake");
    stall = false;
    waitAudio();
    controller.requestAudio(false);
    waitStopped();
    controller.requestAudio(true);
    waitAudio();
    stall = true;
    waitStopped();
    require(controller.status().audioRequested, "Keep playback requested after an active stream times out");
    controller.requestAudio(false);
    stall = false;
    const auto mutedAt = std::chrono::steady_clock::now();
    waitFor(controller, host, [&] { return std::chrono::steady_clock::now() - mutedAt >= 750ms; },
            "Let a pending audio retry expire while muted");
    require(!controller.status().audioRequested && !host.status().audioReservedBps,
            "Muting during recovery cancels reopening");
    host.setAudioSharing(false);
    waitFor(controller, host, [&] { return !controller.status().audioAllowed; }, "Disable sharing while muted");
    host.setAudioSharing(true);
    waitFor(controller, host, [&] { return controller.status().audioAllowed; }, "Restore sharing while muted");
    require(!controller.status().audioRequested, "A sharing change must respect manual mute");
    controller.requestAudio(true);
    waitAudio();
    for (int interruption = 0; interruption < 2; ++interruption) {
        skipCapture = true;
        waitStopped();
        require(controller.status().audioRequested, "Keep playback requested across repeated capture gaps");
        waitAudio();
    }
    require(controller.status().adaptiveAudio && host.status().adaptiveAudio, "Negotiate adaptive sound");
    for (const auto quality : {audio::Quality::smooth, audio::Quality::high, audio::Quality::standard}) {
        controller.selectAudioQuality(quality);
        waitAudio();
        require(controller.status().audioQuality == quality && controller.status().audioPreference == quality
                && host.status().audioQuality == quality && !host.status().audioParity,
                "Reopen audio with fresh keys and the negotiated Opus profile");
    }
    for (auto* changed : {&changeInput, &changeOutput}) {
        const auto clock = controller.status().audioSync;
        *changed = true;
        waitFor(controller, host, [&] {
            return controller.status().audioActive && controller.status().audioSync != clock
                && host.status().audioActive;
        }, "Reopen capture and playback with fresh clock state after a device change");
        waitAudio();
        require(!controller.status().audioOffsetMs, "Discard old presentation history on a new stream");
        transferFrame();
    }
    changeOutput = true;
    waitFor(controller, host, [&] { return !controller.status().audioActive; }, "Enter device retry");
    host.setAudioSharing(false);
    waitFor(controller, host, [&] { return !controller.status().audioAllowed; }, "Revoke during device retry");
    require(!controller.status().audioRequested && !host.status().audioReservedBps, "No retry after revocation");
    controller.disconnect();
    const auto last = rendered.load();
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "Stop capture on disconnect");
    require(!host.status().audioReservedBps && rendered == last && !controller.status().audioActive, "No residual playback");
    require(!host.status().audioSharing, "Keep sharing disabled until the host restarts listening");
    host.setListening(false);
    require(!host.status().audioSharing, "No sharing without listening");
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Restart listening for the paired device");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitAudio();
    host.revoke(controller.deviceId());
    waitStopped();
    require(!controller.status().audioRequested, "Revocation ends playback");
    std::cout << "Audio TLS/UDP sessions: automatic playback, mute, legacy capability, pause, revoke, timeout, repeated recovery and disconnect passed.\n";
}

DeviceStats playThroughSession(std::span<const Frame> frames, const std::function<void()>& monitor)
{
    Devices devices;
    auto complete = std::make_shared<std::atomic<bool>>();
    auto playback = std::make_shared<std::promise<DeviceStats>>();
    auto result = playback->get_future();
    devices.capture = [complete, frames = std::vector<Frame>(frames.begin(), frames.end())]
                      (std::stop_token stop, const auto& consume) {
        const auto start = std::chrono::steady_clock::now();
        for (unsigned n = 0; !stop.stop_requested(); ++n) {
            std::this_thread::sleep_until(start + n * 5ms);
            if (stop.stop_requested()) break;
            consume(n < frames.size() ? frames[n] : Frame{n * 240});
            if (n == frames.size() + 30) *complete = true;
        }
        return DeviceStats{};
    };
    devices.render = [playback](std::stop_token stop, const auto& supply) {
        auto stats = audio::play(stop, supply);
        playback->set_value(stats);
        return stats;
    };
    Session controller(L"audio-device-c", {}, AuthorizationPolicy::explicitApproval, devices);
    Session host(L"audio-device-h", {}, AuthorizationPolicy::explicitApproval, devices);
    monitor();
    openDesktop(controller, host);
    waitFor(controller, host, [&] { return *complete && controller.status().audioActive; }, "Render received audio on WASAPI");
    controller.requestAudio(false);
    waitFor(controller, host, [&] { return !host.status().audioReservedBps; }, "Stop the test tone stream");
    require(result.wait_for(5s) == std::future_status::ready, "Finish the WASAPI measurement");
    return result.get();
}
}
