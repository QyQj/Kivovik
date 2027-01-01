module;
#include <windows.h>
#include <QCoreApplication>
#include <QSettings>

module kivovik.tests;

import std;
import kivovik.session;
import kivovik.settings;

extern "C" void checkLegacyVideoProtocol(kivovik::Session& host, std::uint16_t port);

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkDefaultAuthorization()
{
    const auto process = GetCurrentProcess();
    const auto readPolicy = [process] {
        PROCESS_POWER_THROTTLING_STATE policy{PROCESS_POWER_THROTTLING_CURRENT_VERSION};
        GetProcessInformation(process, ProcessPowerThrottling, &policy, sizeof(policy));
        return policy;
    };
    constexpr ULONG timer = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    auto original = readPolicy();
    auto ignored = original;
    ignored.ControlMask |= timer;
    ignored.StateMask |= timer;
    const bool supportsTimerPolicy = SetProcessInformation(process, ProcessPowerThrottling, &ignored, sizeof(ignored));

    Session controller(L"auto-controller");
    controller.setDecoderCapabilities(allVideoCodecs, {.codecs = codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc)});
    Session host(L"auto-host");
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Enable inbound connections for automatic authorization");
    host.setAudioSharing(false);
    checkLegacyVideoProtocol(host, port);
    require(host.trustedDevices().empty(), "Reject the version mismatch before pairing");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::pairing && host.status().state == SessionState::pairing;
    }, "Automatic authorization still requires device pairing");
    require(controller.status().peerId.empty() && host.status().peerId.empty(), "No active peer before authorization");
    require(!host.needsDesktopFrame(), "Do not capture before pairing");
    controller.confirmPairing(true);
    host.confirmPairing(true);
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::controlling && host.status().state == SessionState::hosting;
    }, "Pairing grants remote control without a separate approval");
    require(controller.status().peerId == host.deviceId() && host.status().peerId == controller.deviceId(),
            "Both roles expose the authenticated device identity");
    for (const auto invalid : {"", "/", "wrong", "peers/other"}) {
        host.forget(invalid);
        host.revoke(invalid);
    }
    const auto paired = host.trustedDevices();
    require(paired.size() == 1 && paired.front().id == controller.deviceId() && paired.front().allowsControl,
            "Invalid peer keys cannot alter existing pairings or permissions");
    require(controller.status().audioSupported && !controller.status().audioAllowed
            && !controller.status().audioRequested, "Automatic approval respects disabled host sharing");
    require(controller.startFiles({}), "Automatic control approval also enables file browsing");
    waitFor(controller, host, [&] { return !controller.fileProgress().busy(); }, "Read the authorized host's drives");
    require(controller.fileProgress().state == FileState::complete, "Automatic file browsing succeeds");
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Start the authorized video stream");
    host.publishVideoCapabilities({.hardwareCodecs = allVideoCodecs, .softwareCodecs = allVideoCodecs});
    require(host.requestedVideoSettings() && host.requestedVideoSettings()->codec == VideoCodec::hevc,
            "Choose HEVC before the first frame when the client only has software AV1");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] {
        const auto& view = controller.status();
        return view.initialVideoNegotiated && !view.videoSettingsPending && view.videoSettings.codec == VideoCodec::hevc;
    }, "Confirm hardware HEVC on both endpoints");
    require(controller.status().videoSettingsMessage.empty()
            && (controller.status().videoCapabilities->softwareCodecs & codecBit(VideoCodec::av1)),
            "Keep AV1 selectable without warning when HEVC wins by default");
    if (supportsTimerPolicy) {
        const auto active = readPolicy();
        require((active.ControlMask & timer) && !(active.StateMask & timer), "Honor timer requests while hosting");
    }
    host.sendDesktopFrame({});
    host.sendDesktopFrame({});
    std::this_thread::sleep_for(100ms);
    for (int i = 0; i < 2; ++i)
        waitFor(controller, host, [&] { return controller.takeDesktopFrame().has_value(); }, "Consume a delayed frame");
    require(host.needsDesktopFrame(), "UDP sender frees capacity without receiver acknowledgements");

    host.revoke(controller.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; }, "Revoke a default grant");
    require(controller.status().peerId.empty() && host.status().peerId.empty(), "Revocation clears the active peer");
    if (supportsTimerPolicy) {
        const auto idle = readPolicy();
        require((idle.ControlMask & timer) && (idle.StateMask & timer), "Restore the previous timer policy after revocation");
        SetProcessInformation(process, ProcessPowerThrottling, &original, sizeof(original));
    }
    auto profile = openDeviceProfile("auto-host");
    const auto name = "peers/" + QString::fromStdString(controller.deviceId()) + "/name";
    profile.setValue(name, "previous name");
    profile.sync();
    const auto saved = host.trustedDevices();
    require(saved.size() == 1 && saved.front().name == L"previous name", "Set an identifiable name in the test profile");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "An explicit revocation takes precedence over automatic authorization");
    const auto revoked = host.trustedDevices();
    require(revoked.size() == 1 && !revoked.front().allowsControl && revoked.front().name == L"previous name",
            "A denied peer cannot overwrite the saved name or permission");

    for (const bool forgetOnHost : {true, false}) {
        if (forgetOnHost) host.forget(controller.deviceId());
        else controller.forget(host.deviceId());
        controller.connect({"127.0.0.1", port}, host.deviceId());
        waitFor(controller, host, [&] {
            return controller.status().state == SessionState::pairing && host.status().state == SessionState::pairing;
        }, "Both endpoints display the code when only one side forgot the pairing");
        require(!host.status().pairingCode.empty() && host.status().pairingCode == controller.status().pairingCode,
                "Compare the same code before restoring a one-sided pairing");
        host.confirmPairing(true);
        controller.confirmPairing(true);
        waitFor(controller, host, [&] {
            return controller.status().state == SessionState::controlling && host.status().state == SessionState::hosting;
        }, "Restore a one-sided pairing with both approvals");
        controller.disconnect();
        waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "End the re-paired session");
    }
    controller.connect({"127.0.0.1", port}, host.deviceId());
    require(controller.status().state == SessionState::connecting, "Dial the selected paired device");
    controller.forget(host.deviceId());
    require(controller.status().state == SessionState::idle && controller.status().peerId.empty()
            && controller.trustedDevices().empty(), "Forgetting the target cancels the dial before TLS identifies it");
}

void checkChromaSession()
{
    Session controller(L"chroma-controller");
    Session host(L"chroma-host", {}, AuthorizationPolicy::explicitApproval);
    controller.setDecoderCapabilities(allVideoCodecs, {.paired444Codecs = allVideoCodecs, .native444Codecs = native444Formats});
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Start an AVC444v2 test host");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open the AVC444v2 UDP connection");
    VideoCapabilities capabilities{{514, 290}};
    capabilities.hardwareCodecs = allVideoCodecs;
    capabilities.paired444Codecs = allVideoCodecs;
    capabilities.native444Codecs = native444Formats;
    capabilities.canUseDxgi = true;
    capabilities.canUseH264Roi = true;
    capabilities.canUseHevcRoi = true;
    capabilities.canSelectEncodeSkipping = true;
    capabilities.canUseVirtualDisplay = true;
    host.publishVideoCapabilities(capabilities);
    waitFor(controller, host, [&] {
        const auto caps = controller.status().videoCapabilities;
        return caps && caps->paired444Codecs == allVideoCodecs && caps->native444Codecs == native444Formats && caps->canUseDxgi
            && caps->canUseH264Roi && caps->canUseHevcRoi;
    }, "Advertise paired 4:4:4 and both native codecs independently");
    const auto receive = [&] {
        std::optional<EncodedVideoFrame> frame;
        waitFor(controller, host, [&] { frame = controller.takeDesktopFrame(); return frame.has_value(); },
                "Receive a complete desktop video record");
        return *std::move(frame);
    };
    const auto request = [&](VideoSettings settings) {
        controller.requestVideoSettings(settings);
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Request a color mode change");
        host.resolveVideoSettings(true);
    };

    require(host.requestedVideoSettings() && host.requestedVideoSettings()->capture == CaptureBackend::dxgi,
            "Negotiate DXGI first when both capture backends are available");
    host.resolveVideoSettings(true);
    waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; }, "Settle startup capture");
    auto original = controller.status().videoSettings;
    original.capture = CaptureBackend::wgc;
    request(original);
    waitFor(controller, host, [&] { return controller.status().videoSettings == original; }, "Initialize WGC explicitly");
    auto ordered = original;
    ordered.allowEncodeSkipping = false;
    request(ordered);
    waitFor(controller, host, [&] { return controller.status().videoSettings == ordered; }, "Disable encoder replacement");
    request(original);
    waitFor(controller, host, [&] { return controller.status().videoSettings == original; }, "Re-enable encoder replacement");
    auto roi = original;
    roi.preference = EncoderPreference::hardware;
    roi.roiEnabled = true;
    capabilities.canUseH264Roi = false;
    require(!supportedVideoSettings(capabilities, roi) && !selectVideoPreferences(roi, capabilities).roiEnabled,
            "Disable AMF ROI on hosts without support");
    auto hevcRoi = roi;
    hevcRoi.codec = VideoCodec::hevc;
    require(supportedVideoSettings(capabilities, hevcRoi), "HEVC ROI is independent of AVC ROI");
    request(hevcRoi);
    waitFor(controller, host, [&] { return controller.status().videoSettings == hevcRoi; }, "Apply HEVC ROI");
    request(roi);
    waitFor(controller, host, [&] { return controller.status().videoSettings == roi; }, "Apply AMF ROI");
    auto dxgi = original;
    dxgi.capture = CaptureBackend::dxgi;
    controller.requestVideoSettings(dxgi);
    waitFor(controller, host, [&] { return host.requestedVideoSettings() == dxgi; }, "Negotiate DXGI desktop capture");
    host.resolveVideoSettings(false, "DXGI output unavailable");
    waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; }, "Resolve failed DXGI initialization");
    require(controller.status().videoSettings == roi, "Keep active ROI settings if DXGI fails");
    request(dxgi);
    waitFor(controller, host, [&] { return controller.status().videoSettings == dxgi; }, "Set the negotiated DXGI backend");
    request(original);
    waitFor(controller, host, [&] { return controller.status().videoSettings == original; }, "Switch back to WGC");
    auto settings = original;
    settings.chroma444 = true;
    settings.localCursor = true;
    controller.acquireInput();
    waitFor(controller, host, [&] { return controller.status().capture == CaptureState::captured; },
            "Capture before the host starts sending cursor shapes");
    settings.preference = EncoderPreference::hardware;
    request(settings);
    const auto cursorWait = std::chrono::steady_clock::now() + 80ms;
    waitFor(controller, host, [&] { return std::chrono::steady_clock::now() >= cursorWait; },
            "Process cursor messages before confirming a new color mode");
    require(controller.status().state == SessionState::controlling && controller.status().videoSettingsPending,
            "Cursor changes must not end the connection while presentation is pending");
    controller.releaseInput();

    EncodedVideoFrame pair{1538, 1026, {}, true, VideoEncoder::hardware, true};
    pair.chroma444 = true;
    for (const unsigned byte : {0, 0, 0, 1, 0, 0, 0, 2, 10, 20, 30}) pair.bytes.push_back(std::byte(byte));
    auto truncated = pair;
    truncated.bytes.pop_back();
    require(!truncated.chromaSubframes(), "Reject an incomplete auxiliary access unit");
    host.sendDesktopFrame(std::move(truncated));
    host.sendDesktopFrame(pair);
    const auto received = receive();
    const auto parts = received.chromaSubframes();
    require(received.chroma444 && received.streamStart && parts && (*parts)[0].size() == 1 && (*parts)[1].size() == 2
            && received.bytes == pair.bytes, "Transport a complete AVC444v2 pair after dropping a malformed record");
    require(controller.status().videoSettingsPending, "Wait until the controller presents a complete pair");
    controller.confirmVideoChroma(received.codec, true);
    waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; }, "Confirm the presented AVC444v2 mode");
    require(controller.status().videoSettings == settings, "Expose actual AVC444v2 settings after presentation");
    auto update = pair;
    update.keyFrame = update.streamStart = false;
    const auto words = ((pair.width + 15) / 16 * ((pair.height + 15) / 16) + 31) / 32;
    update.bytes.assign(8 + 8 * words + 1, std::byte{});
    update.bytes[0] = std::byte{0x80};
    update.bytes[3] = std::byte{1};
    update.bytes[8] = update.bytes.back() = std::byte{1};
    const auto mainUpdate = update;
    update.bytes[3] = update.bytes[8] = std::byte{};
    update.bytes[7] = update.bytes[8 + 4 * words] = std::byte{1};
    auto invalidation = mainUpdate;
    invalidation.bytes[8 + 4 * words] = std::byte{0x40};
    auto combined = invalidation;
    combined.bytes[7] = std::byte{1};
    combined.bytes.push_back(std::byte{9});
    const auto checkUpdates = [&](VideoCodec codec) {
        require(host.prepareCaptureRate(settings).regionalChroma, "Negotiate independent views for this codec");
        for (auto view : {mainUpdate, update, invalidation, combined}) {
            view.codec = codec;
            host.sendDesktopFrame(view);
            const auto delta = receive();
            require(delta.codec == codec && delta.bytes == view.bytes, "Transport separate main and auxiliary updates");
        }
    };
    checkUpdates(settings.codec);
    controller.setVideoPaused(true);
    waitFor(controller, host, [&] { return !host.needsDesktopFrame(); }, "Suspend paired video while minimized");
    controller.setVideoPaused(false);
    waitFor(controller, host, [&] {
        if (!host.needsDesktopFrame()) return false;
        const auto rate = host.prepareCaptureRate(settings);
        return rate.regionalChroma && rate.recovery && rate.recovery->requiresIdr();
    }, "Keep negotiated regions but require a full pair on restore");
    host.sendDesktopFrame(combined);
    host.sendDesktopFrame(pair);
    const auto restoredPair = receive();
    require(restoredPair.keyFrame && restoredPair.chroma444 && restoredPair.bytes == pair.bytes,
        "Do not expose a queued region before the restored pair");
    host.sendDesktopFrame(combined);
    require(receive().bytes == combined.bytes, "Accept compact regions again after the restored pair");
    auto malformed = update;
    malformed.keyFrame = true;
    require(!malformed.chromaSubframes(), "Never accept partial refreshes");
    malformed.keyFrame = false;
    malformed.bytes[8 + 8 * words - 1] = std::byte{0x80};
    require(!malformed.chromaSubframes(), "Reject out-of-bounds chroma tiles");
    malformed.bytes.resize(12);
    require(!malformed.chromaSubframes(), "Reject a truncated chroma map");
    auto predicted = pair;
    predicted.streamStart = predicted.keyFrame = false;
    controller.invalidateVideoDecoder();
    host.sendDesktopFrame(predicted);
    const auto until = std::chrono::steady_clock::now() + 350ms;
    waitFor(controller, host, [&] { return std::chrono::steady_clock::now() >= until; }, "Allow time for media feedback");
    require(host.takeVideoRefresh() && !controller.takeDesktopFrame(), "A missing decode reference requests an IDR");
    host.sendDesktopFrame(pair);
    const auto recovered = receive();
    require(recovered.chroma444 && recovered.keyFrame && recovered.width == pair.width && recovered.height == pair.height, "Recover both planes from the whole desktop");
    for (auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        const auto previous = settings.codec;
        settings.codec = codec;
        settings.native444 = true;
        request(settings);
        auto native = SoftwareVideoEncoder(256, 144, settings).encode(std::vector<std::uint32_t>(256 * 144, 0xff3070d0));
        require(native && native->keyFrame && native->native444, "Prepare a native 4:4:4 key frame");
        native->streamStart = true;
        native->encoder = VideoEncoder::hardware;
        host.sendDesktopFrame(*native);
        const auto single = receive();
        require(single.codec == codec && single.chroma444 && single.native444 && single.bytes == native->bytes
                && !single.chromaSubframes(), "Preserve native 4:4:4 as one access unit");
        controller.confirmVideoChroma(codec, true, true, L"Hardware failed");
        settings.native444 = false;
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; },
                "Retry paired 4:4:4 on native presentation failure");
        host.resolveVideoSettings(true);
        controller.confirmVideoChroma(codec, true, true);
        pair.codec = codec;
        host.sendDesktopFrame(pair);
        const auto decodedPair = receive();
        require(decodedPair.codec == codec && decodedPair.pairedChroma() && decodedPair.bytes == pair.bytes
                && decodedPair.chromaSubframes(), "Transport HEVC and AV1 pairs without changing the codec");
        controller.confirmVideoChroma(previous, true);
        require(controller.status().videoSettingsPending, "A stale presentation cannot confirm the new codec");
        controller.confirmVideoChroma(codec, true);
        waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Confirm paired 4:4:4");
        const auto remaining = codec == VideoCodec::hevc ? codecBit(VideoCodec::av1) : 0u;
        require(controller.status().videoCapabilities->native444Codecs == remaining,
                "A failed native presentation disables only its codec");
        checkUpdates(codec);
    }
    request(original);
    host.sendDesktopFrame({514, 290, {std::byte{1}}, true, VideoEncoder::hardware, true});
    require(!receive().chroma444, "Resume 4:2:0 on a new stream");
    controller.confirmVideoChroma(original.codec, false);
    waitFor(controller, host, [&] { return controller.status().videoSettings == original; }, "Confirm the return to 4:2:0");

    for (auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        const auto bit = codecBit(codec);
        settings.codec = codec;
        const auto reconnect = [&](bool nativeEncoder, bool nativeDecoder, bool automatic = false) {
            controller.disconnect();
            waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "End the prior session");
            controller.setDecoderCapabilities(allVideoCodecs, {.native444Codecs = nativeDecoder ? 0u : bit});
            controller.awaitDisplayDevice();
            auto preference = settings;
            if (automatic) preference.codec = VideoCodec::h264;
            controller.connect({"127.0.0.1", port}, host.deviceId(), preference, automatic);
            waitFor(controller, host, [&] { return controller.status().state == SessionState::controlling; },
                    "Establish control before the display adapter is known");
            require(!host.needsInitialCapabilities(), "Do not negotiate the old display adapter");
            controller.setDecoderCapabilities(allVideoCodecs,
                {.codecs = allVideoCodecs, .paired444Codecs = bit, .native444Codecs = nativeDecoder ? bit : 0u});
            waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Reconnect with a saved 4:4:4 preference");
            capabilities.native444Codecs = nativeEncoder ? bit : 0u;
            host.publishVideoCapabilities(capabilities);
            waitFor(controller, host, [&] { return controller.status().videoCapabilities.has_value(); }, "Negotiate codec support");
            const auto& caps = *controller.status().videoCapabilities;
            require(caps.native444Codecs == (nativeEncoder && nativeDecoder ? bit : 0u)
                    && caps.paired444Codecs == bit, "Intersect the two chroma paths separately");
            auto expected = settings;
            expected.native444 = nativeEncoder && nativeDecoder;
            require(host.requestedVideoSettings() == expected, "Select native 4:4:4 only for two capable endpoints");
            return expected;
        };
        for (const auto& [encode, decode] : {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
            const auto expected = reconnect(encode, decode);
            host.resolveVideoSettings(true);
            if (expected.native444)
                controller.setDecoderCapabilities(allVideoCodecs, {.paired444Codecs = bit});
            controller.confirmVideoChroma(settings.codec, true, expected.native444);
            waitFor(controller, host, [&] { return controller.status().videoSettings == expected; }, "Confirm the startup path");
            if (expected.native444) {
                waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; },
                        "Switch to paired pictures when a replacement display loses native decoding");
                host.resolveVideoSettings(true);
                controller.confirmVideoChroma(settings.codec, true);
                waitFor(controller, host, [&] { return controller.status().videoSettings == settings; },
                        "Present the stream on the replacement display");

                auto privateScreen = settings;
                privateScreen.display = {2560, 1440};
                privateScreen.virtualDisplay = VirtualDisplayMode{120000, 10, true, true};
                request(privateScreen);
                waitFor(controller, host, [&] { return controller.status().videoSettings == privateScreen; },
                        "Enable privacy on the paired stream");
                controller.setDecoderCapabilities(allVideoCodecs, {});
                waitFor(controller, host, [&] { return host.requestedVideoSettings().has_value(); },
                        "Renegotiate after losing 4:4:4 decoding");
                const auto fallback = *host.requestedVideoSettings();
                require(!fallback.chroma444 && fallback.display == privateScreen.display
                        && fallback.virtualDisplay == privateScreen.virtualDisplay,
                        "Decoder changes must not turn off privacy or change the virtual display");
                host.resolveVideoSettings(true);
                controller.confirmVideoChroma(fallback.codec, false);
                waitFor(controller, host, [&] { return controller.status().videoSettings == fallback; },
                        "Present the new format on the same private screen");
            }
        }
        reconnect(true, true, true);
        const auto trace = controller.status().traceId;
        host.resolveVideoSettings(true);
        controller.confirmVideoChroma(codec, true, true, L"Cannot present the native frame");
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Retry the auto-selected codec");
        host.resolveVideoSettings(true);
        controller.confirmVideoChroma(codec, true);
        waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Present paired pictures");

        auto resumed = capabilities;
        resumed.canUseWgc = resumed.canRenderLocalCursor = false;
        resumed.native444Codecs = 0;
        host.publishVideoCapabilities(resumed);
        auto expected = settings;
        expected.capture = CaptureBackend::dxgi;
        expected.localCursor = false;
        require(host.requestedVideoSettings() == expected, "Adapt capture and cursor on resume");
        host.resolveVideoSettings(true);
        waitFor(controller, host, [&] {
            return controller.status().state != SessionState::controlling || controller.status().videoSettings == expected;
        }, "Receive the resumed settings");
        require(controller.status().state == SessionState::controlling && controller.status().traceId == trace
                && controller.status().videoSettings == host.status().videoSettings,
                "Keep the automatic codec preference and the same session after a paired retry");

        resumed.canUseWgc = resumed.canRenderLocalCursor = true;
        host.publishVideoCapabilities(resumed);
        require(host.requestedVideoSettings() == settings, "Restore the preferred capture and cursor");
        host.resolveVideoSettings(true);
        waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Resume WGC on the same stream");

        resumed.hardwareCodecs &= ~bit;
        host.publishVideoCapabilities(resumed);
        const auto nextCodec = codec == VideoCodec::av1 ? VideoCodec::hevc : VideoCodec::av1;
        require(host.requestedVideoSettings() && host.requestedVideoSettings()->codec == nextCodec,
                "Automatic selection can still use the other hardware codec");
        host.resolveVideoSettings(true);
        waitFor(controller, host, [&] { return controller.status().videoSettingsPending; }, "Receive the new codec");
        controller.confirmVideoChroma(nextCodec, false);
        waitFor(controller, host, [&] { return controller.status().videoSettings.codec == nextCodec; }, "Present the new codec");
        require(controller.status().traceId == trace, "Changing codec must keep the same stream");

        reconnect(true, true);
        host.resolveVideoSettings(false, "Cannot encode the requested size");
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Retry after native encoder rejection");
        host.resolveVideoSettings(true);
        controller.confirmVideoChroma(settings.codec, true);
        waitFor(controller, host, [&] { return controller.status().videoSettings == settings; }, "Confirm the paired retry");

        reconnect(true, true);
        host.resolveVideoSettings(true);
        controller.confirmVideoChroma(settings.codec, true, true, L"Cannot present the native frame");
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == settings; }, "Offer a paired retry");
        host.resolveVideoSettings(false);
        waitFor(controller, host, [&] { return host.requestedVideoSettings() == original; }, "Restore the pre-switch stream");
        host.resolveVideoSettings(true);
        waitFor(controller, host, [&] { return !controller.status().videoSettingsPending; }, "Finish the failed switch");
        require(controller.status().videoSettings == original && !controller.status().videoSettingsMessage.empty(),
                "Keep both sides on the original format when neither 4:4:4 path works");
    }
}
}
