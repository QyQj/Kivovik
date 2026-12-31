module;
#include <QSettings>
#include <QSize>
#include <QVariant>

export module kivovik.video_preferences;

import kivovik.session;
import kivovik.screen_tabs;
import std;

namespace kivovik {

export QString codecName(VideoCodec codec)
{
    switch (codec) {
    case VideoCodec::h264: return QStringLiteral("H.264");
    case VideoCodec::hevc: return QStringLiteral("H.265 (HEVC)");
    case VideoCodec::av1: return QStringLiteral("AV1");
    }
    return {};
}

export QVariantMap videoOptionsFor(const SessionStatus& view)
{
    const auto& settings = view.videoSettings;
    const bool oddSize = settings.virtualDisplay && settings.display != evenVideoSize(settings.display);
    const auto resolutionName = [](DisplayResolution value) {
        return value == DisplayResolution{} ? QStringLiteral("跟随被控机当前分辨率")
            : QStringLiteral("%1 × %2").arg(value.width).arg(value.height);
    };

    QVariantList resolutions;
    QVariantList codecs;
    if (view.videoCapabilities) {
        auto modes = view.videoCapabilities->resolutions;
        const auto display = view.videoCapabilities->display;
        if (validVideoSize(display.width, display.height) && std::ranges::find(modes, display) == modes.end())
            modes.insert(modes.begin(), display);
        modes.insert(modes.begin(), DisplayResolution{});
        for (const auto mode : modes) {
            const auto label = resolutionName(mode);
            resolutions.append(QVariantMap{{"label", label}, {"value", label}, {"width", mode.width}, {"height", mode.height}});
        }
        for (const auto codec : videoCodecs) {
            const bool hardware = !oddSize && (view.videoCapabilities->hardwareCodecs & codecBit(codec)) != 0;
            const bool software = (view.videoCapabilities->softwareCodecs & codecBit(codec)) != 0;
            if (settings.chroma444 && !(view.videoCapabilities->chroma444Codecs() & codecBit(codec))) continue;
            if (software || (hardware && settings.preference != EncoderPreference::software))
                codecs.append(QVariantMap{{"label", codecName(codec)}, {"value", static_cast<int>(codec)},
                                          {"hardware", hardware}, {"software", software}});
        }
    }

    const auto mode = settings.virtualDisplay.value_or(VirtualDisplayMode{});
    const ScreenTabs tabs(view);
    return {{"screens", tabs.rows()}, {"canChangeResolution", tabs.canChangeResolution()},
            {"canConfigureVirtual", tabs.canConfigureVirtual()}, {"removeNeedsSoftware", tabs.removeNeedsSoftware()},
            {"virtualCount", int(std::ranges::count_if(settings.layout(), &VirtualScreen::enabled))},
            {"signInDesktop", view.signInDesktop}, {"canUseVirtualDisplay", view.videoCapabilities && view.videoCapabilities->canUseVirtualDisplay},
            {"virtualDisplay", settings.virtualDisplay.has_value()}, {"privacy", mode.privacy},
            {"supportsOddSize", tabs.supportsOddSize},
            {"width", settings.display.width}, {"height", settings.display.height},
            {"refreshMilliHz", mode.refreshMilliHz}, {"bitsPerChannel", mode.bitsPerChannel}, {"hdr", mode.hdr},
            {"resolutions", std::move(resolutions)}, {"codecs", std::move(codecs)},
            {"display", resolutionName(settings.display)}, {"codec", static_cast<int>(settings.codec)},
            {"capture", std::to_underlying(settings.capture)},
            {"canUseDxgi", view.videoCapabilities && view.videoCapabilities->canUseDxgi},
            {"canUseWgc", view.videoCapabilities && view.videoCapabilities->canUseWgc},
            {"chroma444", settings.chroma444}, {"canSelectChroma444", !oddSize && view.videoCapabilities
                && (view.videoCapabilities->chroma444Codecs() & codecBit(settings.codec))},
            {"preference", settings.preference == EncoderPreference::software ? 2 : 0}, {"bitrateMbps", settings.bitrate / 1'000'000},
            {"allowEncodeSkipping", settings.allowEncodeSkipping},
            {"canSelectEncodeSkipping", view.videoCapabilities && view.videoCapabilities->canSelectEncodeSkipping},
            {"roiEnabled", settings.roiEnabled},
            {"canUseAmfRoi", !oddSize && !settings.chroma444 && view.videoCapabilities
                && view.videoCapabilities->supportsAmfRoi(settings.codec)},
            {"frameRate", settings.frameRate}, {"minFrameRate", minDesktopFrameRate}, {"maxFrameRate", maxDesktopFrameRate},
            {"canSelectFrameRate", view.videoCapabilities && view.videoCapabilities->canSelectFrameRate},
            {"videoEncrypted", view.videoEncrypted},
            {"canSelectVideoEncryption", !view.signInDesktop && view.videoCapabilities && view.videoCapabilities->canSelectVideoEncryption},
            {"canRenderLocalCursor", view.videoCapabilities && view.videoCapabilities->canRenderLocalCursor}};
}

static bool presetBitrate(int mbps)
{
    return mbps == 8 || mbps == 14 || mbps == 30;
}

export int customBitrateMbps(const QSettings& preferences, const VideoSettings& settings)
{
    const auto current = int(settings.bitrate / 1'000'000);
    if (!presetBitrate(current)) return current;
    const auto saved = preferences.value("video/customMbps", current).toInt();
    return saved >= 1 && saved <= 100 ? saved : current;
}

export enum class VideoPreferenceChange { settings, customBitrate, codec, automaticCodec };

export struct VideoPreferences {
    VideoSettings settings;
    bool automaticCodec;
};

export std::optional<VideoCodec> savedVideoCodec(const QSettings& preferences)
{
    bool ok = false;
    const int value = preferences.value("video/codec").toInt(&ok);
    if (!ok || value < 0 || value > std::to_underlying(VideoCodec::av1)) return {};
    return static_cast<VideoCodec>(value);
}

export VideoSettings selectEncoderMode(VideoSettings settings, const VideoCapabilities& caps,
                                       std::optional<VideoCodec> savedCodec)
{
    if (settings.roiEnabled) return settings;
    settings.codec = savedCodec ? *savedCodec : defaultVideoCodec(caps, settings.preference, settings.chroma444);
    settings.selectChromaPath(caps);
    if (!supportedVideoSettings(caps, settings)) {
        settings.codec = VideoCodec::h264;
        settings.selectChromaPath(caps);
    }
    return settings;
}

export void writeVideoPreferences(QSettings& preferences, const VideoSettings& before, const VideoSettings& settings,
                                  VideoPreferenceChange change)
{
    if (settings.localCursor != before.localCursor) preferences.setValue("input/localCursor", settings.localCursor);
    if (settings.capture != before.capture) preferences.setValue("video/capture", std::to_underlying(settings.capture));
    if (settings.allowEncodeSkipping != before.allowEncodeSkipping)
        preferences.setValue("video/allowEncodeSkipping", settings.allowEncodeSkipping);
    if (settings.frameRate != before.frameRate) preferences.setValue("video/frameRate", settings.frameRate);
    if (settings.roiEnabled != before.roiEnabled) preferences.setValue("video/amfRoi", settings.roiEnabled);
    if (settings.roiEnabled && (!before.roiEnabled || settings.codec != before.codec))
        preferences.setValue("video/amfRoiCodec", static_cast<int>(settings.codec));
    if (settings.bitrate != before.bitrate) {
        preferences.setValue("video/bitrate", settings.bitrate);
        const auto mbps = int(settings.bitrate / 1'000'000);
        const auto previous = int(before.bitrate / 1'000'000);
        if (change == VideoPreferenceChange::customBitrate || !presetBitrate(mbps)) preferences.setValue("video/customMbps", mbps);
        else if (!presetBitrate(previous) && !preferences.contains("video/customMbps"))
            preferences.setValue("video/customMbps", previous);
    }
    if (settings.chroma444 != before.chroma444) preferences.setValue("video/chroma444", settings.chroma444);
    // Mode changes, negotiated defaults and ROI must not pin a codec.
    if (change == VideoPreferenceChange::codec) preferences.setValue("video/codec", static_cast<int>(settings.codec));
    if (change == VideoPreferenceChange::automaticCodec) preferences.remove("video/codec");
    if (settings.preference != before.preference)
        preferences.setValue("video/encoder", static_cast<int>(settings.preference));
    if (!settings.hasVirtualOutputs() && !before.hasVirtualOutputs()
        && settings.screen == before.screen && settings.display != before.display)
        preferences.setValue("video/resolution", QSize(settings.display.width, settings.display.height));
}

export VideoPreferences readVideoPreferences(const QSettings& preferences)
{
    VideoSettings settings;
    settings.allowEncodeSkipping = preferences.value("video/allowEncodeSkipping", true).toBool();
    settings.localCursor = preferences.value("input/localCursor", true).toBool();
    const int capture = preferences.value("video/capture", std::to_underlying(settings.capture)).toInt();
    if (capture >= 0 && capture <= std::to_underlying(CaptureBackend::dxgi))
        settings.capture = static_cast<CaptureBackend>(capture);
    const int frameRate = preferences.value("video/frameRate", settings.frameRate).toInt();
    if (frameRate >= minDesktopFrameRate && frameRate <= maxDesktopFrameRate)
        settings.frameRate = frameRate;
    const auto bitrate = preferences.value("video/bitrate", settings.bitrate).toUInt();
    if (bitrate >= minVideoBitrate && bitrate <= maxVideoBitrate) settings.bitrate = bitrate;

    const auto resolution = preferences.value("video/resolution", QSize(0, 0)).toSize();
    const DisplayResolution display{resolution.width(), resolution.height()};
    if (validVideoSize(display.width, display.height))
        settings.display = display;

    const auto codec = savedVideoCodec(preferences);
    const auto encoder = preferences.value("video/encoder", 0).toInt();
    if (codec) settings.codec = *codec;
    if (encoder >= 0 && encoder <= std::to_underlying(EncoderPreference::software))
        settings.preference = static_cast<EncoderPreference>(encoder);
    settings.chroma444 = preferences.value("video/chroma444").toBool();
    if (settings.chroma444) settings.preference = EncoderPreference::hardware;
    settings.roiEnabled = preferences.value("video/amfRoi").toBool();
    if (settings.roiEnabled && settings.preference == EncoderPreference::hardware && !settings.chroma444)
        settings.codec = preferences.value("video/amfRoiCodec").toInt() == int(VideoCodec::hevc)
            ? VideoCodec::hevc : VideoCodec::h264;
    if (settings.roiEnabled && !validVideoSettings(settings)) settings.roiEnabled = false;
    if (settings.preference == EncoderPreference::hardware && !settings.chroma444 && !settings.roiEnabled)
        settings.preference = EncoderPreference::automatic;
    return {settings, !codec.has_value()};
}
}
