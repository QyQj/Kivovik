module;
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.pointer_mode;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkSessionLifecycle()
{
    std::vector<InputEvent> applied;
    std::vector<InputEvent> reverseApplied;
    std::mutex inputMutex;
    const auto record = [&](std::vector<InputEvent>& events, InputEvent event) {
        const std::scoped_lock lock(inputMutex);
        events.push_back(event);
        return true;
    };
    const auto inputSnapshot = [&](const std::vector<InputEvent>& events) {
        const std::scoped_lock lock(inputMutex);
        return events;
    };
    const auto lastAppliedIs = [&](std::size_t count, InputKind kind) {
        const std::scoped_lock lock(inputMutex);
        return applied.size() == count && applied.back().kind == kind;
    };
    Session a(L"test-a", [&](InputEvent event) { return record(reverseApplied, event); },
              AuthorizationPolicy::explicitApproval);
    Session b(L"test-b", [&](InputEvent event) { return record(applied, event); },
              AuthorizationPolicy::explicitApproval);
    require(a.deviceId() != b.deviceId(), "Each device has an independent certificate");
    const auto portB = freePort();
    require(b.setListening(true, portB, ListenScope::loopback), "B enables inbound control");
    b.setAudioSharing(false);
    a.connect({"127.0.0.1", portB}, a.deviceId());
    waitFor(a, b, [&] { return a.status().state == SessionState::idle && b.status().state == SessionState::idle; },
            "Reject a discovered identity that does not match the TLS certificate");
    require(a.trustedDevices().empty() && b.trustedDevices().empty(), "An identity mismatch creates no trust");
    connectAndAuthorize(a, b, portB, true);
    require(!a.trustedDevices().front().allowsControl && b.trustedDevices().front().allowsControl,
            "Pairing and inbound grants are stored independently");

    constexpr int width = 2566;
    constexpr int height = 1440;
    std::vector<std::uint32_t> pixels(width * height, 0xffc02040);
    SoftwareVideoEncoder encoder(width, height);
    VideoDecoder decoder;
    auto first = encoder.encode(pixels);
    require(first && first->keyFrame && !first->bytes.empty() && first->encodeTimeUs > 0,
            "Output a measured 1440p keyframe");
    std::array<int, 32> nalCounts{};
    for (std::size_t offset = 2; offset + 1 < first->bytes.size(); ++offset) {
        if (first->bytes[offset - 2] == std::byte{} && first->bytes[offset - 1] == std::byte{}
            && first->bytes[offset] == std::byte{1})
            ++nalCounts[std::to_integer<unsigned>(first->bytes[offset + 1]) & 31];
    }
    require(nalCounts[7] == 1 && nalCounts[8] == 1, "Send exactly one H.264 sequence and picture parameter set");
    std::ranges::fill(pixels, 0xff2070c0);
    auto second = encoder.encode(pixels);
    require(second && !second->bytes.empty(), "Encode a second desktop frame");

    const auto appendFiller = [](EncodedVideoFrame& frame, bool longStartCode) {
        constexpr std::array start{std::byte{0}, std::byte{0}, std::byte{0}, std::byte{1}, std::byte{12}};
        const auto prefix = std::span(start).subspan(longStartCode ? 0 : 1);
        frame.bytes.insert(frame.bytes.end(), prefix.begin(), prefix.end());
        frame.bytes.insert(frame.bytes.end(), 5'000, std::byte{0xff});
        frame.bytes.push_back(std::byte{0x80});
    };
    appendFiller(*first, true);
    appendFiller(*second, false);
    appendFiller(*second, true);
    EncodedVideoFrame av1;
    av1.codec = VideoCodec::av1;
    av1.bytes = {std::byte{0x32}, std::byte{1}, std::byte{0x80}, std::byte{0x7a}, std::byte{2}, std::byte{}, std::byte{}};
    require(av1.bytesWithoutFiller().size() == 3, "Drop the trailing AV1 padding OBU without changing the coded frame");
    av1.bytes.pop_back();
    require(av1.bytesWithoutFiller().size() == av1.bytes.size(), "Preserve AV1 samples with an incomplete OBU");
    checkDisplayTextures(*first, *second);

    waitFor(a, b, [&] { return b.needsDesktopFrame(); }, "Start video before acquiring input");
    require(!a.needsDesktopFrame(), "Controller cannot send desktop frames");
    first->timing.host.emplace().sourceGapMs = 110;
    const auto encodeFinish = std::chrono::steady_clock::now();
    first->encodeTiming = VideoEncodeTiming{encodeFinish - 4ms, encodeFinish - 1ms, encodeFinish};
    b.sendDesktopFrame(*first);
    b.sendDesktopFrame(*second);
    // Delay dispatch on one endpoint at a time, then let the ordinary event loop drain the datagrams.
    const auto sendAfter = std::chrono::steady_clock::now() + 120ms;
    while (std::chrono::steady_clock::now() < sendAfter) {
        QCoreApplication::processEvents();
        a.update();
        std::this_thread::sleep_for(2ms);
    }
    const auto readAfter = std::chrono::steady_clock::now() + 120ms;
    while (std::chrono::steady_clock::now() < readAfter) {
        b.update();
        std::this_thread::sleep_for(2ms);
    }
    const auto pausedUntil = std::chrono::steady_clock::now() + 5200ms;
    waitFor(a, b, [&] {
        require(a.status().state == SessionState::controlling && b.status().state == SessionState::hosting,
                "Pausing video consumption must not disconnect the session");
        return std::chrono::steady_clock::now() >= pausedUntil;
    }, "Keep the TLS session alive while the minimized view stops consuming frames");
    std::optional<EncodedVideoFrame> received;
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive the first H.264 frame");
    require(a.status().traceId == b.status().traceId && !a.status().traceId.empty()
            && received->timing.host && received->timing.number == 1, "Correlate the first frame on both sides");
    require(received->width == width && received->height == height && received->keyFrame && received->bytes == first->bytes
         && received->encodeTimeUs == first->encodeTimeUs, "Preserve H.264 access unit, dimensions and encode time");
    const auto red = decoder.decode(*received);
    require(red && red->width == width && red->height == height && red->decodeTimeUs > 0
            && (red->pixels[0] & 0x00ff0000) > 0x00a00000
            && (red->pixels[width * height - 1] & 0x00ff0000) > 0x00a00000, "Decode the padded 1440p H.264 frame immediately, including its row tail");
    const auto decodingUntil = std::chrono::steady_clock::now() + 40ms;
    waitFor(a, b, [&] {
        require(b.needsDesktopFrame(), "UDP sending is independent of decoder acknowledgements");
        return std::chrono::steady_clock::now() >= decodingUntil;
    }, "Keep received reference frames available while decoding");
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive the second H.264 frame");
    require(received->bytes == second->bytes, "Deliver H.264 access units in reference order");
    const auto blue = decoder.decode(*received);
    require(blue && (blue->pixels[0] & 0xff) > 0xa0 && (blue->pixels[width * height - 1] & 0xff) > 0xa0,
            "Decode the next H.264 frame immediately with consecutive filler NALs");

    waitFor(a, b, [&] { return b.needsDesktopFrame(); }, "UDP sender has capacity for the next frame");
    b.publishVideoCapabilities({{width, height}});
    waitFor(a, b, [&] { return a.status().videoCapabilities.has_value(); }, "Advertise video transport options");
    require(a.status().videoEncrypted && b.status().videoEncrypted, "Start each session with encrypted video");
    const auto switchVideo = [&](bool encrypted) {
        a.requestVideoEncryption(encrypted);
        waitFor(a, b, [&] {
            return !a.status().videoSettingsPending && a.status().videoEncrypted == encrypted
                && b.status().videoEncrypted == encrypted;
        }, "Switch only the video payload transport");
    };
    switchVideo(false);
    b.sendDesktopFrame(*first);
    switchVideo(true);
    b.sendDesktopFrame(*second);
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive the clear video frame");
    require(received->timing.host && received->timing.number == 3, "Read timing metadata for a clear frame");
    require(received->bytes == first->bytes, "Preserve the full clear payload across a switch to encrypted UDP");
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive the encrypted video frame");
    require(received->bytes == second->bytes, "Keep encrypted and clear frames in send order");
    waitFor(a, b, [&] { return b.needsDesktopFrame(); }, "Drain paced packets across video modes");
    b.sendDesktopFrame({});
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive capture interruption");
    require(received->bytes.empty() && !decoder.decode(*received), "An empty frame resets video decoding");
    std::optional<EncodedVideoFrame> nextKey;
    for (int i = 0; i <= defaultDesktopFrameRate; ++i) {
        const auto frame = encoder.encode(pixels);
        require(!frame || !frame->keyFrame, "Avoid the one-second periodic IDR on a steady picture");
    }
    SoftwareVideoEncoder restarted(width, height);
    nextKey = restarted.encode(pixels);
    require(nextKey && nextKey->keyFrame && decoder.decode(*nextKey), "Rebuild starts an independent stream");
    b.sendDesktopFrame(*first);
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Restart the decode chain after interruption");
    require(received->keyFrame, "Restart with an independent picture");
    EncodedVideoFrame predicted = *second;
    predicted.keyFrame = predicted.streamStart = false;
    for (int i = 0; i < 5; ++i) {
        waitFor(a, b, [&] { return b.needsDesktopFrame(); }, "Pace five unconsumed predictive frames");
        b.sendDesktopFrame(predicted);
    }
    for (int i = 0; i < 5; ++i) {
        waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); },
                "Drain predictive frames in decode order");
        require(received->bytes == predicted.bytes, "Preserve queued P frames under decode backpressure");
    }
    b.sendDesktopFrame(*nextKey);
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Recover on the full keyframe");
    require(received->keyFrame && decoder.decode(*received), "Decode the independent recovery picture");
    require(!b.takeVideoRefresh(), "The queued recovery keyframe satisfies duplicate requests");

    waitFor(a, b, [&] { return b.readyForDesktopCapture(1ms); }, "Drain the sender before the larger prediction");
    auto slowerPrediction = predicted;
    slowerPrediction.bytes.resize(28'000);
    b.sendDesktopFrame(slowerPrediction);
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Keep a prediction that fits a slower frame period");
    require(!received->keyFrame && received->bytes == slowerPrediction.bytes && !b.takeVideoRefresh(),
            "Keep the larger prediction and its reference chain");
    waitFor(a, b, [&] { return b.readyForDesktopCapture(1ms); }, "Resume capture when the extra send time elapses");

    const auto lastGoodFrame = received->timing.number;
    nextKey->bytes.resize(maxDesktopFrameBytes + 1);
    b.sendDesktopFrame(*nextKey);
    require(b.status().state == SessionState::hosting && b.takeVideoRefresh(),
            "Reject a keyframe above the session limit without closing the connection");
    b.sendDesktopFrame(predicted);
    b.sendDesktopFrame(*first);
    waitFor(a, b, [&] { received = a.takeDesktopFrame(); return received.has_value(); }, "Receive a compliant keyframe");
    // The oversized key is rejected before numbering. The dependent prediction consumes
    // a reference number even though the sender rejects it while waiting for an IDR.
    require(received->keyFrame && received->bytes == first->bytes && received->timing.number == lastGoodFrame + 2,
            "Skip the rejected prediction and deliver the independent picture at its reference number");
    require(!b.takeVideoRefresh(), "The independent picture satisfies the oversized-frame recovery request");

    a.setVideoPaused(true);
    waitFor(a, b, [&] { return !b.needsDesktopFrame(); }, "Pause capture while the remote view is minimized");
    a.setVideoPaused(false);
    waitFor(a, b, [&] { return b.needsDesktopFrame() && b.takeVideoRefresh(); }, "Resume capture at a new keyframe");

    b.setSignInInput([&](InputEvent event, MouseInjection& result) -> std::optional<bool> {
        if (event.kind == InputKind::absoluteMove || event.kind == InputKind::relativeMove || event.kind == InputKind::rawTurn) {
            const bool turn = event.kind == InputKind::rawTurn;
            const bool skipped = turn && event.x < 0;
            result = {std::chrono::steady_clock::now(), 0, event.x, event.y, event.kind, 1, skipped ? 0u : 1u,
                      skipped, turn && !skipped ? InputBackend::umdf : InputBackend::windows};
        } else if (event.kind == InputKind::keyDown) {
            result.backend = InputBackend::windows;
        } else return std::nullopt;
        return record(applied, event);
    }, {});
    a.chooseMode(MouseMode::desktop);
    capture(a, b);
    require(a.status().mouseBackend == InputBackend::unknown, "Wait for a movement before showing a backend");
    require(a.status().syncLockKeys && b.status().syncLockKeys && a.status().keyboardRevision
            && a.status().keyboardRevision == b.status().keyboardRevision,
            "Negotiate lock states for this capture");
    a.sendInput({InputKind::lockKeys, 0, 0, a.status().keyboardRevision + 1});
    a.sendInput({InputKind::keyDown, 0x3a, 0, a.status().keyboardRevision + 1});
    a.sendInput({InputKind::absoluteMove, 32000, 40000});
    a.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::right)});
    waitFor(a, b, [&] { return inputSnapshot(applied).size() == 2; }, "Replay absolute position followed by button press");
    waitFor(a, b, [&] { return a.status().mouseBackend == InputBackend::windows; },
            "Report the desktop movement submitted with SendInput");
    a.chooseMode(MouseMode::game);
    waitFor(a, b, [&] { return a.status().mode == MouseMode::game; }, "Controller applies host mode generation");
    require(a.status().mouseBackend == InputBackend::unknown, "Clear the previous mode's movement backend");
    a.sendInput({InputKind::relativeMove, 20, -3});
    a.sendInput({InputKind::relativeMove, -20, 3});
    a.sendInput({InputKind::buttonUp, std::to_underlying(MouseButton::right)});
    a.sendInput({InputKind::buttonUp, std::to_underlying(MouseButton::right)});
    a.sendInput({InputKind::keyDown, 0x1e});
    waitFor(a, b, [&] { return inputSnapshot(applied).size() == 6; }, "Replay ordered movement and suppress duplicate release");
    waitFor(a, b, [&] { return a.status().mouseBackend == InputBackend::umdf; },
            "Preserve the successful virtual mouse turn across a skipped turn and a keyboard input");
    auto mouse = inputSnapshot(applied);
    std::erase_if(mouse, [](InputEvent event) { return event.kind == InputKind::keyDown; });
    require(mouse.size() == 5 && mouse[2].kind == InputKind::rawTurn && mouse[2].x == 20 && mouse[2].y == -3
            && mouse[3].kind == InputKind::rawTurn && mouse[3].x == -20 && mouse[3].y == 3
            && mouse[4].kind == InputKind::buttonUp, "Preserve mouse report order across mode changes");
    a.sendInput({InputKind::relativeMove, 12, 2});
    waitFor(a, b, [&] { return a.status().mouseBackend == InputBackend::windows; },
            "Refresh the movement backend without changing game mode");
    a.releaseInput();
    waitFor(a, b, [&] { return a.status().capture == CaptureState::released; }, "Host acknowledges local release");
    require(!a.status().syncLockKeys && !b.status().syncLockKeys && !a.status().keyboardRevision
            && !b.status().keyboardRevision, "Clear lock state support on both endpoints");
    require(a.status().mouseBackend == InputBackend::unknown, "Release clears the reported mouse backend");
    require(lastAppliedIs(8, InputKind::keyUp), "Release held key on pause");

    capture(a, b);
    a.sendInput({InputKind::keyDown, 0x1e});
    waitFor(a, b, [&] { return inputSnapshot(applied).size() == 9; }, "Second capture accepts new input");
    waitFor(a, b, [&] { return b.needsDesktopFrame(); }, "Drain the video sender before revoking access");
    switchVideo(false);
    require(a.status().mouseBackend == InputBackend::unknown, "Keyboard input cannot establish a mouse backend");
    b.revoke(a.deviceId());
    require(lastAppliedIs(10, InputKind::keyUp), "Revocation releases pressed keys");
    waitFor(a, b, [&] { return a.status().state == SessionState::idle; }, "Revocation closes the controller session");

    require(!b.needsDesktopFrame() && !a.takeDesktopFrame(), "Revocation clears desktop state");
    QSettings legacy(QSettings::IniFormat, QSettings::UserScope, "Kivovik", "test-a");
    legacy.setValue("peers/" + QString::fromStdString(b.deviceId()) + "/allow", true);
    legacy.sync();

    const auto portA = freePort();
    require(a.setListening(true, portA, ListenScope::loopback), "A enables inbound control");
    a.setAudioSharing(false);
    b.connect({"127.0.0.1", portA}, a.deviceId());
    waitFor(b, a, [&] { return a.status().state == SessionState::authorizing; }, "Legacy keyboard and mouse grant cannot authorize desktop sharing");
    a.authorize(false);
    waitFor(b, a, [&] { return b.status().state == SessionState::idle; }, "Reject reverse control");
    require(!a.trustedDevices().front().allowsControl, "A refusal does not persist a grant");
    connectAndAuthorize(b, a, portA, false);
    require(a.status().videoEncrypted && b.status().videoEncrypted, "Restore encrypted UDP on a new session after clear video");
    capture(b, a);
    b.sendInput({InputKind::wheel, 120});
    waitFor(b, a, [&] { return inputSnapshot(reverseApplied).size() == 1; }, "Deliver input in the independently approved reverse direction");
    const auto reverse = inputSnapshot(reverseApplied);
    require(reverse.front().kind == InputKind::wheel && reverse.front().x == 120,
            "Preserve the scroll value in the reverse direction");
    b.disconnect();
    b.disconnect();
    waitFor(b, a, [&] { return a.status().state == SessionState::idle; }, "Disconnect reverse session");
    require(a.status().message == L"对端已结束会话。" && a.status().listenEnabled,
            "A controller ending a session preserves the host listener");

    connectAndAuthorize(a, b, portB, false);
    capture(a, b);
    a.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::left)});
    waitFor(a, b, [&] { return inputSnapshot(applied).size() == 11; }, "Deliver held button before idle");
    const auto idleUntil = std::chrono::steady_clock::now() + 3300ms;
    const auto sessionId = a.status().traceId;
    waitFor(a, b, [&] { return std::chrono::steady_clock::now() >= idleUntil; }, "Keep capture through input silence");
    require(inputSnapshot(applied).size() == 11 && a.status().capture == CaptureState::captured && a.status().traceId == sessionId,
            "Keep the held button without input traffic");
    a.sendInput({InputKind::wheel, 120});
    waitFor(a, b, [&] { return lastAppliedIs(12, InputKind::wheel); },
            "Deliver first input after idle without recapturing");
    a.disconnect();
    waitFor(a, b, [&] { return b.status().state == SessionState::idle; }, "Disconnect releases an idle capture");
    require(lastAppliedIs(13, InputKind::buttonUp), "Release held button on TLS disconnect");

    a.connect({"127.0.0.1", portB}, b.deviceId());
    waitFor(a, b, [&] { return a.status().state == SessionState::controlling; },
            "Reconnect a pinned, already authorized device");
    capture(a, b);
    a.sendInput({InputKind::keyDown, 0x20});
    waitFor(a, b, [&] { return inputSnapshot(applied).size() == 14; }, "Deliver a key before host disables listening");
    require(b.sendClipboard(b.status().clipboardSession, {ClipboardFormat::text, std::string(maxClipboardTextBytes, 'x')}),
            "Queue a clipboard item larger than the control write window");
    require(b.setListening(false), "Host disables inbound control");
    require(lastAppliedIs(15, InputKind::keyUp)
            && b.status().state == SessionState::idle, "Disabling inbound control closes session and releases keys");

    waitFor(a, b, [&] { return a.status().state == SessionState::idle; }, "Observe the deliberate listener stop");
    require(a.status().message == L"对端已结束会话。" && a.status().recovery == RecoveryStage::none && !a.takeClipboard(),
            "Finish after a complete clipboard block and discard the partial item without reconnecting");

    {
        SessionService exiting(L"test-b", {}, [](VideoSettings, VideoCaptureRate) -> std::optional<EncodedVideoFrame> {
            return {};
        });
        exiting.call([&](Session& host) {
            require(host.setListening(true, portB, ListenScope::loopback), "Restart the paired background host");
            host.setAudioSharing(false);
        });
        a.connect({"127.0.0.1", portB}, exiting.deviceId());
        waitFor(a, b, [&] { return a.status().state == SessionState::controlling; }, "Connect before host shutdown");
    }
    waitFor(a, b, [&] { return a.status().state == SessionState::idle; }, "Receive the background host exit");
    require(a.status().message == L"对端已结束会话。" && a.status().recovery == RecoveryStage::none,
            "The final record reaches the controller even when the host session thread exits immediately");

    Session reloaded(L"test-b");
    require(reloaded.deviceId() == b.deviceId()
            && reloaded.trustedDevices().front().allowsControl, "Reload protected identity and inbound grant");
}

void checkInputRejection()
{
    static_assert(PointerModeDetector::initial(MouseMode::automatic, false) == MouseMode::desktop);
    static_assert(PointerModeDetector::initial(MouseMode::game, false) == MouseMode::game);
    static_assert(PointerModeDetector::initial(MouseMode::game, true) == MouseMode::desktop);

    std::vector<InputKind> submitted;
    std::promise<void> dragEnded, turnApplied, rawApplied, afterLock;
    Session controller(L"rejection-controller");
    Session host(L"rejection-host", [&](InputEvent event) {
        submitted.push_back(event.kind);
        if (event.kind == InputKind::buttonUp && submitted.size() == 7) dragEnded.set_value();
        if (event.kind == InputKind::cursorDelta) turnApplied.set_value();
        if (event.kind == InputKind::rawTurn && event.x == 24 && event.y == -8)
            rawApplied.set_value();
        return event.kind != InputKind::relativeMove;
    }, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen for playback-rejection regression");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    controller.chooseMode(MouseMode::game);
    capture(controller, host);
    controller.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::left)});
    controller.sendInput({InputKind::relativeMove, 20, 1});
    waitFor(controller, host, [&] {
        return controller.status().capture == CaptureState::released && !controller.status().inputMessage.empty();
    }, "Release after Windows rejects game mouse playback");
    require(submitted == std::vector{InputKind::buttonDown, InputKind::relativeMove, InputKind::buttonUp},
            "Release held buttons after rejected playback");
    require(host.status().state == SessionState::hosting && controller.status().state == SessionState::controlling,
            "Keep video and the authenticated session after playback rejection");
    controller.chooseMode(MouseMode::desktop);
    capture(controller, host);
    require(controller.status().inputMessage.empty(), "Clear the rejection notice on successful reacquisition");
    require(controller.status().mode == MouseMode::desktop, "Reacquire in desktop mode");
    controller.sendInput({InputKind::absoluteMove, 100, 200});
    controller.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::left)});
    controller.sendInput({InputKind::absoluteMove, 300, 400});
    controller.sendInput({InputKind::buttonUp, std::to_underlying(MouseButton::left)});
    require(dragEnded.get_future().wait_for(std::chrono::seconds(1)) == std::future_status::ready,
            "Deliver the desktop drag without servicing the session loop");
    controller.releaseInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::released; },
            "Close the desktop input worker");
    require(submitted.size() == 7 && submitted[3] == InputKind::absoluteMove && submitted[4] == InputKind::buttonDown
            && submitted[5] == InputKind::absoluteMove && submitted[6] == InputKind::buttonUp,
            "Keep each mouse position before its button on a fresh capture");

    controller.chooseMode(MouseMode::game);
    controller.acquireInput(GameTurnMode::controllerCurve);
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::captured; },
            "Acquire with cursor-based right turns");
    require(controller.status().cursorTurnAvailable
            && controller.status().mode == MouseMode::game,
            "Confirm cursor playback support and game mode");
    controller.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::right)});
    controller.sendInput({InputKind::relativeMove, 27, -9});
    require(turnApplied.get_future().wait_for(1s) == std::future_status::ready, "Negotiate cursor playback over TLS");
    controller.releaseInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::released; },
            "Release the right button on capture loss");
    require(submitted.size() == 10 && submitted[7] == InputKind::buttonDown
            && submitted[8] == InputKind::cursorDelta && submitted[9] == InputKind::buttonUp,
            "Deliver exactly one cursor turn before releasing the held button");

    controller.acquireInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::captured; },
            "Reacquire with raw right turns by default");
    require(controller.status().rawTurnAvailable, "Confirm plain relative playback support");
    controller.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::right)});
    controller.sendInput({InputKind::relativeMove, 24, -8});
    require(rawApplied.get_future().wait_for(1s) == std::future_status::ready,
            "Deliver raw counts without timing or cursor conversion");
    controller.releaseInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::released; },
            "Release raw input");
    require(submitted.size() == 13 && submitted[10] == InputKind::buttonDown
            && submitted[11] == InputKind::rawTurn && submitted[12] == InputKind::buttonUp,
            "Deliver one raw movement between the right button edges");

    host.setSignInInput([&](InputEvent event, MouseInjection& result) -> std::optional<bool> {
        if (event.kind == InputKind::keyDown) afterLock.set_value();
        if (event.kind != InputKind::lockKeys) return std::nullopt;
        result.skipped = event.x == 1;
        return result.skipped;
    }, {});
    capture(controller, host);
    controller.sendInput({InputKind::lockKeys, 1});
    controller.sendInput({InputKind::keyDown, 0x1e});
    require(afterLock.get_future().wait_for(1s) == std::future_status::ready,
            "An unconfirmed lock toggle does not block the next key");
    controller.sendInput({InputKind::lockKeys, 2});
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::released; },
            "Reject a failed lock write and release the grant");
    require(submitted.back() == InputKind::keyUp, "Release the key held across a lock write failure");
}
}
