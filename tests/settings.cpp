module;
#include <QFileInfo>
#include <QSettings>

module kivovik.tests;

import std;
import kivovik.settings;
import kivovik.session;
import kivovik.video_preferences;
import kivovik.screen_tabs;

namespace kivovik::tests {

namespace {
void checkScreenTabs(QSettings& ini)
{
    SessionStatus view;
    auto& caps = view.videoCapabilities.emplace();
    caps.canUseDxgi = caps.canUseVirtualDisplay = true;
    const ScreenId primary{1, 0, 0}, second{1, 0, 1};
    caps.screens = {{primary, {1920, 1080}, 60'000, true}, {second, {1920, 1080}, 144'000, false}};
    auto& settings = view.videoSettings;
    auto rows = ScreenTabs(view).rows();
    require(rows.size() == 2 && rows[0].toMap()["current"].toBool(), "Default to the physical primary");
    settings.display = {1280, 720};
    const auto selected = ScreenTabs(view).select(2, -1);
    writeVideoPreferences(ini, settings, selected, VideoPreferenceChange::settings);
    require(!ini.contains("video/resolution") && selected.screen == second && selected.display == DisplayResolution{},
        "Switch monitors without changing the saved resolution");
    settings = selected;
    settings = ScreenTabs(view).replace();
    require(settings.virtualDisplay && settings.outputs[0].replaces == second && settings.virtualDisplay->refreshMilliHz == 144'000
            && supportedVideoSettings(caps, settings), "Replace only the selected monitor");
    rows = ScreenTabs(view).rows();
    require(rows.size() == 2 && rows[1].toMap()["current"].toBool() && rows[1].toMap()["slot"].toInt() == 0,
            "Keep the replacement in its physical tab");
    view.signInDesktop = true;
    require(!ScreenTabs(view).canConfigureVirtual() && ScreenTabs(view).select(1, -1) == settings
            && ScreenTabs(view).configure({2560, 1440}, {120'000}, true) == settings,
            "Do not route sign-in changes to a secondary output");
    view.signInDesktop = false;
    settings = ScreenTabs(view).configure({2560, 1440}, {120'000}, true);
    require(settings.screen.slot() == 1 && settings.outputs[0].replaces == second
            && ScreenTabs(view).rows().size() == 3, "Add an independent virtual screen");
    settings = ScreenTabs(view).select(2, 0);
    settings = ScreenTabs(view).configure({3840, 2160}, {144'000, 10, true}, false);
    require(settings.outputs[0].replaces == second && settings.outputs[0].mode.hdr
            && settings.outputs[1].size == DisplayResolution{2560, 1440}, "Edit just the selected output");
    settings = ScreenTabs(view).remove();
    require(settings.screen == second && !settings.virtualDisplay && settings.outputs[1].enabled()
            && !ScreenTabs(view).canChangeResolution(), "Restore one physical monitor while keeping another output");
    settings = ScreenTabs(view).select(1, -1);
    settings = ScreenTabs(view).replace();
    settings = ScreenTabs(view).select(0, 1);
    settings = ScreenTabs(view).remove();
    require(settings.screen.slot() == 0 && settings.outputs[0].replaces == primary
            && supportedVideoSettings(caps, settings), "Return to the replacement when the physical primary is disabled");
    view.signInDesktop = true;
    require(ScreenTabs(view).canConfigureVirtual(), "Allow the single virtual primary to be edited on sign-in");
    view.signInDesktop = false;
    settings = ScreenTabs(view).configure({1921, 1080}, {60'000}, false);
    settings = ScreenTabs(view).configure({2560, 1440}, {60'000}, true);
    caps.hardwareCodecs = codecBit(settings.codec);
    settings.preference = EncoderPreference::hardware;
    require(videoOptionsFor(view)["removeNeedsSoftware"].toBool() && !supportedVideoSettings(caps, ScreenTabs(view).remove()),
            "Warn before removing the extension when the primary needs software encoding");
    settings.preference = EncoderPreference::software;
    require(!ScreenTabs(view).removeNeedsSoftware() && supportedVideoSettings(caps, ScreenTabs(view).remove()),
            "Allow returning to the odd-sized primary with software encoding");
}

void checkVideoPreferences(QSettings& ini)
{
    constexpr auto h264 = codecBit(VideoCodec::h264);
    constexpr auto hevc = codecBit(VideoCodec::hevc);
    constexpr auto av1 = codecBit(VideoCodec::av1);
    VideoCapabilities caps;
    caps.hardwareCodecs = caps.softwareCodecs = allVideoCodecs;
    caps.hardwareDecoders = allVideoCodecs;
    caps.canUseDxgi = true;
    caps.paired444Codecs = h264;
    caps.canUseH264Roi = true;
    const auto load = [&] {
        const auto p = readVideoPreferences(ini);
        return selectVideoPreferences(p.settings, caps, p.automaticCodec);
    };
    const auto automatic = load();
    require(VideoSettings{}.capture == CaptureBackend::dxgi && automatic.capture == CaptureBackend::dxgi,
            "Prefer DXGI for new connections");
    require(automatic.allowEncodeSkipping, "Keep the low-latency encoder default");
    auto ordered = automatic;
    ordered.allowEncodeSkipping = false;
    writeVideoPreferences(ini, automatic, ordered, VideoPreferenceChange::settings);
    require(load().allowEncodeSkipping && !supportedVideoSettings(caps, ordered),
        "An older host cannot confirm ordered encoding");
    caps.canSelectEncodeSkipping = true;
    require(!load().allowEncodeSkipping, "Keep the saved choice when reconnecting to a capable host");
    writeVideoPreferences(ini, ordered, automatic, VideoPreferenceChange::settings);
    require(load().allowEncodeSkipping, "Restore the encoder default");
    ini.setValue("video/capture", std::to_underlying(CaptureBackend::wgc));
    require(load().capture == CaptureBackend::wgc, "Respect a saved WGC preference");
    ini.remove("video/capture");
    require(automatic.codec == VideoCodec::av1 && automatic.preference == EncoderPreference::automatic,
            "Prefer AV1 when the host encodes and the controller decodes it in hardware");
    caps.hardwareDecoders = h264 | hevc;
    require(load().codec == VideoCodec::hevc, "A software-only AV1 decoder must not beat hardware HEVC");
    caps.hardwareCodecs = h264 | av1;
    require(load().codec == VideoCodec::h264, "Require a common hardware codec");
    caps.hardwareDecoders = allVideoCodecs;
    caps.hardwareCodecs = h264 | hevc;
    require(load().codec == VideoCodec::hevc, "Do not select software-only AV1 encoding by default");
    caps.hardwareCodecs = 0;
    require(load().codec == VideoCodec::h264, "Software-only hosts default to H.264");
    caps.hardwareCodecs = allVideoCodecs;

    auto software = automatic;
    software.preference = EncoderPreference::software;
    software = selectEncoderMode(software, caps, savedVideoCodec(ini));
    writeVideoPreferences(ini, automatic, software, VideoPreferenceChange::settings);
    require(software.codec == VideoCodec::h264 && load().codec == VideoCodec::h264
            && !ini.contains("video/codec"), "Switching to software must not pin H.264");
    auto manual = software;
    manual.codec = VideoCodec::hevc;
    writeVideoPreferences(ini, software, manual, VideoPreferenceChange::codec);
    require(load() == manual, "Keep an explicit software HEVC preference");
    caps.softwareCodecs = h264;
    require(load().codec == VideoCodec::h264 && savedVideoCodec(ini) == VideoCodec::hevc,
            "A temporary fallback must preserve the explicit codec");
    caps.softwareCodecs = allVideoCodecs;
    require(load() == manual, "Restore the codec when it becomes available");
    auto hardware = manual;
    hardware.preference = EncoderPreference::automatic;
    hardware = selectEncoderMode(hardware, caps, savedVideoCodec(ini));
    writeVideoPreferences(ini, manual, hardware, VideoPreferenceChange::settings);
    require(load() == hardware && hardware.codec == VideoCodec::hevc, "Hardware priority keeps manual HEVC");
    auto roi = hardware;
    roi.roiEnabled = true;
    roi.preference = EncoderPreference::hardware;
    caps.canUseHevcRoi = true;
    writeVideoPreferences(ini, hardware, roi, VideoPreferenceChange::settings);
    require(load() == roi, "HEVC ROI keeps the selected codec");
    caps.canUseHevcRoi = false;
    require(!load().roiEnabled && load().codec == VideoCodec::hevc && !supportedVideoSettings(caps, roi),
            "H.264 ROI does not imply HEVC ROI on older hosts");
    roi.codec = VideoCodec::h264;
    writeVideoPreferences(ini, hardware, roi, VideoPreferenceChange::settings);
    require(load() == roi && savedVideoCodec(ini) == VideoCodec::hevc, "Save the ROI codec separately from the manual preference");
    ini.remove("video/amfRoiCodec");
    require(load() == roi, "Legacy ROI preferences still select H.264");
    writeVideoPreferences(ini, roi, hardware, VideoPreferenceChange::settings);
    writeVideoPreferences(ini, hardware, automatic, VideoPreferenceChange::automaticCodec);
    require(!ini.contains("video/codec") && load() == automatic, "Automatic selection clears the pinned codec");
    writeVideoPreferences(ini, automatic, automatic, VideoPreferenceChange::codec);
    require(savedVideoCodec(ini) == VideoCodec::av1, "An explicit click on the automatic result pins it");
    ini.setValue("video/codec", 0);
    require(load().codec == VideoCodec::h264 && !readVideoPreferences(ini).automaticCodec,
            "Keep legacy manual H.264 even when AV1 is available");
    ini.setValue("video/codec", "invalid");
    require(load() == automatic, "Ignore malformed saved codecs");
    ini.remove("video/codec");
    ini.setValue("video/chroma444", true);
    require(load().chroma444 && load().codec == VideoCodec::h264, "Keep AVC444 on H.264-only hosts");
    caps.paired444Codecs |= hevc;
    require(load().chroma444 && load().codec == VideoCodec::hevc, "Prefer negotiated HEVC 4:4:4 over AV1 4:2:0");
    require(!load().native444, "Use paired HEVC by default");
    caps.native444Codecs = hevc;
    require(load().native444, "Prefer native HEVC when both endpoints support it");
    caps.paired444Codecs |= av1;
    require(!load().native444, "HEVC support alone must not enable native AV1");
    caps.native444Codecs |= av1;
    require(load().codec == VideoCodec::av1 && load().native444, "Prefer native AV1 to a pair");
    caps.paired444Codecs &= ~av1;
    require(load().native444 && supportedVideoSettings(caps, load()), "Native AV1 does not require paired support");
    caps.paired444Codecs |= av1;
    caps.native444Codecs = 0;
    require(load().chroma444 && load().codec == VideoCodec::av1, "Prefer negotiated AV1 4:4:4");
    for (const auto codec : {VideoCodec::hevc, VideoCodec::av1}) {
        ini.setValue("video/codec", static_cast<int>(codec));
        const auto selected = load();
        require(selected.chroma444 && selected.codec == codec && selected.preference == EncoderPreference::hardware,
                "Keep the saved 4:4:4 codec");
        caps.paired444Codecs &= ~codecBit(codec);
        require(!supportedVideoSettings(caps, selected) && !load().chroma444 && load().codec == codec,
                "Temporarily use the same codec in 4:2:0 when 4:4:4 is unavailable");
        caps.paired444Codecs |= codecBit(codec);
        require(load() == selected, "Restore paired 4:4:4 on a capable host");
    }
}
}

void checkSettings()
{
    {
        auto preferences = openClientPreferences();
        const auto profile = openDeviceProfile("default").fileName();
        require(profile.endsWith("/Kivovik/default.ini")
                && preferences.fileName() == QFileInfo(profile).path() + "/Kivovik.ini",
                "Keep preferences and device identity in one user directory");
        require(readGameTurnMode(preferences) == GameTurnMode::raw, "Default to raw relative turns");
        for (int value = 0; value <= 3; ++value) {
            preferences.setValue("input/gameTurnMode", value);
            const auto expected = value == 2 ? GameTurnMode::controllerCurve : GameTurnMode::raw;
            require(readGameTurnMode(preferences) == expected
                    && preferences.value("input/gameTurnMode").toInt() == value,
                    "Ignore retired modes without rewriting preferences");
        }
        preferences.setValue("input/gameMouseSpeedPercent", 80);
        checkScreenTabs(preferences);
        checkVideoPreferences(preferences);
    }
    require(openClientPreferences().value("input/gameMouseSpeedPercent").toInt() == 80,
            "Reopen preferences from the same user directory");

    auto profile = openDeviceProfile("settings-host");
    const auto peer = Session(L"settings-peer").deviceId();
    const auto group = "peers/" + QString::fromStdString(peer) + "/";
    profile.setValue(group + "name", "Desktop");
    profile.setValue(group + "allowDesktopControl", true);
    profile.sync();
    std::string id;
    {
        Session host(L"settings-host");
        id = host.deviceId();
        const auto peers = host.trustedDevices();
        require(peers.size() == 1 && peers.front().id == peer && peers.front().allowsControl,
                "Read a paired desktop from the active profile");
        host.revoke(peer);
    }
    Session reopened(L"settings-host");
    require(reopened.deviceId() == id, "Retain the local identity when reopening the profile");
    const auto devices = reopened.trustedDevices();
    require(devices.size() == 1 && devices.front().id == peer && !devices.front().allowsControl
            && !profile.value(group + "allowDesktopControl", true).toBool(),
            "Revoke access in both the original and reopened profile");
}
}
