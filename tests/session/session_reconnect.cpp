module;
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkSessionReconnect()
{
    audio::Devices devices;
    devices.capture = [](std::stop_token token, const auto& consume) {
        for (unsigned n = 0; !token.stop_requested(); ++n) {
            consume(audio::Frame{n * 240});
            std::this_thread::sleep_for(5ms);
        }
        return audio::DeviceStats{};
    };
    devices.render = [](std::stop_token token, const auto& supply) {
        audio::Frame out;
        while (!token.stop_requested() && supply(out)) std::this_thread::sleep_for(5ms);
        return audio::DeviceStats{};
    };
    Session controller(L"reconnect-controller", {}, AuthorizationPolicy::automatic, devices);
    std::atomic<bool> keyHeld = false;
    std::atomic<int> locksAtFirstKey{-1};
    int lockMask = 0;
    Session host(L"reconnect-host", [&](InputEvent event) {
        if (event.kind == InputKind::lockKeys) lockMask = event.x;
        if (event.kind == InputKind::keyDown) {
            locksAtFirstKey = lockMask;
            keyHeld = true;
        }
        if (event.kind == InputKind::keyUp) keyHeld = false;
        return true;
    }, AuthorizationPolicy::explicitApproval, devices);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen on loopback for reconnect");

    // Hold one direction of TLS traffic at a time while leaving UDP media live.
    QTcpServer relay;
    require(relay.listen(QHostAddress::LocalHost, 0), "Listen for the control relay");
    const auto target = relay.serverPort();
    QTcpSocket upstream;
    bool hold = false, holdRequests = false;
    QTcpSocket* downstream = nullptr;
    QObject::connect(&relay, &QTcpServer::newConnection, &relay, [&] {
        downstream = relay.nextPendingConnection();
        relay.close();
        upstream.connectToHost(QHostAddress::LocalHost, port);
        QObject::connect(downstream, &QTcpSocket::readyRead, &upstream, [&] {
            if (!holdRequests) upstream.write(downstream->readAll());
        });
        QObject::connect(&upstream, &QTcpSocket::readyRead, downstream, [&] {
            if (!hold) downstream->write(upstream.readAll());
        });
        QObject::connect(downstream, &QTcpSocket::disconnected, &upstream, &QTcpSocket::abort);
    });
    connectAndAuthorize(controller, host, target, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open video before control timeout");
    host.publishVideoCapabilities({{640, 360}});
    waitFor(controller, host, [&] { return controller.status().videoCapabilities.has_value(); }, "Get settings");
    auto settings = controller.status().videoSettings;
    settings.frameRate = 90;
    settings.display = {640, 360};
    settings.bitrate = 18'000'000;
    controller.requestVideoSettings(settings);
    waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Request settings");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Apply settings");
    const auto previous = controller.status().traceId;
    controller.selectAudioQuality(audio::Quality::high);
    const auto waitForAudio = [&] {
        waitFor(controller, host, [&] {
            return controller.status().audioActive && host.status().audioActive
                && controller.status().audioQuality == audio::Quality::high;
        }, "Resume authorized audio at the preferred quality");
    };
    waitForAudio();
    holdRequests = true;
    waitFor(controller, host, [&] {
        return !host.status().audioReservedBps && !controller.status().audioActive;
    }, "Suspend audio when only the host stops receiving control messages");
    require(controller.status().audioRequested && controller.status().recovery == RecoveryStage::none,
            "A host-side control timeout must not mute the controller");
    holdRequests = false;
    upstream.write(downstream->readAll());
    waitForAudio();
    const auto oldSync = controller.status().audioSync;
    const auto clipboard = controller.status().clipboardSession;
    controller.chooseMode(MouseMode::game);
    capture(controller, host);
    controller.sendInput({InputKind::keyDown, 0x1e});
    waitFor(controller, host, [&] { return keyHeld.load(); }, "Hold a key before losing control");
    hold = true;
    waitFor(controller, host, [&] {
        return controller.status().recovery == RecoveryStage::waiting && !keyHeld;
    }, "Wait after three seconds and release held input");
    require(!controller.status().audioActive && controller.status().audioRequested,
            "Suspend playback but retain the request during recovery");
    require(controller.status().recoverySeconds >= 56 && !controller.startFiles({}),
            "Preserve the original timeout budget and prevent file access while waiting");
    require(!controller.sendClipboard(clipboard, {ClipboardFormat::text, "waiting"}),
            "Suspend clipboard transfer while waiting for control");
    hold = false;
    downstream->write(upstream.readAll());
    waitFor(controller, host, [&] {
        return controller.status().recovery == RecoveryStage::restoring;
    }, "Resume on the existing TLS connection");
    require(controller.status().traceId == previous, "Short interruption keeps the same session");
    controller.confirmRecoveryFrame(previous, {});
    controller.acquireInput();
    require(controller.status().recovery == RecoveryStage::restoring
            && controller.status().capture == CaptureState::released, "An old frame cannot restore input");

    SoftwareVideoEncoder encoder(640, 360);
    auto first = encoder.encode(std::vector<std::uint32_t>(640 * 360, 0xff225577));
    require(first && first->keyFrame, "Encode a complete recovery frame");
    const auto receive = [&] {
        host.sendDesktopFrame(*first);
        std::optional<EncodedVideoFrame> frame;
        waitFor(controller, host, [&] { frame = controller.takeDesktopFrame(); return frame.has_value(); },
                "Receive video over UDP while recovering");
        VideoDecoder decoder;
        require(decoder.decode(*frame).has_value(), "Decode the recovery frame");
        return frame->timing.receivedAt;
    };
    controller.confirmRecoveryFrame(previous, receive());
    require(controller.status().recovery == RecoveryStage::none, "Resume after presenting a fresh frame");
    waitForAudio();
    require(controller.status().audioSync != oldSync, "Replace the playback clock on resumption");

    hold = true;
    waitFor(controller, host, [&] { return controller.status().recovery == RecoveryStage::waiting; },
            "Detect a second control interruption");
    controller.confirmRecoveryFrame(previous, receive());
    require(controller.status().recovery == RecoveryStage::waiting, "Live UDP cannot mask a lost control connection");
    waitFor(controller, host, [&] {
        return controller.status().reconnectAttempts == 1 && host.status().state == SessionState::idle;
    }, "Close stale TLS and attempt a redial after ten seconds");
    waitFor(controller, host, [&] { return controller.status().reconnectAttempts == 2; },
            "Retry after a refused connection");
    require(controller.status().peerId == host.deviceId(), "Keep the paired target during a redial");
    host.setListening(false);
    require(host.setListening(true, target, ListenScope::loopback), "Restore the original endpoint without the relay");
    waitFor(controller, host, [&] {
        return controller.status().recovery == RecoveryStage::restoring && host.needsDesktopFrame();
    }, "Reconnect the pinned device without another approval");
    host.publishVideoCapabilities({{640, 360}});
    require(host.requestedVideoSettings() == settings, "Offer prior resolution, FPS and bitrate automatically");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Restore settings");
    const auto current = controller.status().traceId;
    require(!current.empty() && current != previous, "Use a fresh trace on reconnect");
    const auto received = receive();
    controller.confirmRecoveryFrame(previous, received);
    require(controller.status().recovery == RecoveryStage::restoring, "Ignore obsolete display callbacks");
    controller.setVideoPaused(true);
    waitFor(controller, host, [&] { return !host.needsDesktopFrame(); }, "Pause the reconnected host");
    require(controller.status().recoverySeconds > 55, "Healthy paused control releases the prior outage deadline");
    controller.confirmRecoveryFrame(current, received);
    require(controller.status().recovery == RecoveryStage::restoring, "A paused window cannot confirm a queued frame");
    controller.setVideoPaused(false);
    controller.confirmRecoveryFrame(current, received);
    require(controller.status().recovery == RecoveryStage::restoring, "Ignore frames received before the window resumed");
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Resume capture before submitting the new frame");
    require(!controller.status().audioActive, "Hold sound until fresh video is presented");
    controller.confirmRecoveryFrame(current, receive());
    waitForAudio();
    require(controller.status().clipboardSession != clipboard
            && !controller.sendClipboard(clipboard, {ClipboardFormat::text, "stale"})
            && !host.takeClipboard(), "A previous clipboard callback cannot cross a reconnect");
    capture(controller, host);
    require(controller.status().mode == MouseMode::game, "Restore the requested mouse mode");
    host.disconnect();
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "A deliberate host disconnect must stop recovery");
    require(controller.status().recovery == RecoveryStage::none && controller.status().peerId.empty(),
            "A deliberate disconnect clears the peer and stops retries");

    host.setListening(false);
    {
        Session interrupted(L"reconnect-host", {}, AuthorizationPolicy::automatic, devices);
        require(interrupted.setListening(true, target, ListenScope::loopback), "Restart the paired host");
        controller.connect({"127.0.0.1", target});
        waitFor(controller, interrupted, [&] { return interrupted.needsDesktopFrame(); },
                "Connect directly by address before an abrupt socket loss");
        require(controller.status().audioRequested, "A new connection to a paired host requests sound");
        controller.requestAudio(false);
    }
    waitFor(controller, host, [&] { return controller.status().recovery == RecoveryStage::grace; },
            "Keep the last frame on unexpected socket closure");
    waitFor(controller, host, [&] { return controller.status().recovery == RecoveryStage::waiting; },
            "Wait for the recovery grace period to end");
    require(host.setListening(true, target, ListenScope::loopback), "Restore the host while playback is disabled");
    waitFor(controller, host, [&] { return controller.status().recovery == RecoveryStage::restoring; },
            "Renegotiate the session while muted");
    require(controller.status().audioAllowed && !controller.status().audioRequested,
            "A new offer during recovery must not override manual mute");
    controller.disconnect();
    controller.retryConnection();
    controller.update();
    require(controller.status().state == SessionState::idle && controller.status().recovery == RecoveryStage::none,
            "Cancellation clears the plan and ignores stale retry actions");

    const auto startUpgrade = [&] {
        controller.connect({"127.0.0.1", target}, host.deviceId());
        waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Start a paired host before upgrade");
        require(!controller.prepareUpgrade(), "A controller upgrade cannot ask its peer to wait");
        capture(controller, host);
        controller.sendInput({InputKind::keyDown, 0x1e});
        waitFor(controller, host, [&] { return keyHeld.load(); }, "Hold a key while installing");
        const auto trace = controller.status().traceId;
        require(host.prepareUpgrade(), "Notify the paired controller before upgrading");
        require(!host.prepareUpgrade(), "Do not send a second notice after leaving the session");
        require(!keyHeld && !host.status().listenEnabled, "Stop accepting input and connections before setup");
        waitFor(controller, host, [&] { return controller.status().waitingForUpgrade; }, "See planned downtime");
        require(controller.status().recovery == RecoveryStage::waiting && controller.status().recoverySeconds > 290
                && !controller.startFiles({}) && !controller.status().audioActive, "Use a separate upgrade budget");
        return trace;
    };
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "Release cancelled session");
    const auto upgradeTrace = startUpgrade();
    require(host.setListening(true, target, ListenScope::loopback), "Resume listening after installation");
    waitFor(controller, host, [&] { return controller.status().recovery == RecoveryStage::restoring
        && host.needsDesktopFrame(); }, "Automatically reconnect after upgrade");
    require(!controller.status().waitingForUpgrade, "Clear the upgrade label after authentication");
    controller.confirmRecoveryFrame(upgradeTrace, std::chrono::steady_clock::now());
    require(controller.status().recovery == RecoveryStage::restoring, "Reject a frame from before upgrade");
    controller.confirmRecoveryFrame(controller.status().traceId, receive());
    require(controller.status().recovery == RecoveryStage::none, "Present the new host before taking input");
    capture(controller, host);
    require(controller.status().syncLockKeys && controller.status().keyboardRevision,
            "Renegotiate the lock-key state after upgrade");
    locksAtFirstKey = -1;
    controller.sendInput({InputKind::lockKeys, 3, 0, controller.status().keyboardRevision});
    controller.sendInput({InputKind::keyDown, 0x1e});
    waitFor(controller, host, [&] { return keyHeld.load(); }, "Type immediately after resynchronizing Caps and Num");
    require(locksAtFirstKey == 3, "Apply both toggles before the first letter on the new desktop");
    controller.disconnect();
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "Close restored session");
    host.setListening(false);
    {
        // Keep the controller's event loop active during the host's receipt window.
        SessionService installer(L"reconnect-host", {}, [](VideoSettings, VideoCaptureRate) -> std::optional<EncodedVideoFrame> {
            return {};
        });
        installer.call([&](Session& peer) {
            require(peer.setListening(true, target, ListenScope::loopback), "Open a background host for installation");
            peer.setAudioSharing(false);
        });
        controller.connect({"127.0.0.1", target}, installer.deviceId());
        waitFor(controller, host, [&] { return !installer.snapshot().status.traceId.empty(); }, "Start a background stream");
        installer.post([](Session& peer) { peer.prepareUpgrade(); });
        waitFor(controller, host, [&] { return controller.status().waitingForUpgrade; }, "Acknowledge planned shutdown");
        const auto stopped = installer.snapshot().status;
        require(stopped.state == SessionState::idle && !stopped.listenEnabled, "End the background session before setup");
    }
    controller.disconnect();
    controller.retryConnection();
    controller.update();
    require(controller.status().state == SessionState::idle && !controller.status().waitingForUpgrade
            && !controller.status().reconnectAttempts, "Closing during upgrade cancels all redials");

    const auto privacyInterruption = [&](bool confirmed, bool upgrading) {
        {
            Session interrupted(L"reconnect-host");
            const auto privatePort = freePort();
            require(interrupted.setListening(true, privatePort, ListenScope::loopback), "Listen for a private session");
            controller.connect({"127.0.0.1", privatePort}, interrupted.deviceId());
            waitFor(controller, interrupted, [&] { return interrupted.needsDesktopFrame(); }, "Open a paired session");
            interrupted.publishVideoCapabilities({.display = {640, 360}, .canUseVirtualDisplay = true});
            waitFor(controller, interrupted, [&] { return controller.status().videoCapabilities.has_value(); },
                    "Offer a virtual display before socket loss");
            auto privateScreen = settings;
            privateScreen.virtualDisplay = VirtualDisplayMode{60000, 8, false, true};
            controller.requestVideoSettings(privateScreen);
            waitFor(controller, interrupted, [&] { return interrupted.requestedVideoSettings() == privateScreen; },
                    "Start enabling privacy");
            if (confirmed) {
                interrupted.resolveVideoSettings(true);
                waitFor(controller, interrupted, [&] { return controller.status().videoSettings == privateScreen; },
                        "Confirm privacy before socket loss");
            }
            if (upgrading) require(interrupted.prepareUpgrade(), "Receive an upgrade during a private session");
        }
        waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
                "Do not redial the physical desktop when a private session drops");
        require(controller.status().recovery == RecoveryStage::none && !controller.status().reconnectAttempts
                && controller.status().message.find(L"隐私") != std::wstring::npos,
                "Report the interruption for both pending and confirmed privacy");
    };
    for (bool confirmed : {false, true}) {
        privacyInterruption(confirmed, false);
        privacyInterruption(confirmed, true);
    }

    require(host.setListening(true, target, ListenScope::loopback), "Reopen the paired listener");
    startUpgrade();
    {
        Session replacement(L"reconnect-host-other-device");
        require(replacement.setListening(true, target, ListenScope::loopback), "Simulate a different device on the old port");
        waitFor(controller, replacement, [&] { return controller.status().state == SessionState::idle; },
                "Reject identity changes during an upgrade");
        require(controller.status().recovery == RecoveryStage::none && !controller.status().waitingForUpgrade
                && controller.status().message.find(L"身份") != std::wstring::npos && !replacement.needsDesktopFrame(),
                "Never resume on a different device or offer pairing after an upgrade");
    }
    require(host.setListening(true, target, ListenScope::loopback), "Restore the original device");
    startUpgrade();
    host.revoke(controller.deviceId());
    require(host.setListening(true, target, ListenScope::loopback), "Restart after the control grant is revoked");
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "A revoked controller cannot resume or enter interactive pairing");
    require(controller.status().recovery == RecoveryStage::none && !controller.status().waitingForUpgrade
            && !host.needsDesktopFrame(), "Revocation cancels the retry plan before sharing starts");
}
}
