module;
#include <winsock2.h>
#include <windows.h>
#include <timeapi.h>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslSocket>
#include <QUuid>

module kivovik.session;

import :state;
import :regional_rectangles;
import :screen_settings;
import :reconnect_plan;
import :identity;
import :stream_log;
import kivovik.transport;
import kivovik.stream_transport;
import std;

namespace kivovik {

namespace {
constexpr qsizetype maxDisplayResolutions = 128;

constexpr auto extendedPairedCodecs = codecBit(VideoCodec::hevc) | codecBit(VideoCodec::av1);

bool needsChromaConfirmation(const VideoSettings& current, const VideoSettings& requested)
{
    return current.chroma444 != requested.chroma444 || current.native444 != requested.native444
        || (requested.chroma444 && current.codec != requested.codec);
}

std::optional<DisplayResolution> readResolution(const QJsonValue& value)
{
    const auto pair = value.toArray();
    if (pair.size() != 2) return {};
    const auto width = pair[0].toInteger(-1);
    const auto height = pair[1].toInteger(-1);
    if (width < 0 || height < 0 || width > 65535 || height > 65535 || ((width == 0) != (height == 0))) return {};
    return DisplayResolution{static_cast<int>(width), static_cast<int>(height)};
}

QJsonArray resolutionJson(DisplayResolution resolution)
{
    return {resolution.width, resolution.height};
}

std::optional<VideoSettings> readVideoSettings(const QJsonObject& message)
{
    const auto bitrate = message.value("bitrate").toInteger(-1);
    const auto display = readResolution(message.value("display"));
    const int codec = message.value("codec").toInt(-1);
    const int mode = message.value("mode").toInt(-1);
    const int frameRate = message.contains("frameRate") ? message.value("frameRate").toInt(-1) : defaultDesktopFrameRate;
    const auto localCursor = message.value("localCursor");
    const auto roi = message.value("roiEnabled");
    const auto allowEncodeSkipping = message.value("allowEncodeSkipping");
    const auto chroma444 = message.value("chroma444");
    const auto nativeHevc = message.value("nativeHevc444");
    const auto nativeAv1 = message.value("nativeAv1High");
    if ((!nativeHevc.isUndefined() && !nativeHevc.isBool()) || (!nativeAv1.isUndefined() && !nativeAv1.isBool())
        || (nativeHevc.toBool() && codec != std::to_underlying(VideoCodec::hevc))
        || (nativeAv1.toBool() && codec != std::to_underlying(VideoCodec::av1))) return {};
    const int capture = message.contains("capture") ? message.value("capture").toInt(-1) : std::to_underlying(CaptureBackend::wgc);
    if (display && roi.isBool() && (!message.contains("localCursor") || localCursor.isBool())
        && (allowEncodeSkipping.isUndefined() || allowEncodeSkipping.isBool())
        && (chroma444.isUndefined() || chroma444.isBool())
        && bitrate >= minVideoBitrate && bitrate <= maxVideoBitrate
        && codec >= 0 && codec <= std::to_underlying(VideoCodec::av1)
        && mode >= 0 && mode <= std::to_underlying(EncoderPreference::software)
        && capture >= 0 && capture <= std::to_underlying(CaptureBackend::dxgi)) {
        VideoSettings settings{static_cast<std::uint32_t>(bitrate), *display,
                                     static_cast<VideoCodec>(codec), static_cast<EncoderPreference>(mode),
                                     localCursor.toBool(), frameRate, chroma444.toBool(),
                                     static_cast<CaptureBackend>(capture), roi.toBool(), nativeHevc.toBool() || nativeAv1.toBool()};
        settings.allowEncodeSkipping = allowEncodeSkipping.toBool(true);
        if (message.contains("virtualDisplay")) {
            const auto value = message.value("virtualDisplay").toObject();
            if (!value.value("hdr").isBool() || !value.value("privacy").isBool()) return {};
            settings.virtualDisplay = VirtualDisplayMode{value.value("refreshMilliHz").toInt(-1),
                value.value("bitsPerChannel").toInt(-1), value.value("hdr").toBool(), value.value("privacy").toBool()};
        }
        if (session_detail::readScreenSettings(message, settings) && validVideoSettings(settings)
            && (settings.virtualDisplay || *display == DisplayResolution{}
            || validVideoSize(display->width, display->height))) return settings;
    }
    return {};
}

QJsonObject videoSettingsJson(const VideoSettings& settings)
{
    QJsonObject result{{"bitrate", static_cast<qint64>(settings.bitrate)},
            {"display", resolutionJson(settings.display)}, {"codec", std::to_underlying(settings.codec)},
            {"mode", std::to_underlying(settings.preference)}, {"frameRate", settings.frameRate},
            {"localCursor", settings.localCursor}, {"chroma444", settings.chroma444},
            {"capture", std::to_underlying(settings.capture)}, {"allowEncodeSkipping", settings.allowEncodeSkipping},
            {"roiEnabled", settings.roiEnabled}, {"nativeHevc444", settings.native444 && settings.codec == VideoCodec::hevc},
            {"nativeAv1High", settings.native444 && settings.codec == VideoCodec::av1}};
    if (settings.virtualDisplay) {
        const auto mode = *settings.virtualDisplay;
        result.insert("virtualDisplay", QJsonObject{{"refreshMilliHz", mode.refreshMilliHz},
            {"bitsPerChannel", mode.bitsPerChannel}, {"hdr", mode.hdr}, {"privacy", mode.privacy}});
    }
    session_detail::writeScreenSettings(result, settings);
    return result;
}
}

void session_detail::Context::setHostTimerResolution(bool hosting)
{
    // Windows can reduce timer resolution while the game covers the host window.
    static std::mutex mutex;
    static unsigned activeHosts = 0;
    static std::optional<PROCESS_POWER_THROTTLING_STATE> previous;
    const std::lock_guard lock(mutex);
    if (hosting) {
        if (++activeHosts != 1) return;
    } else if (--activeHosts != 0 || !previous) {
        return;
    }

    const auto process = GetCurrentProcess();
    PROCESS_POWER_THROTTLING_STATE policy{PROCESS_POWER_THROTTLING_CURRENT_VERSION};
    if (!GetProcessInformation(process, ProcessPowerThrottling, &policy, sizeof(policy))) {
        if (hosting) return;
        policy = *previous;
    }
    constexpr ULONG flag = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    if (hosting) {
        previous = policy;
        policy.ControlMask |= flag;
        policy.StateMask &= ~flag;
    } else {
        policy.ControlMask = (policy.ControlMask & ~flag) | (previous->ControlMask & flag);
        policy.StateMask = (policy.StateMask & ~flag) | (previous->StateMask & flag);
    }
    if (!SetProcessInformation(process, ProcessPowerThrottling, &policy, sizeof(policy)) || !hosting)
        previous.reset();
}

void session_detail::Context::finishVideoSettings(bool applied, std::wstring reason)
{
    if (applied) {
        if (!requestedVideo->localCursor) view.cursor.reset();
        view.videoSettings = *requestedVideo;
        if (explicitVideoRequest) {
            initialVideo = view.videoSettings;
            automaticCodecDecoders.reset();
        }
    }
    explicitVideoRequest = false;
    requestedVideo.reset();
    hostUsingUnconfirmedNative = false;
    chromaConfirmationDeadline = {};
    chromaPresentation.reset();
    view.videoSettingsPending = false;
    if (!applied) view.videoSettingsMessage = L"未能应用画面设置，已请求恢复原设置。";
    if (!applied && !reason.empty()) view.videoSettingsMessage += L" " + std::move(reason);
}

bool session_detail::Context::retryPaired444()
{
    if (!requestedVideo || !requestedVideo->native444 || !view.videoCapabilities) return false;
    const auto bit = codecBit(requestedVideo->codec);
    if (!(view.videoCapabilities->paired444Codecs & bit)) return false;
    view.videoCapabilities->native444Codecs &= ~bit;
    hostUsingUnconfirmedNative = chromaConfirmationDeadline != Clock::time_point{};
    // Older hosts commit every successful videoSettings request as a new preference.
    if (requestedVideo != initialNativeOffer) explicitVideoRequest = true;
    requestedVideo->native444 = false;
    chromaPresentation.reset();
    chromaConfirmationDeadline = {};
    auto retry = videoSettingsJson(*requestedVideo);
    retry.insert("type", "videoSettings");
    if (!explicitVideoRequest) retry.insert("initialPairedRetry", true);
    sendControl(std::move(retry));
    return true;
}

void session_detail::Context::completeChromaSwitch()
{
    if (!chromaPresentation || chromaConfirmationDeadline == Clock::time_point{}) return;
    const bool applied = chromaPresentation->empty();
    if (!applied) {
        if (retryPaired444()) return;
        auto rollback = videoSettingsJson(view.videoSettings);
        rollback.insert("type", "videoSettings");
        sendControl(std::move(rollback));
    }
    finishVideoSettings(applied, *chromaPresentation);
    revertingChroma = !applied;
    view.videoSettingsPending = revertingChroma;
}

bool session_detail::Context::handleVideoControl(const QString& type, const QJsonObject& message)
{
    if (type == "videoEncryption" && view.state == SessionState::hosting && desktopStarted
        && !requestedVideo && !requestedVideoEncryption && message.value("enabled").isBool()) {
        const bool enabled = message.value("enabled").toBool();
        if (view.signInDesktop) {
            sendControl({{"type", "videoEncryptionResult"}, {"enabled", true}});
            return true;
        }
        if (enabled == view.videoEncrypted || !view.videoCapabilities
            || !view.videoCapabilities->canSelectVideoEncryption) return false;
        videoSender->setEncrypted(enabled);
        view.videoEncrypted = enabled;
        sendControl({{"type", "videoEncryptionResult"}, {"enabled", enabled}});
        return true;
    }
    if (type == "videoEncryptionResult" && !incoming && requestedVideoEncryption.has_value()
        && message.value("enabled").isBool()
        && (message.value("enabled").toBool() == *requestedVideoEncryption
            || (view.signInDesktop && message.value("enabled").toBool()))) {
        view.videoEncrypted = view.signInDesktop || *requestedVideoEncryption;
        requestedVideoEncryption.reset();
        view.videoSettingsPending = false;
        return true;
    }
    if (type == "videoPort" && !incoming && videoReceiver && !peerVideoPort) {
        const auto port = message.value("port").toInt();
        if (port <= 0 || port > 65535 || !videoReceiver->start(videoRemote(static_cast<quint16>(port))))
            return false;
        peerVideoPort = static_cast<quint16>(port);
        return true;
    }
    if (type == "videoPause" && incoming && desktopStarted && message.value("paused").isBool()) {
        videoPaused = message.value("paused").toBool();
        if (videoPaused) stopAudio(false);
        if (!videoPaused) videoSender->discardForRecovery();
        return true;
    }
    if (type == "desktopStart" && incoming && phase == Phase::input && !desktopStarted) {
        const auto formats = message.value("decoders").toInt(-1);
        if (formats < 1 || formats > static_cast<int>(allVideoCodecs) || !(formats & codecBit(VideoCodec::h264)))
            return false;
        const auto port = message.value("port").toInt();
        const auto key = decodeHex(message, "mediaKeys", mediaKeyBytes);
        if (port <= 0 || port > 65535 || key.isEmpty()) return false;
        const QUuid id(message.value("traceId").toString());
        startTrace(id.isNull() ? QUuid::createUuid() : id);
        const auto epoch = videoEpoch;
        try {
            videoSender.emplace(videoConfig(key), videoRemote(static_cast<quint16>(port)), stream::UdpSenderCallbacks{
                [this, epoch](stream::SenderFeedback feedback) {
                    QMetaObject::invokeMethod(this, [this, epoch, feedback = std::move(feedback)] {
                        if (epoch == videoEpoch) readMediaReport(feedback);
                    }, Qt::QueuedConnection);
                },
                [this, epoch](stream::LossRecoverPayload loss) {
                    // Local discards must request recovery before a replacement IDR can satisfy it.
                    // Loss reports from the UDP thread still run on the session thread.
                    QMetaObject::invokeMethod(this, [this, epoch, loss] {
                        if (epoch == videoEpoch) onVideoLoss(loss);
                    }, Qt::AutoConnection);
                }});
            configureCongestion(view.videoSettings, Clock::now());
        } catch (const std::runtime_error&) {
            return false;
        }
        videoSetupDeadline = Clock::now() + connectionTimeout;
        sendControl({{"type", "videoPort"}, {"port", videoSender->localPort()}});
        peerDecoderFormats = static_cast<std::uint32_t>(formats);
        const auto paired = message.value("decodePaired444").toInt(0);
        if (paired < 0 || (paired & ~(extendedPairedCodecs & peerDecoderFormats))) return false;
        peerDecoder444 = (message.value("decode444").toBool() ? codecBit(VideoCodec::h264) : 0u) | paired;
        // 0.5.61 advertises regional AVC and HEVC but rejects regional AV1 records.
        peerRegional444Codecs = message.value("decodeRegional444").toBool()
            ? peerDecoder444 & (codecBit(VideoCodec::h264) | codecBit(VideoCodec::hevc)) : 0u;
        if (message.value("decodeRegionalAv1").toBool())
            peerRegional444Codecs |= peerDecoder444 & codecBit(VideoCodec::av1);
        const int rectangles = message.value("decodeRegionalRectsV1").toInt(0);
        peerRegionalRects = rectangles > 0 ? static_cast<unsigned>(rectangles) & peerRegional444Codecs
            & peerDecoderFormats & session_detail::RegionalRectangles::codecs : 0u;
        peerNative444Codecs = peerDecoderFormats
            & ((message.value("decodeHevc444Hardware").toBool() ? codecBit(VideoCodec::hevc) : 0u)
                | (message.value("decodeAv1High").toBool() ? codecBit(VideoCodec::av1) : 0u));
        const auto preferences = message.contains("preferencesHevcRoi") ? "preferencesHevcRoi"
            : message.contains("preferences444") ? "preferences444" : "preferences";
        if (message.contains(preferences)) {
            initialVideo = readVideoSettings(message.value(preferences).toObject());
            if (!initialVideo) return false;
            if (initialVideo->chroma444 && !message.contains("preferences444")) {
                // An older controller expects AVC444 or the same H.264 hardware preference in 4:2:0.
                if (initialVideo->codec != VideoCodec::h264) return false;
            } else if (message.contains("autoCodecDecoders")) {
                const auto hardware = message.value("autoCodecDecoders").toInt(-1);
                if (hardware < 0 || (hardware & ~formats)) return false;
                automaticCodecDecoders = static_cast<std::uint32_t>(hardware);
            }
        }
        peerDesktopUpdates = message.value("desktopUpdates").toBool();
        peerDesktopModes = peerDesktopUpdates && message.value("desktopModes").toBool();
        peerScreenTabs = message.value("screenTabs").toBool();
        keepDesktopInput = inStream() && peerDesktopUpdates && message.value("keepDesktopInput").toBool();
        desktopStarted = true;
        if (view.signInDesktop || inStream()) publishSignIn();
        setHostTimerResolution(true);
        return true;
    }
    if (type == "videoCapabilities" && view.state == SessionState::controlling && desktopStarted
        && (!view.videoCapabilities
            || (message.value("resumed").toBool() && (view.videoCapabilities->signInOnly || message.value("desktopModes").toBool())))) {
        const auto display = readResolution(message.value("display"));
        const auto modes = message.value("resolutions").toArray();
        const int hardware = message.value("hardware").toInt(-1);
        const int software = message.value("software").toInt(-1);
        if (!display || !message.value("resolutions").isArray() || modes.size() > maxDisplayResolutions
            || hardware < 0 || hardware > static_cast<int>(allVideoCodecs)
            || software < 0 || software > static_cast<int>(allVideoCodecs)) return false;
        const auto paired = message.value("paired444").toInt(0);
        if (paired < 0 || (paired & ~(extendedPairedCodecs & hardware))) return false;
        const auto chroma = (message.value("chroma444").toBool() ? codecBit(VideoCodec::h264) : 0u) | paired;
        VideoCapabilities caps{*display, {}, static_cast<std::uint32_t>(hardware) & decoderFormats,
                                static_cast<std::uint32_t>(software) & decoderFormats,
                                message.value("renderLocalCursor").toBool(),
                                message.value("plainVideo").toBool(), message.value("selectFrameRate").toBool(),
                                chroma & hardware & hardwareDecoders.paired444Codecs,
                                message.value("dxgi").toBool(),
                                message.value("amfRoi").toBool(), hardwareDecoders.codecs,
                                hardwareDecoders.native444Codecs & hardware
                                    & ((message.value("hevc444Hardware").toBool() ? codecBit(VideoCodec::hevc) : 0u)
                                        | (message.value("av1High").toBool() ? codecBit(VideoCodec::av1) : 0u)),
                                message.value("amfHevcRoi").toBool(), message.value("virtualDisplay").toBool(),
                                message.value("signInOnly").toBool(), message.value("wgc").toBool(true),
                                message.value("selectEncodeSkipping").toBool()};
        if (!readScreenList(message.value("screens"), caps)) return false;
        for (const auto& value : modes) {
            const auto mode = readResolution(value);
            if (!mode || *mode == DisplayResolution{}) return false;
            caps.resolutions.push_back(*mode);
        }
        if (message.contains("initialSettings")) {
            const auto selected = readVideoSettings(message.value("initialSettings").toObject());
            const bool automatic = message.value("autoCodec").toBool();
            if (!initialVideo || !selected || (automatic && !automaticCodecDecoders)
                || *selected != selectVideoPreferences(*initialVideo, caps, automatic,
                                                       view.videoSettings.hasVirtualOutputs() || view.videoSettings.screen.physical())) return false;
            initialNativeOffer = message.value("initialPairedRetry").toBool() && selected->native444
                ? selected : std::nullopt;
            // Older hosts ignore autoCodecDecoders. Apply the local default once their first settings settle.
            view.initialVideoNegotiated = !automaticCodecDecoders || automatic;
            if (!caps.signInOnly && !automaticCodecDecoders && initialVideo->codec != selected->codec)
                view.videoSettingsMessage = L"双方不支持上次选择的编码格式，本次使用 H.264，已保留原偏好。";
            if (*selected != view.videoSettings) {
                requestedVideo = *selected;
                view.videoSettingsPending = true;
            }
        }
        view.videoCapabilities = std::move(caps);
        return true;
    }
    if (type == "videoSettings" && view.state == SessionState::hosting && desktopStarted && !requestedVideo && !requestedVideoEncryption) {
        const auto parsed = readVideoSettings(message);
        if (parsed && view.videoCapabilities && supportedVideoSettings(*view.videoCapabilities, *parsed)) {
            const auto& settings = *parsed;
            if (view.signInDesktop && settings.screen != ScreenId{} && screenChanged(view.videoSettings, settings)
                && !selectedVirtualPrimary(*view.videoCapabilities, settings)
                && !(settings.screen == view.videoSettings.screen && view.videoSettings.virtualDisplay
                    && view.videoSettings.virtualDisplay->privacy && settings.virtualDisplay)) {
                sendControl({{"type", "videoSettingsResult"}, {"applied", false}, {"error", "登录期间仅可调整虚拟主屏。"}});
                return true;
            }
            const bool retryHardware = settings.preference == EncoderPreference::automatic
                && message.value("retryHardware").toBool();
            const bool initialRetry = message.value("initialPairedRetry").toBool();
            if (initialRetry) {
                auto native = settings;
                native.native444 = true;
                if (settings.native444 || native != initialNativeOffer) return false;
            }
            initialNativeOffer.reset();
            if (settings == view.videoSettings && !retryHardware)
                sendControl({{"type", "videoSettingsResult"}, {"applied", true}});
            else {
                if (screenChanged(view.videoSettings, settings) && !view.videoCapabilities->screens.empty())
                    resetSource();
                requestedVideo = settings;
                explicitVideoRequest = !initialRetry;
            }
            return true;
        }
        sendControl({{"type", "videoSettingsResult"}, {"applied", false}});
        return true;
    }
    if (type == "videoSettingsResult" && view.state == SessionState::controlling && requestedVideo
        && message.value("applied").isBool()) {
        const bool applied = message.value("applied").toBool();
        // Cursor packets follow the host's TLS result, not the later presentation confirmation.
        if (applied) {
            peerLocalCursor = requestedVideo->localCursor;
            if (screenChanged(view.videoSettings, *requestedVideo) && view.videoCapabilities
                && !view.videoCapabilities->screens.empty()) {
                const auto first = message.value("screenFirstFrame").toInteger();
                if (first <= 0 || !std::in_range<std::uint32_t>(first)) return false;
                view.screenFirstFrame = std::uint32_t(first);
                view.cursor.reset();
            }
        }
        if (!applied && retryPaired444()) return true;
        if (!applied && hostUsingUnconfirmedNative) {
            // The host is still sending the native stream that the controller could not display.
            chromaPresentation = L"4:4:4 双子帧切换失败。";
            chromaConfirmationDeadline = Clock::now();
            completeChromaSwitch();
        } else if (applied && needsChromaConfirmation(view.videoSettings, *requestedVideo)) {
            chromaConfirmationDeadline = Clock::now() + std::chrono::seconds(5);
            completeChromaSwitch();
        } else {
            finishVideoSettings(applied, message.value("error").toString().toStdWString());
        }
        return true;
    }
    if (type == "videoSettingsResult" && view.state == SessionState::controlling && revertingChroma
        && message.value("applied").isBool()) {
        revertingChroma = false;
        view.videoSettingsPending = false;
        if (message.value("applied").toBool()) {
            peerLocalCursor = view.videoSettings.localCursor;
            if (!peerLocalCursor) view.cursor.reset();
        } else view.videoSettingsMessage += L" 被控端拒绝恢复原设置。";
        return true;
    }
    return false;
}

stream::UdpTransportConfig session_detail::Context::videoConfig(const QByteArray& key) const
{
    const std::span bytes(reinterpret_cast<const std::byte*>(key.constData()), static_cast<std::size_t>(key.size()));
    return {localAddress().toString().toStdString(), stream::deriveSessionKeys(bytes), static_cast<std::uint32_t>(maxDesktopFrameBytes)};
}

stream::UdpPeer session_detail::Context::videoRemote(quint16 port) const
{
    return {peerAddress().toString().toStdString(), port};
}

void session_detail::Context::startActiveSession()
{
    timerPeriodActive = timeBeginPeriod(1) == TIMERR_NOERROR;
    view.state = incoming ? SessionState::hosting : SessionState::controlling;
    view.peerId = remoteId.toStdString();
    if (peerClipboard) view.clipboardSession = nextClipboardSession++;
    updateDesktopMessage();
    if (!incoming) {
        startTrace(QUuid::createUuid());
        if (displayDecoders) startDesktop();
        else videoSetupDeadline = Clock::now() + std::chrono::seconds(3);
    }
}

void session_detail::Context::startDesktop()
{
    // Freeze the negotiated decoder mask for this stream, including packets already in transit.
    hardwareDecoders = displayDecoders.value_or(HardwareDecoderCapabilities{});
    if (automaticCodecDecoders) automaticCodecDecoders = hardwareDecoders.codecs;
    desktopStarted = true;
    videoSampleStart = Clock::now();
    const auto key = secureRandom(mediaKeyBytes);
    if (key.isEmpty()) {
        finish(L"无法生成视频会话密钥。");
        return;
    }
    const auto epoch = videoEpoch;
    try {
        videoReceiver.emplace(videoConfig(key), [this, epoch] {
            QMetaObject::invokeMethod(this, [this, epoch] {
                if (epoch == videoEpoch && frameReady) frameReady();
            }, Qt::QueuedConnection);
        });
    } catch (const std::runtime_error&) {
        finish(L"无法创建 UDP 视频接收端。");
        return;
    }
    videoSetupDeadline = Clock::now() + connectionTimeout;
    QJsonObject start{{"type", "desktopStart"}, {"decoders", static_cast<int>(decoderFormats)},
                      {"decode444", bool(hardwareDecoders.paired444Codecs & codecBit(VideoCodec::h264))},
                 {"port", videoReceiver->localPort()}, {"mediaKeys", hexField(key)}, {"traceId", QString::fromStdString(view.traceId)}};
    start.insert("decodePaired444", static_cast<int>(hardwareDecoders.paired444Codecs & extendedPairedCodecs));
    start.insert("desktopUpdates", true);
    start.insert("desktopModes", true);
    start.insert("screenTabs", true);
    start.insert("keepDesktopInput", true);
    start.insert("decodeRegional444", true);
    advertisedRegionalRects = hardwareDecoders.paired444Codecs & decoderFormats & session_detail::RegionalRectangles::codecs;
    start.insert("decodeRegionalRectsV1", static_cast<int>(advertisedRegionalRects));
    start.insert("decodeRegionalAv1", bool(hardwareDecoders.paired444Codecs & codecBit(VideoCodec::av1)));
    start.insert("decodeHevc444Hardware", bool(hardwareDecoders.native444Codecs & codecBit(VideoCodec::hevc)));
    start.insert("decodeAv1High", bool(hardwareDecoders.native444Codecs & codecBit(VideoCodec::av1)));
    // Older hosts reject HEVC ROI and non-AVC 4:4:4. Let them ignore these preferences until the offer.
    if (initialVideo) {
        const auto field = initialVideo->roiEnabled && initialVideo->codec == VideoCodec::hevc
            ? "preferencesHevcRoi" : initialVideo->chroma444 ? "preferences444" : "preferences";
        start.insert(field, videoSettingsJson(*initialVideo));
    }
    if (automaticCodecDecoders) start.insert("autoCodecDecoders", static_cast<int>(*automaticCodecDecoders));
    sendControl(std::move(start));
    if (videoPaused) sendControl({{"type", "videoPause"}, {"paused", true}});
    // A deferred first write can report EOF before Schannel delivers an immediate host exit.
    if (tls) tls->flush();
}

void Session::awaitDisplayDevice()
{
    impl->displayDecoders.reset();
}

void Session::setDecoderCapabilities(std::uint32_t formats, HardwareDecoderCapabilities hardware)
{
    impl->decoderFormats = (formats & allVideoCodecs) | codecBit(VideoCodec::h264);
    hardware.codecs &= impl->decoderFormats;
    hardware.paired444Codecs &= impl->decoderFormats;
    hardware.native444Codecs &= impl->decoderFormats & native444Formats;
    impl->displayDecoders = hardware;
    if (impl->view.state != SessionState::controlling) return;
    if (!impl->desktopStarted) {
        impl->startDesktop();
        return;
    }
    // A recreated scene graph can lose support mid-stream. Downgrade within the existing offer.
    auto& caps = impl->view.videoCapabilities;
    if (!caps) return;
    caps->native444Codecs &= hardware.native444Codecs;
    caps->paired444Codecs &= hardware.paired444Codecs;
    caps->hardwareDecoders = hardware.codecs;
    if (impl->view.videoSettingsPending) {
        impl->recheckDecoder = true;
        return;
    }
    const auto current = impl->view.videoSettings;
    if (current.chroma444 && !supportedVideoSettings(*caps, current)) {
        auto fallback = selectVideoPreferences(current, *caps, false, true);
        // A decoder change is not a new connection. Only the user may leave an active private screen.
        fallback.display = current.display;
        fallback.virtualDisplay = current.virtualDisplay;
        requestVideoSettings(fallback);
    }
}

bool Session::needsInitialCapabilities() const
{
    return impl->incoming && impl->desktopStarted && !impl->view.videoCapabilities;
}

void Session::publishVideoCapabilities(VideoCapabilities capabilities)
{
    if (impl->view.state != SessionState::hosting || !impl->desktopStarted) return;
    const bool resumed = impl->view.videoCapabilities.has_value();
    if (resumed && !impl->peerDesktopModes
        && (!impl->view.videoCapabilities->signInOnly || !impl->peerDesktopUpdates || capabilities.signInOnly)) return;
    if (!impl->peerScreenTabs || capabilities.screens.size() > maxPhysicalScreens
        || std::ranges::count(capabilities.screens, true, &ScreenInfo::primary) != 1)
        capabilities.screens.clear();
    session_detail::retainPhysicalScreens(capabilities, impl->view, impl->requestedVideo);
    capabilities.signInOnly &= impl->peerDesktopUpdates;
    capabilities.hardwareCodecs &= impl->peerDecoderFormats;
    capabilities.paired444Codecs &= impl->peerDecoder444 & capabilities.hardwareCodecs;
    capabilities.native444Codecs &= impl->peerNative444Codecs & capabilities.hardwareCodecs;
    capabilities.softwareCodecs &= impl->peerDecoderFormats;
    if (capabilities.resolutions.size() > maxDisplayResolutions)
        capabilities.resolutions.resize(maxDisplayResolutions);
    QJsonArray modes;
    for (const auto resolution : capabilities.resolutions) modes.append(resolutionJson(resolution));
    QJsonObject offer{{"type", "videoCapabilities"}, {"hardware", static_cast<int>(capabilities.hardwareCodecs)},
                       {"software", static_cast<int>(capabilities.softwareCodecs)},
                       {"resumed", resumed}, {"signInOnly", capabilities.signInOnly}, {"desktopModes", impl->peerDesktopModes},
                       {"display", resolutionJson(capabilities.display)}, {"resolutions", modes},
                       {"selectFrameRate", capabilities.canSelectFrameRate},
                       {"selectEncodeSkipping", capabilities.canSelectEncodeSkipping},
                       {"renderLocalCursor", capabilities.canRenderLocalCursor}, {"plainVideo", capabilities.canSelectVideoEncryption},
                       {"chroma444", bool(capabilities.paired444Codecs & codecBit(VideoCodec::h264))},
                       {"paired444", static_cast<int>(capabilities.paired444Codecs & extendedPairedCodecs)},
                       {"hevc444Hardware", bool(capabilities.native444Codecs & codecBit(VideoCodec::hevc))},
                       {"av1High", bool(capabilities.native444Codecs & codecBit(VideoCodec::av1))},
                       {"dxgi", capabilities.canUseDxgi}, {"wgc", capabilities.canUseWgc},
                       {"virtualDisplay", capabilities.canUseVirtualDisplay},
                       {"amfRoi", capabilities.supportsAmfRoi(VideoCodec::h264)},
                       {"amfHevcRoi", capabilities.supportsAmfRoi(VideoCodec::hevc)}};
    if (!capabilities.screens.empty()) offer.insert("screens", session_detail::screenList(capabilities));
    // A device switch can change capture modes or the available GPU. A manual request which is
    // already in flight still owns its result. Never overwrite it with the original preference.
    if (resumed && impl->requestedVideo && !supportedVideoSettings(capabilities, *impl->requestedVideo))
        resolveVideoSettings(false, "Windows 桌面已切换。");
    const bool trayArrived = resumed && impl->initialVideo && impl->initialVideo->capture == CaptureBackend::wgc
        && !impl->view.videoCapabilities->canUseWgc && capabilities.canUseWgc;
    const bool restorePreference = resumed && !capabilities.signInOnly
        && (impl->view.videoCapabilities->signInOnly || trayArrived);
    if (impl->initialVideo && !impl->requestedVideo
        && (!resumed || restorePreference || !supportedVideoSettings(capabilities, impl->view.videoSettings))) {
        if (impl->automaticCodecDecoders) {
            capabilities.hardwareDecoders = *impl->automaticCodecDecoders;
            offer.insert("autoCodec", true);
        }
        const bool retained = impl->view.videoSettings.hasVirtualOutputs() || impl->view.videoSettings.screen.physical();
        const auto selected = selectVideoPreferences(*impl->initialVideo, capabilities,
                                                     impl->automaticCodecDecoders.has_value(), retained);
        const auto settings = videoSettingsJson(selected);
        offer.insert("initialSettings", settings);
        impl->initialNativeOffer = selected.native444 ? std::optional{selected} : std::nullopt;
        if (selected.native444) offer.insert("initialPairedRetry", true);
        recordStreamEvent(true, impl->view.traceId, {{"event", "startup_video"},
            {"requested", videoSettingsJson(*impl->initialVideo)}, {"selected", settings}});
        if (selected != impl->view.videoSettings || (!resumed && retained))
            impl->requestedVideo = selected;
    }
    // Preserve the selected mode if the combined screen list and resolution list exceed one control record.
    if (QJsonDocument(offer).toJson(QJsonDocument::Compact).size() >= maxMessageBytes) {
        const auto selected = impl->requestedVideo.value_or(impl->view.videoSettings).display;
        std::erase_if(capabilities.resolutions, [&](auto mode) { return mode != selected; });
        modes = {};
        for (const auto mode : capabilities.resolutions) modes.append(resolutionJson(mode));
        offer.insert("resolutions", modes);
    }
    impl->sendControl(std::move(offer));
    impl->view.videoCapabilities = std::move(capabilities);
}

void Session::requestVideoEncryption(bool enabled)
{
    if (impl->view.state != SessionState::controlling || impl->view.signInDesktop || impl->view.videoSettingsPending
        || !impl->view.videoCapabilities || !impl->view.videoCapabilities->canSelectVideoEncryption
        || enabled == impl->view.videoEncrypted) return;
    impl->requestedVideoEncryption = enabled;
    impl->view.videoSettingsPending = true;
    impl->view.videoSettingsMessage.clear();
    impl->sendControl({{"type", "videoEncryption"}, {"enabled", enabled}});
}

void Session::requestVideoSettings(VideoSettings settings, bool retryHardware)
{
    if (impl->view.state != SessionState::controlling || impl->view.videoSettingsPending
        || !impl->view.videoCapabilities) return;
    settings.selectChromaPath(*impl->view.videoCapabilities);
    if (!supportedVideoSettings(*impl->view.videoCapabilities, settings)
        || (settings == impl->view.videoSettings && !(retryHardware && settings.preference == EncoderPreference::automatic)))
        return;
    impl->requestedVideo = settings;
    impl->explicitVideoRequest = true;
    impl->view.videoSettingsPending = true;
    impl->view.videoSettingsMessage.clear();
    auto message = videoSettingsJson(settings);
    message.insert("type", "videoSettings");
    if (retryHardware) message.insert("retryHardware", true);
    impl->sendControl(std::move(message));
}

std::optional<VideoSettings> Session::requestedVideoSettings() const
{
    if (impl->view.state != SessionState::hosting) return {};
    return impl->requestedVideo;
}


void Session::confirmVideoChroma(VideoCodec codec, bool chroma444, bool native444, std::wstring error)
{
    auto& session = *impl;
    if (session.view.state != SessionState::controlling || !session.requestedVideo
        || !needsChromaConfirmation(session.view.videoSettings, *session.requestedVideo)
        || session.requestedVideo->codec != codec || session.requestedVideo->chroma444 != chroma444
        || session.requestedVideo->native444 != native444) return;
    session.chromaPresentation = std::move(error);
    session.completeChromaSwitch();
}

void Session::resolveVideoSettings(bool applied, std::string error)
{
    if (impl->view.state != SessionState::hosting || !impl->requestedVideo) return;
    QJsonObject result{{"type", "videoSettingsResult"}, {"applied", applied},
                       {"error", QString::fromStdString(error).left(512)}};
    if (applied) {
        if (impl->peerScreenTabs && screenChanged(impl->view.videoSettings, *impl->requestedVideo))
            result.insert("screenFirstFrame", qint64(std::uint32_t(nextVideoFrameNumber(impl->frameNumber))));
        if (impl->view.videoSettings.localCursor != impl->requestedVideo->localCursor)
            impl->lastCursorHandle = std::numeric_limits<std::uintptr_t>::max();
        impl->view.videoSettings = *impl->requestedVideo;
        if (impl->explicitVideoRequest) {
            impl->initialVideo = impl->view.videoSettings;
            impl->automaticCodecDecoders.reset();
        }
    }
    impl->explicitVideoRequest = false;
    if (impl->initialVideo && !impl->frameNumber) recordStreamEvent(true, impl->view.traceId,
        {{"event", "startup_settings_result"}, {"applied", applied}, {"settings", videoSettingsJson(*impl->requestedVideo)}});
    impl->requestedVideo.reset();
    impl->sendControl(std::move(result));
}

void Session::setVideoPaused(bool paused)
{
    if (impl->view.state != SessionState::controlling || impl->videoPaused == paused) return;
    impl->videoPaused = paused;
    if (paused) impl->stopAudio(true);
    if (!paused && impl->view.recovery == RecoveryStage::restoring)
        impl->reconnect->awaitFrameSince = std::chrono::steady_clock::now();
    if (!paused && impl->chromaConfirmationDeadline != std::chrono::steady_clock::time_point{})
        impl->chromaConfirmationDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    if (!impl->desktopStarted) return;
    if (impl->videoReceiver) while (impl->videoReceiver->takeFrame()) {}
    // Presentation discards queued pictures on minimize. An LTR that was
    // already in flight cannot restart that reference chain.
    impl->waitingForKey = impl->requireIdr = true;
    impl->sendControl({{"type", "videoPause"}, {"paused", paused}});
}
}
