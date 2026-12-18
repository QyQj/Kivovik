module;
#include <windows.h>
#include <QCoreApplication>

module kivovik.tests;

import std;
import kivovik.session;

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
    checkLegacyVideoProtocol(host, port);
    require(host.trustedDevices().empty(), "Reject the version mismatch before pairing");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::pairing && host.status().state == SessionState::pairing;
    }, "Automatic authorization still requires device pairing");
    require(!host.needsDesktopFrame(), "Do not capture before pairing");
    controller.confirmPairing(true);
    host.confirmPairing(true);
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::controlling && host.status().state == SessionState::hosting;
    }, "Pairing grants remote control without a separate approval");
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
    if (supportsTimerPolicy) {
        const auto idle = readPolicy();
        require((idle.ControlMask & timer) && (idle.StateMask & timer), "Restore the previous timer policy after revocation");
        SetProcessInformation(process, ProcessPowerThrottling, &original, sizeof(original));
    }
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; },
            "An explicit revocation takes precedence over automatic authorization");
}

void checkChromaSession()
{
    Session controller(L"chroma-controller");
    Session host(L"chroma-host", {}, AuthorizationPolicy::explicitApproval);
    controller.setDecoderCapabilities(codecBit(VideoCodec::h264), {.chroma444 = true});
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Start an AVC444v2 test host");
    connectAndAuthorize(controller, host, port, true);
    waitFor(controller, host, [&] { return host.needsDesktopFrame(); }, "Open the AVC444v2 UDP connection");
    VideoCapabilities capabilities{{514, 290}};
    capabilities.hardwareCodecs = codecBit(VideoCodec::h264);
    capabilities.chroma444 = true;
    capabilities.canUseDxgi = true;
    capabilities.canUseAmfRoi = true;
    host.publishVideoCapabilities(capabilities);
    waitFor(controller, host, [&] {
        const auto caps = controller.status().videoCapabilities;
        return caps && caps->chroma444 && caps->canUseDxgi && caps->canUseAmfRoi;
    }, "Advertise AVC444v2 only with both endpoints participating");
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

    const auto original = controller.status().videoSettings;
    auto roi = original;
    roi.preference = EncoderPreference::hardware;
    roi.roiEnabled = true;
    capabilities.canUseAmfRoi = false;
    require(!supportedVideoSettings(capabilities, roi) && !selectVideoPreferences(roi, capabilities).roiEnabled,
            "Disable AMF ROI on hosts without support");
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
    settings.preference = EncoderPreference::hardware;
    request(settings);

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
    request(original);
    host.sendDesktopFrame({514, 290, {std::byte{1}}, true, VideoEncoder::hardware, true});
    require(!receive().chroma444, "Resume 4:2:0 on a new stream");
    controller.confirmVideoChroma(original.codec, false);
    waitFor(controller, host, [&] { return controller.status().videoSettings == original; }, "Confirm the return to 4:2:0");
}
}
