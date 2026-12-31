module;
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.worker_display;
import kivovik.desktop_exchange;
import kivovik.host_ipc;

namespace kivovik::tests {
namespace {
void checkDisplayHandoff()
{
    using enum sign_in::LayoutStep;
    sign_in::WorkerDisplay plan;
    require(plan.canCapture(false), "An ordinary desktop needs no virtual display");
    plan.step = apply;
    require(!plan.canCapture(true), "Do not capture during layout changes");
    plan.complete(apply, active);
    require(plan.canCapture(true) && !plan.canCapture(false), "A new desktop must validate the active output itself");
    plan.step = suspend;
    plan.complete(active, active);
    require(plan.step == suspend && !plan.canCapture(true), "An old check cannot resume capture during a mode change");
    plan.complete(suspend, suspended);
    require(!plan.canCapture(true), "Keep capture suspended while the broker updates the same device");
    plan.step = reconfigure;
    require(!plan.canCapture(true), "Block capture while a new virtual layout is being applied");
    plan.complete(reconfigure, suspended);
    require(!plan.canCapture(true), "Releasing detached screens must finish before capturing a changed layout");
    plan.step = resume;
    require(!plan.canCapture(true), "Check the remaining screens after device removal");
    plan.complete(resume, active);
    require(plan.canCapture(true) && !plan.canCapture(false), "Only a verified desktop may resume capture");
    plan.step = restore;
    plan.complete(apply, active);
    plan.complete(reconfigure, suspended);
    plan.complete(resume, active);
    require(plan.recovering() && !plan.canCapture(true), "A late mode change cannot undo a pending restore");
    plan.complete(restore, reverted);
    require(!plan.canCapture(true), "Wait for device removal before accepting physical frames");
    plan.step = verify;
    require(plan.recovering(), "A successor may verify the saved layout after device removal");
    plan.complete(verify, verified);
    plan.shutdown = true;
    plan.step = idle;
    require(!plan.canCapture(true), "Disconnect does not resume sharing on the physical display");
}
}

void checkLockedDesktop()
{
    checkDisplayHandoff();
    const auto unlockedAt = std::chrono::steady_clock::now();
    host::Reply frame{.accepted = 1, .payloadSize = 1, .keyFrame = 1, .hasTiming = true};
    frame.timing.acquired = unlockedAt - 1ms;
    frame.timing.accumulatedFrames = 1;
    require(!host::currentUserFrame(frame, unlockedAt, true), "Discard a queued lock-screen image");
    frame.timing.acquired = unlockedAt;
    frame.timing.accumulatedFrames = 0;
    require(!host::currentUserFrame(frame, unlockedAt, true), "Scaling a retained texture is not an unlock image");
    frame.timing.accumulatedFrames = 1;
    frame.timing.reused = true;
    require(!host::currentUserFrame(frame, unlockedAt, true) && host::currentUserFrame(frame, unlockedAt, false),
            "Permit repeated frames only after a new desktop image");
    frame.timing.reused = false;
    require(host::currentUserFrame(frame, unlockedAt, true), "Start input on the first new independent image");
    frame.keyFrame = 0;
    require(!host::currentUserFrame(frame, unlockedAt, true), "Do not resume input on a dependent frame");
    frame.keyFrame = 1;
    frame.hasTiming = false;
    require(!host::currentUserFrame(frame, unlockedAt, true), "Do not refresh the previous compatibility texture");
    frame.newImage = frame.picked = true;
    require(!host::currentUserFrame(frame, unlockedAt, true), "A pointer alone cannot promote the desktop");
    frame.pickup.accumulatedFrames = 1;
    frame.pickup.pickedAt = unlockedAt - 1ms;
    require(!host::currentUserFrame(frame, unlockedAt, true), "Reject a pre-unlock compatibility capture");
    frame.pickup.pickedAt = unlockedAt;
    require(host::currentUserFrame(frame, unlockedAt, true), "Accept a fresh compatibility capture");
    using enum host::DesktopTarget;
    require(host::canResumeUserDesktop(host::Desktop::user, user, true, false)
        && !host::canResumeUserDesktop(host::Desktop::signIn, user, true, false)
        && !host::canResumeUserDesktop(host::Desktop::user, wallpaper, true, false)
        && !host::canResumeUserDesktop(host::Desktop::user, winlogon, true, false)
        && !host::canResumeUserDesktop(host::Desktop::user, user, false, false)
        && !host::canResumeUserDesktop(host::Desktop::user, user, true, true),
        "Only the verified owner's active desktop may resume a live sign-in worker");
    require(host::signInInputReady(wallpaper, wallpaper, wallpaper, wallpaper)
        && host::signInInputReady(winlogon, winlogon, winlogon, winlogon), "Route each verified sign-in desktop");
    require(!host::signInInputReady(winlogon, wallpaper, winlogon, winlogon)
        && !host::signInInputReady(winlogon, winlogon, winlogon, none)
        && !host::signInInputReady(wallpaper, wallpaper, winlogon, wallpaper)
        && !host::signInInputReady(user, user, user, user)
        && !host::signInInputReady(none, none, none, none), "Reject stale and unverified sign-in input");
    bool locked = true;
    Session host(L"locked-host", [](InputEvent) { return true; }, AuthorizationPolicy::explicitApproval);
    Session controller(L"locked-controller");
    const auto port = freePort();
    host.setSignInInput({}, [&] { return locked; });
    require(host.setListening(true, port, ListenScope::loopback), "Listen on loopback for desktop transitions");
    host.setAudioSharing(false);
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "Reject a new device before pairing on a locked desktop");
    require(host.trustedDevices().empty() && !host.needsDesktopFrame(), "Lock cannot grant desktop access");

    locked = false;
    connectAndAuthorize(controller, host, port, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Start the authorized desktop");
    constexpr ScreenId secondary{42, 0, 1};
    host.publishVideoCapabilities({.display = {1920, 1080}, .canUseVirtualDisplay = true,
        .screens = {{{42, 0, 0}, {1920, 1080}, 60000, true}, {secondary, {1920, 1080}, 60000, false}}});
    waitFor(controller, host, [&] { return controller.status().videoCapabilities.has_value(); }, "Receive display modes");
    capture(controller, host);
    require(controller.status().syncLockKeys && host.status().syncLockKeys, "Sync locks on the user desktop");
    controller.requestVideoEncryption(false);
    waitFor(controller, host, [&] { return !controller.status().videoEncrypted && !host.status().videoEncrypted; },
            "The unlocked desktop may select plain video");
    QTemporaryDir scratch(QDir::current().filePath("kivovik-lock-files-XXXXXX"));
    require(scratch.isValid() && QDir(scratch.path()).mkdir("receive"), "Create a private transfer directory");
    QFile upload(scratch.filePath("before-lock.bin"));
    const QByteArray content(256 * 1024, 'A');
    require(upload.open(QIODevice::NewOnly | QIODevice::WriteOnly) && upload.write(content) == content.size(),
            "Prepare an upload before locking");
    upload.close();
    const QDir receive(scratch.filePath("receive"));
    require(controller.startFiles({FileOperation::upload, receive.absolutePath().toStdWString(), {},
                                   {upload.fileName().toStdWString()}, 1}), "Start an authorized upload");
    waitFor(controller, host, [&] { return host.fileProgress().done > 0; }, "Receive part of the upload");
    locked = true;
    waitFor(controller, host, [&] {
        return controller.status().signInDesktop && controller.status().capture == CaptureState::released;
    }, "Publish the lock state and release input from the previous desktop");
    waitFor(controller, host, [&] { return !controller.fileProgress().busy() && !host.fileProgress().busy(); },
            "Cancel the transfer on both sides when locking");
    require(controller.fileProgress().state == FileState::cancelled && host.fileProgress().state == FileState::cancelled
            && receive.entryList(QDir::Files | QDir::Hidden).empty(), "Leave no partial file on the login desktop");
    require(controller.status().videoEncrypted && host.status().videoEncrypted,
            "Locking switches the sender back to encryption before any login frame");
    require(!controller.status().directFiles && !host.status().directFiles
            && !controller.status().fileDragAvailable && !host.status().fileDragAvailable
            && controller.status().message.find(L"同步剪贴板") == std::wstring::npos
            && host.status().message.find(L"传输文件") == std::wstring::npos, "Only report available sign-in features");
    controller.requestVideoEncryption(false);
    require(!controller.status().videoSettingsPending, "Never transmit the login screen in plaintext");
    host.reportSignInError("No console");
    waitFor(controller, host, [&] { return controller.status().signInError == L"No console"; }, "Report login failure");
    require(!controller.startFiles({}) && !controller.sendClipboard(controller.status().clipboardSession,
            {ClipboardFormat::text, "locked"}) && !host.sendClipboard(host.status().clipboardSession,
            {ClipboardFormat::text, "locked"}), "Suspend file and clipboard traffic on both endpoints");
    controller.requestVideoSettings({.capture = CaptureBackend::wgc, .screen = secondary});
    require(controller.status().videoSettingsPending, "Submit a stale secondary tab selection during lock");
    waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; },
            "Reject secondary capture on a locked desktop");
    require(!host.requestedVideoSettings() && controller.status().videoSettings.screen == ScreenId{}
            && !controller.status().videoSettingsMessage.empty(), "Only the verified primary may show the lock screen");
    controller.requestVideoSettings({.display = {2026, 1140}, .capture = CaptureBackend::wgc, .virtualDisplay = VirtualDisplayMode{}});
    waitFor(controller, host, [&] {
        return host.requestedVideoSettings() && host.requestedVideoSettings()->virtualDisplay;
    }, "Allow a virtual display request on the login desktop");
    host.resolveVideoSettings(false, "No local console");
    waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; },
            "Reject unsupported monitor changes without closing the stream");
    require(!controller.status().videoSettings.virtualDisplay
            && controller.status().videoSettingsMessage.find(L"No local console") != std::wstring::npos,
            "Do not claim a virtual output after Windows rejected the layout");
    auto replacement = controller.status().videoSettings;
    replacement.outputs[0] = {{2560, 1440}, {120000}, {42, 0, 0}};
    replacement.selectScreen(ScreenId::virtualScreen(0));
    controller.requestVideoSettings(replacement);
    waitFor(controller, host, [&] { return host.requestedVideoSettings() == replacement; },
            "Allow the virtual replacement of the verified primary");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return controller.status().videoSettings == replacement; },
            "Confirm the primary replacement before refreshing the login desktop");
    host.publishVideoCapabilities({.display = replacement.display, .resolutions = {replacement.display},
        .canUseVirtualDisplay = true, .signInOnly = true,
        .screens = {{secondary, {1920, 1080}, 60000, false}}});
    waitFor(controller, host, [&] { return controller.status().videoCapabilities->signInOnly; },
            "Refresh capabilities with the physical primary disabled");
    const auto& retained = *controller.status().videoCapabilities;
    require(retained.screens.size() == 2 && retained.screens.front().id == replacement.outputs[0].replaces
            && retained.display == DisplayResolution{1920, 1080} && retained.resolutions.empty(),
            "Restoring the physical primary must use its identity and modes, not those of its replacement");
    controller.disconnect();
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "End the locked session");

    controller.setDecoderCapabilities(allVideoCodecs);
    controller.connect({"127.0.0.1", port}, host.deviceId(), {.codec = VideoCodec::hevc, .frameRate = 45});
    waitFor(controller, host, [&] { return host.needsDesktopFrame() && controller.status().signInDesktop; },
            "A previously authorized device can reconnect while locked");
    capture(controller, host);
    require(!controller.status().syncLockKeys && !host.status().syncLockKeys,
            "Use key edges on the login desktop even if the backend supports lock targets");
    const auto trace = controller.status().traceId;
    host.publishVideoCapabilities({.display = {1920, 1080}, .softwareCodecs = allVideoCodecs,
                                   .canRenderLocalCursor = false, .canSelectVideoEncryption = false,
                                   .canUseDxgi = true, .canUseVirtualDisplay = true, .signInOnly = true, .canUseWgc = false});
    waitFor(controller, host, [&] {
        const auto& caps = controller.status().videoCapabilities;
        return caps && caps->signInOnly && caps->canSelectFrameRate && controller.status().videoSettingsPending;
    }, "Use normal video negotiation on the Windows login screen");
    require(host.requestedVideoSettings() && host.requestedVideoSettings()->frameRate == 45
            && host.requestedVideoSettings()->codec == VideoCodec::hevc, "Apply codec and frame rate before sign-in");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return controller.status().videoSettings.frameRate == 45; },
            "Confirm video settings while locked");
    const VideoSettings initialScreen{.bitrate = 8'000'000, .display = {2026, 1140}, .codec = VideoCodec::av1,
                                      .frameRate = 72, .virtualDisplay = VirtualDisplayMode{73'500, 10, true, true}};
    controller.requestVideoSettings(initialScreen);
    waitFor(controller, host, [&] { return host.requestedVideoSettings().has_value(); },
            "Change the frame rate without leaving the login screen");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return controller.status().videoSettings == initialScreen; },
            "Confirm the negotiated codec and privacy output on the login desktop");
    auto privateScreen = initialScreen;
    privateScreen.display = {2560, 1440};
    privateScreen.virtualDisplay = VirtualDisplayMode{59'940, 8, false, true};
    for (const bool accepted : {false, true}) {
        controller.requestVideoSettings(privateScreen);
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == privateScreen; },
                "Submit a replacement mode without restoring physical screens");
        require(controller.status().videoSettings == initialScreen && host.status().videoSettings == initialScreen,
                "Keep sharing the confirmed private mode until the replacement is verified");
        host.resolveVideoSettings(accepted);
        waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; }, "Resolve the live mode change");
        const auto& expected = accepted ? privateScreen : initialScreen;
        require(controller.status().videoSettings == expected && host.status().videoSettings == expected,
                "Only an accepted change replaces the original private mode");
    }
    host.reportSignInError("Waiting");
    waitFor(controller, host, [&] { return !controller.status().signInError.empty(); }, "Track a new login attempt");
    locked = false;
    waitFor(controller, host, [&] {
        return !controller.status().signInDesktop && controller.status().signInError.empty();
    }, "Clear sign-in errors after unlocking");
    host.publishVideoCapabilities({.display = privateScreen.display, .softwareCodecs = allVideoCodecs,
                                   .canUseDxgi = true, .canUseVirtualDisplay = true});
    waitFor(controller, host, [&] {
        const auto& caps = controller.status().videoCapabilities;
        return caps && !caps->signInOnly && caps->canUseVirtualDisplay && caps->canSelectVideoEncryption;
    }, "Refresh physical display capabilities on the same session");
    require(controller.status().traceId == trace && !host.requestedVideoSettings()
        && !controller.status().videoSettingsPending && controller.status().videoSettings == privateScreen
        && host.status().videoSettings == privateScreen, "Retain the existing privacy output and codec across sign-in");
    auto interrupted = privateScreen;
    interrupted.localCursor = true;
    interrupted.virtualDisplay->privacy = false;
    controller.requestVideoSettings(interrupted);
    waitFor(controller, host, [&] { return host.requestedVideoSettings() == interrupted; },
            "Start a private display change before the capture desktop switches");
    locked = true;
    waitFor(controller, host, [&] { return controller.status().signInDesktop; }, "Lock the same session a second time");
    host.publishVideoCapabilities({.display = privateScreen.display, .softwareCodecs = allVideoCodecs,
                                   .canRenderLocalCursor = false, .canSelectVideoEncryption = false,
                                   .canUseDxgi = true, .canUseVirtualDisplay = true, .signInOnly = true, .canUseWgc = false});
    waitFor(controller, host, [&] { return controller.status().videoCapabilities->signInOnly; },
            "Refresh the available modes on every lock");
    require(!controller.status().videoCapabilities->canSelectVideoEncryption
            && controller.status().videoSettings == privateScreen && !host.requestedVideoSettings()
            && host.status().videoSettings == privateScreen && !controller.status().videoSettingsPending,
            "Reject the unsupported cursor change and retain the confirmed private mode on both endpoints");
    locked = false;
    waitFor(controller, host, [&] { return !controller.status().signInDesktop; }, "Unlock the same session a second time");
    host.publishVideoCapabilities({.display = privateScreen.display, .resolutions = {{2048, 1120}},
                                   .softwareCodecs = allVideoCodecs, .canUseDxgi = true, .canUseVirtualDisplay = true});
    waitFor(controller, host, [&] {
        const auto& caps = *controller.status().videoCapabilities;
        return !caps.signInOnly && std::ranges::contains(caps.resolutions, DisplayResolution{2048, 1120});
    }, "Refresh changed display modes on every unlock");
    require(controller.status().traceId == trace && !controller.status().videoSettingsPending
            && controller.status().videoSettings == privateScreen, "Refreshing modes must not recreate the virtual screen");
    require(controller.status().directFiles && host.status().directFiles
            && controller.status().fileDragAvailable && host.status().fileDragAvailable,
            "Restore file sharing when the user desktop resumes");
    require(controller.sendClipboard(controller.status().clipboardSession, {ClipboardFormat::text, "ready"}),
            "Resume clipboard synchronization");
    waitFor(controller, host, [&] {
        const auto item = host.takeClipboard();
        return item && item->bytes == "ready";
    }, "Only deliver clipboard data sent after unlock");
    auto wgc = privateScreen;
    wgc.capture = CaptureBackend::wgc;
    controller.requestVideoSettings(wgc);
    const auto confirmSource = [&](const VideoSettings& settings) {
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Select the available source");
        host.resolveVideoSettings(true);
        waitFor(controller, host, [&] {
            return !controller.status().videoSettingsPending && controller.status().videoSettings == settings;
        }, "Acknowledge the source on the original session");
        require(controller.status().traceId == trace && host.status().videoSettings == settings,
                "A tray or desktop transition must preserve the stream and private display");
    };
    confirmSource(wgc);
    auto offer = *host.status().videoCapabilities;
    offer.canUseWgc = false;
    host.publishVideoCapabilities(offer);
    confirmSource(privateScreen);
    offer.canUseWgc = true;
    host.publishVideoCapabilities(offer);
    confirmSource(wgc);
    locked = true;
    waitFor(controller, host, [&] { return controller.status().signInDesktop; }, "Lock during WGC capture");
    offer.signInOnly = true;
    offer.canUseWgc = false;
    host.publishVideoCapabilities(offer);
    confirmSource(privateScreen);
    locked = false;
    waitFor(controller, host, [&] { return !controller.status().signInDesktop; }, "Unlock before the tray is ready");
    offer.signInOnly = false;
    host.publishVideoCapabilities(offer);
    waitFor(controller, host, [&] { return !controller.status().videoCapabilities->signInOnly; }, "Resume on DXGI");
    require(!host.requestedVideoSettings(), "Do not wait for a cold tray");
    offer.canUseWgc = true;
    host.publishVideoCapabilities(offer);
    confirmSource(wgc);
    host.revoke(controller.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; }, "Revoke permission");
    locked = true;
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "A revoked pairing cannot control the Windows login desktop");
}
}
