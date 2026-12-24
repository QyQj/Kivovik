module;
#include <d3d11.h>
#include <wrl/client.h>
#include <QCoreApplication>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkDesktopStartup(bool stalledHardware, std::optional<VideoSettings> refreshSettings)
{
    if (stalledHardware) qputenv("KIVOVIK_TEST_STALLED_HARDWARE", "1");
    SessionService host(L"startup-host");
    Session controller(L"startup-controller", {}, AuthorizationPolicy::automatic, std::nullopt);
    const auto port = freePort();
    host.call([&](Session& s) { require(s.setListening(true, port, ListenScope::loopback), "Listen on loopback"); });
    auto settings = refreshSettings.value_or(VideoSettings{.bitrate = 2'000'000, .localCursor = true});
    if (!refreshSettings && QCoreApplication::arguments().contains("--software-only"))
        settings.preference = EncoderPreference::software;
    HardwareDecoderCapabilities hardware;
    controller.awaitDisplayDevice();
    bool displayReady = false;
    Microsoft::WRL::ComPtr<ID3D11Device> displayDevice;
    const auto openDisplay = [&] {
        if (displayDevice) return;
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &displayDevice, nullptr, nullptr)), "Create the D3D11 display device for refresh");
    };
    const auto start = std::chrono::steady_clock::now();
    controller.connect({"127.0.0.1", port}, host.deviceId(), settings, !refreshSettings.has_value());
    std::vector<EncodedVideoFrame> frames;
    std::chrono::steady_clock::time_point refreshSent;
    bool paired = false;
    while (std::chrono::steady_clock::now() - start < 8s) {
        QCoreApplication::processEvents();
        controller.update();
        if (!paired && controller.status().state == SessionState::pairing && host.snapshot().status.state == SessionState::pairing) {
            controller.confirmPairing(true);
            host.call([](Session& s) { s.confirmPairing(true); });
            paired = true;
        }
        if (!displayReady && controller.status().state == SessionState::controlling) {
            require(controller.status().videoReceiveState == VideoReceiveState::inactive,
                    "Wait for the display device before opening the video channel");
            if (settings.preference != EncoderPreference::software) {
                openDisplay();
                hardware = availableHardwareVideoDecoders(displayDevice.Get());
            }
            controller.setDecoderCapabilities(availableVideoDecoders(), hardware);
            displayReady = true;
        }
        if (auto frame = controller.takeDesktopFrame(); frame && !frame->bytes.empty()) {
            if (frames.empty()) {
                const auto received = std::chrono::steady_clock::now();
                const auto image = VideoDecoder(displayDevice.Get()).decode(*frame);
                require(image && image->width == frame->width && image->height == frame->height,
                        "Decode the first desktop frame as soon as it arrives");
                const auto decoded = std::chrono::steady_clock::now();
                std::cout << frame->width << 'x' << frame->height << " first frame received in "
                          << std::chrono::duration_cast<std::chrono::milliseconds>(received - start).count()
                          << " ms, decoded in " << std::chrono::duration_cast<std::chrono::milliseconds>(decoded - start).count()
                          << " ms, encoder=" << (frame->encoder == VideoEncoder::hardware ? "hardware" : "software") << '\n';
                if (settings.chroma444) require(image->hardwareDecoded, "Decode the first 4:4:4 frame in hardware");
            }
            if (stalledHardware) {
                const auto& caps = controller.status().videoCapabilities;
                require(frame->encoder == VideoEncoder::software && caps && !caps->canUseDxgi && !caps->canUseWgc
                        && !caps->hardwareCodecs && !caps->chroma444Codecs() && !caps->canUseH264Roi && !caps->canUseHevcRoi,
                        "Use software capture without advertising GPU features when both backends time out");
            }
            if (refreshSettings) {
                if (settings.chroma444 && frames.empty()) {
                    const auto& caps = controller.status().videoCapabilities;
                    require(caps.has_value(), "Receive the negotiated capabilities before the first frame");
                    settings.selectChromaPath(*caps);
                    require(frame->chroma444 && frame->native444 == settings.native444,
                            "Negotiate the requested 4:4:4 path before capture");
                    controller.confirmVideoChroma(frame->codec, true, frame->native444);
                    const auto deadline = std::chrono::steady_clock::now() + 2s;
                    while (controller.status().videoSettingsPending && std::chrono::steady_clock::now() < deadline) {
                        QCoreApplication::processEvents();
                        controller.update();
                        std::this_thread::sleep_for(1ms);
                    }
                    require(controller.status().videoSettings == settings, "Commit the presented 4:4:4 mode");
                    std::cout << (frame->native444 ? "Native" : "Paired") << " 4:4:4 startup confirmed.\n";
                }
                const auto& active = controller.status().videoSettings;
                require(frame->codec == settings.codec && active.codec == settings.codec && active.roiEnabled == settings.roiEnabled && active.capture == (stalledHardware ? CaptureBackend::wgc : settings.capture)
                    && active.frameRate == settings.frameRate && frame->frameRate == settings.frameRate
                    && frame->encoder == (settings.preference == EncoderPreference::hardware ? VideoEncoder::hardware : VideoEncoder::software),
                    "Use the requested backend for the in-place refresh");
                if (frames.empty()) {
                    refreshSent = std::chrono::steady_clock::now();
                    controller.invalidateVideoDecoder();
                } else {
                    if (!settings.chroma444) require(!frame->streamStart, "Recover in the same stream");
                    // A prediction can already be queued when the controller requests a refresh.
                    if (!frame->keyFrame) continue;
                    const auto recoveryMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - refreshSent).count();
                    require(frame->chroma444 == settings.chroma444 && frame->native444 == settings.native444
                        && VideoDecoder(displayDevice.Get()).decode(*frame).has_value(),
                        "Decode the loopback recovery frame independently");
                    const char* backend = settings.codec == VideoCodec::av1
                        ? (frame->encoder == VideoEncoder::hardware ? "Hardware AV1" : "libaom")
                        : settings.codec == VideoCodec::hevc
                        ? (frame->encoder == VideoEncoder::hardware ? "Hardware HEVC" : "libx265")
                        : settings.roiEnabled ? "Native AMF with ROI"
                        : (frame->encoder == VideoEncoder::hardware ? "Hardware H.264" : "libx264");
                    std::cout << backend << " recovered frame " << frame->timing.number
                              << " after frame " << frames.front().timing.number << " in " << recoveryMs << " ms" << '\n';
                    frames.push_back(std::move(*frame));
                    break;
                }
            }
            if (frames.empty()) {
                require(frame->streamStart && frame->keyFrame, "Start with an independent full desktop");
                if (!refreshSettings) {
                    const auto& state = controller.status();
                    require(state.initialVideoNegotiated && state.videoSettingsMessage.empty() && state.videoCapabilities,
                            "Negotiate the default without a spurious manual fallback warning");
                    const auto& caps = *state.videoCapabilities;
                    const auto expected = defaultVideoCodec(caps, settings.preference);
                    require(frame->codec == expected && state.videoSettings.codec == expected
                        && (settings.preference != EncoderPreference::software || frame->encoder == VideoEncoder::software),
                        "Use the common hardware priority or software H.264 from frame one");
                    std::cout << "Hardware masks: encode=" << caps.hardwareCodecs << " decode=" << hardware.codecs
                              << " selected=" << (expected == VideoCodec::av1 ? "AV1"
                                    : expected == VideoCodec::hevc ? "HEVC" : "H.264") << '\n';
                }
            }
            frames.push_back(std::move(*frame));
            if (frames.size() == 3) break;
        }
        std::this_thread::sleep_for(1ms);
    }
    require(controller.status().videoReceiveState == VideoReceiveState::ready,
            "Report an established video channel while receiving desktop frames");
    require(frames.size() == (refreshSettings ? 2 : 3), "Receive the expected desktop frames before the startup deadline");
    const bool hardwareDecode = refreshSettings ? settings.preference == EncoderPreference::hardware
        : settings.preference != EncoderPreference::software && (hardware.codecs & codecBit(frames.front().codec));
    if (hardwareDecode) openDisplay();
    VideoDecoder decoder(displayDevice.Get());
    for (const auto& frame : frames) {
        const auto image = decoder.decode(frame);
        require(image && image->width == frame.width && image->height == frame.height,
                "Decode each received frame at the negotiated desktop size");
        require(hardwareDecode ? image->hardwareDecoded && image->d3d11RgbaTexture && !image->pixels : bool(image->pixels),
                "Keep output on the selected decode path across the refresh");
    }
    if (hardwareDecode && !settings.roiEnabled && (settings.chroma444 || settings.codec != VideoCodec::h264)) {
        auto next = settings;
        const auto switchTo = [&](VideoCodec codec, EncoderPreference preference, int fps, bool retry = false) {
            next.codec = codec;
            next.preference = preference;
            next.frameRate = fps;
            next.selectChromaPath(*controller.status().videoCapabilities);
            controller.requestVideoSettings(next, retry);
            require(controller.status().videoSettingsPending, "Send the requested video settings");
            const auto deadline = std::chrono::steady_clock::now() + 6s;
            const auto expected = preference == EncoderPreference::software ? VideoEncoder::software : VideoEncoder::hardware;
            bool decoded = false;
            while (std::chrono::steady_clock::now() < deadline) {
                QCoreApplication::processEvents();
                controller.update();
                if (auto frame = controller.takeDesktopFrame(); frame && frame->streamStart && frame->codec == codec
                    && frame->frameRate == fps && frame->encoder == expected) {
                    const auto image = decoder.decode(*frame);
                    require(frame->keyFrame && image && image->hardwareDecoded && frame->chroma444 == next.chroma444
                        && frame->native444 == next.native444
                        && image->d3d11RgbaTexture && !image->pixels,
                        "Start each new stream with a usable key frame on the existing D3D11 display device");
                    controller.confirmVideoChroma(frame->codec, frame->chroma444, frame->native444);
                    decoded = true;
                }
                if (decoded && !controller.status().videoSettingsPending && controller.status().videoSettings == next) return;
                std::this_thread::sleep_for(1ms);
            }
            throw std::runtime_error(std::format("Video switch failed: codec {}, mode {}, {} FPS, retry {}",
                int(codec), int(preference), fps, retry));
        };
        if (settings.chroma444) {
            const auto formats = controller.status().videoCapabilities->chroma444Codecs();
            for (auto codec : videoCodecs)
                if (codec != settings.codec && (formats & codecBit(codec))) switchTo(codec, EncoderPreference::hardware, 60);
            next.chroma444 = false;
            switchTo(settings.codec, EncoderPreference::automatic, 60);
            std::cout << "Loopback 4:4:4 codec changes and return to 4:2:0 passed.\n";
            controller.disconnect();
            return;
        }
        if (settings.codec == VideoCodec::av1) switchTo(VideoCodec::hevc, EncoderPreference::automatic, 60);
        switchTo(VideoCodec::h264, EncoderPreference::automatic, 90);
        switchTo(VideoCodec::h264, EncoderPreference::software, 90);
        switchTo(VideoCodec::h264, EncoderPreference::automatic, 90);
        switchTo(VideoCodec::h264, EncoderPreference::automatic, 90, true);
        switchTo(settings.codec, EncoderPreference::automatic, 120);
        switchTo(settings.codec, EncoderPreference::software, 60);
        switchTo(settings.codec, EncoderPreference::automatic, 60);
        switchTo(settings.codec, EncoderPreference::automatic, 60, true);
        std::cout << (settings.codec == VideoCodec::av1 ? "Loopback AV1/HEVC/AVC" : "Loopback HEVC/AVC")
                  << ", 60/90/120 FPS, software/hardware switching and hardware retry passed.\n";
    }
    if (settings.roiEnabled) {
        auto next = settings;
        const auto apply = [&] {
            controller.requestVideoSettings(next);
            require(controller.status().videoSettingsPending, "Accept the ROI session change");
            const auto deadline = std::chrono::steady_clock::now() + 5s;
            while (std::chrono::steady_clock::now() < deadline) {
                QCoreApplication::processEvents();
                controller.update();
                if (const auto frame = controller.takeDesktopFrame(); frame && !frame->bytes.empty()) {
                    require(frame->codec == settings.codec && frame->encoder == VideoEncoder::hardware,
                            "Keep the selected AMD hardware codec during a settings change");
                    if (frame->streamStart) {
                        // Reopening the capture pipeline recreates the encoder for either AMD codec.
                        require(frame->keyFrame && VideoDecoder(displayDevice.Get()).decode(*frame).has_value(),
                                "A new AMD stream must start with an independently decodable keyframe");
                    }
                    require(decoder.decode(*frame).has_value(), "Decode across a hot setting change");
                    if (controller.status().videoSettings == next && frame->localCursor == next.localCursor) return;
                }
                std::this_thread::sleep_for(1ms);
            }
            throw std::runtime_error("The AMD setting change did not produce a confirmed frame");
        };
        next.roiEnabled = false;
        apply();
        next.preference = EncoderPreference::automatic;
        apply();
        next.capture = CaptureBackend::wgc;
        apply();
        next.localCursor = false;
        apply();
        next.localCursor = true;
        apply();
        next.capture = CaptureBackend::dxgi;
        apply();
        next.localCursor = false;
        apply();
        next.localCursor = true;
        apply();
        next.preference = EncoderPreference::hardware;
        apply();
        next.bitrate = 1'500'000;
        apply();
        next.roiEnabled = true;
        apply();
        next.bitrate = settings.bitrate;
        apply();
        std::cout << "AMD ROI, cursor, preference, WGC, DXGI and bitrate switches decoded successfully.\n";
    }
    controller.disconnect();
    require(controller.status().videoReceiveState == VideoReceiveState::inactive, "Clear the video channel on disconnect");
}
}
