module;
#include <QDir>
#include <QSettings>
#include <QTemporaryDir>

module kivovik.tests;

import std;
import kivovik.settings;
import kivovik.session;
import kivovik.video_preferences;

namespace kivovik::tests {

namespace {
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
    const QTemporaryDir portable(QDir::current().filePath("kivovik-preferences-XXXXXX"));
    require(portable.isValid(), "Create an isolated portable directory");
    QSettings previous(portable.filePath("EjyRDP.ini"), QSettings::IniFormat);
    previous.setValue("input/gameMouseSpeedPercent", 125);
    previous.sync();
    {
        auto preferences = openClientPreferences(portable.path());
        require(preferences.fileName() == portable.filePath("Kivovik.ini")
                && preferences.value("input/gameMouseSpeedPercent").toInt() == 125, "Import portable preferences");
        require(readGameTurnMode(preferences) == GameTurnMode::raw, "Default to raw relative turns");
        for (int value = 0; value <= 3; ++value) {
            preferences.setValue("input/gameTurnMode", value);
            const auto expected = value == 0 || value == 2 ? GameTurnMode::controllerCurve : GameTurnMode::raw;
            require(readGameTurnMode(preferences) == expected
                    && preferences.value("input/gameTurnMode").toInt() == std::to_underlying(expected),
                    "Migrate retired turns and preserve both explicit choices");
        }
        for (const bool cursor : {false, true}) {
            preferences.remove("input/gameTurnMode");
            preferences.setValue("input/cursorTurn", cursor);
            require(readGameTurnMode(preferences) == (cursor ? GameTurnMode::controllerCurve : GameTurnMode::raw),
                    "Import the original cursor preference");
        }
        preferences.setValue("input/gameMouseSpeedPercent", 80);
        checkVideoPreferences(preferences);
    }
    require(openClientPreferences(portable.path()).value("input/gameMouseSpeedPercent").toInt() == 80
            && previous.value("input/gameMouseSpeedPercent").toInt() == 125, "Respect new settings and preserve the old file");

    const auto userDirectory = portable.filePath("profile");
    {
        auto settings = openClientPreferences(portable.path(), userDirectory);
        require(settings.fileName() == userDirectory + "/Kivovik.ini"
                && settings.value("input/gameMouseSpeedPercent").toInt() == 80,
                "Import installed preferences into a writable per-user directory");
        settings.setValue("input/gameMouseSpeedPercent", 95);
        settings.sync();
    }
    require(openClientPreferences(portable.path(), userDirectory).value("input/gameMouseSpeedPercent").toInt() == 95
            && openClientPreferences(portable.path()).value("input/gameMouseSpeedPercent").toInt() == 80,
            "Keep user preferences across upgrades without writing to Program Files");

    QSettings legacy(QSettings::IniFormat, QSettings::UserScope, "EjyRDP", "upgrade");
    const auto peer = Session(L"upgrade-peer").deviceId();
    const auto group = "peers/" + QString::fromStdString(peer) + "/";
    legacy.setValue(group + "name", "Desktop");
    legacy.setValue(group + "allowDesktopControl", true);
    legacy.sync();
    std::string id;
    {
        Session upgraded(L"upgrade");
        id = upgraded.deviceId();
        const auto peers = upgraded.trustedDevices();
        require(peers.size() == 1 && peers.front().id == peer && peers.front().allowsControl,
                "Retain a paired desktop on upgrade");
        upgraded.revoke(peer);
    }
    Session reopened(L"upgrade");
    require(reopened.deviceId() == id, "Retain the local identity after upgrading a shared profile");
    const auto devices = reopened.trustedDevices();
    require(devices.size() == 1 && devices.front().id == peer && !devices.front().allowsControl
            && !legacy.value(group + "allowDesktopControl", true).toBool(),
            "Revoke access in both the original and reopened profile");

    QSettings current(QSettings::IniFormat, QSettings::UserScope, "Kivovik", "fresh");
    require(openDeviceProfile("fresh").fileName() == current.fileName(), "Create new profiles under Kivovik");
    current.setValue("peers/other/name", "Other");
    current.sync();
    QSettings old(QSettings::IniFormat, QSettings::UserScope, "EjyRDP", "fresh");
    old.setValue("peers/peer/name", "Desktop");
    old.sync();
    require(openDeviceProfile("fresh").fileName() == current.fileName(), "Prefer an existing Kivovik profile");
}
}
