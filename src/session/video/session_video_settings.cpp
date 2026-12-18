module;
#include <winsock2.h>
#include <windows.h>
#include <timeapi.h>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonObject>
#include <QSslSocket>
#include <QUuid>

module kivovik.session;

import :state;
import :identity;
import :stream_log;
import kivovik.stream_transport;
import std;

namespace kivovik {

namespace {
constexpr qsizetype maxDisplayResolutions = 128;

constexpr auto extendedPairedCodecs = codecBit(VideoCodec::hevc) | codecBit(VideoCodec::av1);

bool needsChromaConfirmation(const VideoSettings& current, const VideoSettings& requested)
{
    return current.chroma444 != requested.chroma444 || current.nativeHevc444 != requested.nativeHevc444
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
    const auto chroma444 = message.value("chroma444");
    const int capture = message.contains("capture") ? message.value("capture").toInt(-1) : std::to_underlying(CaptureBackend::wgc);
    if (display && roi.isBool() && (!message.contains("localCursor") || localCursor.isBool())
        && (chroma444.isUndefined() || chroma444.isBool())
        && bitrate >= minVideoBitrate && bitrate <= maxVideoBitrate
        && codec >= 0 && codec <= std::to_underlying(VideoCodec::av1)
        && mode >= 0 && mode <= std::to_underlying(EncoderPreference::software)
        && capture >= 0 && capture <= std::to_underlying(CaptureBackend::dxgi)) {
        const VideoSettings settings{static_cast<std::uint32_t>(bitrate), *display,
                                     static_cast<VideoCodec>(codec), static_cast<EncoderPreference>(mode),
                                     localCursor.toBool(), frameRate, chroma444.toBool(),
                                     static_cast<CaptureBackend>(capture), roi.toBool()};
        if (validVideoSettings(settings) && (*display == DisplayResolution{} || validVideoSize(display->width, display->height)))
            return settings;
    }
    return {};
}

QJsonObject videoSettingsJson(const VideoSettings& settings)
{
    return {{"bitrate", static_cast<qint64>(settings.bitrate)},
            {"display", resolutionJson(settings.display)}, {"codec", std::to_underlying(settings.codec)},
            {"mode", std::to_underlying(settings.preference)}, {"frameRate", settings.frameRate},
            {"localCursor", settings.localCursor}, {"chroma444", settings.chroma444},
            {"capture", std::to_underlying(settings.capture)},
            {"roiEnabled", settings.roiEnabled}};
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
        if (view.videoSettings.localCursor != requestedVideo->localCursor) view.cursor.reset();
        view.videoSettings = *requestedVideo;
    }
    requestedVideo.reset();
    chromaConfirmationDeadline = {};
    chromaPresentation.reset();
    view.videoSettingsPending = false;
    if (!applied) view.videoSettingsMessage = L"未能应用画面设置，已请求恢复原设置。";
    if (!applied && !reason.empty()) view.videoSettingsMessage += L" " + std::move(reason);
}

void session_detail::Context::completeChromaSwitch()
{
    if (!chromaPresentation || chromaConfirmationDeadline == Clock::time_point{}) return;
    const bool applied = chromaPresentation->empty();
    if (!applied) {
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
        if (enabled == view.videoEncrypted || !view.videoCapabilities
            || !view.videoCapabilities->canSelectVideoEncryption) return false;
        videoSender->setEncrypted(enabled);
        view.videoEncrypted = enabled;
        sendControl({{"type", "videoEncryptionResult"}, {"enabled", enabled}});
        return true;
    }
    if (type == "videoEncryptionResult" && !incoming && requestedVideoEncryption.has_value()
        && message.value("enabled").isBool() && message.value("enabled").toBool() == *requestedVideoEncryption) {
        view.videoEncrypted = *requestedVideoEncryption;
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
        peerDecoder444 = message.value("decode444").toBool();
        if (message.contains("preferences")) {
            initialVideo = readVideoSettings(message.value("preferences").toObject());
            if (!initialVideo) return false;
            if (message.contains("autoCodecDecoders")) {
                const auto hardware = message.value("autoCodecDecoders").toInt(-1);
                if (hardware < 0 || (hardware & ~formats)) return false;
                automaticCodecDecoders = static_cast<std::uint32_t>(hardware);
            }
        }
        desktopStarted = true;
        setHostTimerResolution(true);
        return true;
    }
    if (type == "videoCapabilities" && view.state == SessionState::controlling && desktopStarted
        && !view.videoCapabilities) {
        const auto display = readResolution(message.value("display"));
        const auto modes = message.value("resolutions").toArray();
        const int hardware = message.value("hardware").toInt(-1);
        const int software = message.value("software").toInt(-1);
        if (!display || !message.value("resolutions").isArray() || modes.size() > maxDisplayResolutions
            || hardware < 0 || hardware > static_cast<int>(allVideoCodecs)
            || software < 0 || software > static_cast<int>(allVideoCodecs)) return false;
        VideoCapabilities caps{*display, {}, static_cast<std::uint32_t>(hardware) & decoderFormats,
                                static_cast<std::uint32_t>(software) & decoderFormats,
                                message.value("renderLocalCursor").toBool(),
                                message.value("plainVideo").toBool(), message.value("selectFrameRate").toBool(),
                                hardwareDecoders.chroma444 && message.value("chroma444").toBool(), message.value("dxgi").toBool(),
                                message.value("amfRoi").toBool(), hardwareDecoders.codecs};
        for (const auto& value : modes) {
            const auto mode = readResolution(value);
            if (!mode || *mode == DisplayResolution{}) return false;
            caps.resolutions.push_back(*mode);
        }
        if (message.contains("initialSettings")) {
            const auto selected = readVideoSettings(message.value("initialSettings").toObject());
            const bool automatic = message.value("autoCodec").toBool();
            if (!initialVideo || !selected || (automatic && !automaticCodecDecoders)
                || *selected != selectVideoPreferences(*initialVideo, caps, automatic)) return false;
            // Older hosts ignore autoCodecDecoders. Apply the local default once their first settings settle.
            view.initialVideoNegotiated = !automaticCodecDecoders || automatic;
            if (!automaticCodecDecoders && initialVideo->codec != selected->codec)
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
            const bool retryHardware = settings.preference == EncoderPreference::automatic
                && message.value("retryHardware").toBool();
            if (settings == view.videoSettings && !retryHardware)
                sendControl({{"type", "videoSettingsResult"}, {"applied", true}});
            else requestedVideo = settings;
            return true;
        }
        sendControl({{"type", "videoSettingsResult"}, {"applied", false}});
        return true;
    }
    if (type == "videoSettingsResult" && view.state == SessionState::controlling && requestedVideo
        && message.value("applied").isBool()) {
        const bool applied = message.value("applied").toBool();
        if (applied && requestedVideo->chroma444 != view.videoSettings.chroma444) {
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
        if (!message.value("applied").toBool()) view.videoSettingsMessage += L" 被控端拒绝恢复原设置。";
        return true;
    }
    return false;
}

stream::UdpTransportConfig session_detail::Context::videoConfig(const QByteArray& key) const
{
    const std::span bytes(reinterpret_cast<const std::byte*>(key.constData()), static_cast<std::size_t>(key.size()));
    return {transport->localAddress().toString().toStdString(), stream::deriveSessionKeys(bytes), static_cast<std::uint32_t>(maxDesktopFrameBytes)};
}

stream::UdpPeer session_detail::Context::videoRemote(quint16 port) const
{
    return {transport->peerAddress().toString().toStdString(), port};
}

void session_detail::Context::startActiveSession()
{
    timerPeriodActive = timeBeginPeriod(1) == TIMERR_NOERROR;
    view.state = incoming ? SessionState::hosting : SessionState::controlling;
    view.message = incoming ? L"正在共享主显示器，对端可控制键鼠并传输文件。" : L"已连接。";
    if (!incoming) {
        desktopStarted = true;
        videoSampleStart = Clock::now();
        startTrace(QUuid::createUuid());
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
        QJsonObject start{{"type", "desktopStart"}, {"decoders", static_cast<int>(decoderFormats)}, {"decode444", hardwareDecoders.chroma444},
                     {"port", videoReceiver->localPort()}, {"mediaKeys", hexField(key)}, {"traceId", QString::fromStdString(view.traceId)}};
        if (initialVideo) start.insert("preferences", videoSettingsJson(*initialVideo));
        if (automaticCodecDecoders) start.insert("autoCodecDecoders", static_cast<int>(*automaticCodecDecoders));
        sendControl(std::move(start));
    }
}

void Session::setDecoderCapabilities(std::uint32_t formats, HardwareDecoderCapabilities hardware)
{
    impl->decoderFormats = (formats & allVideoCodecs) | codecBit(VideoCodec::h264);
    hardware.codecs &= impl->decoderFormats;
    impl->hardwareDecoders = hardware;
}

bool Session::needsInitialCapabilities() const
{
    return impl->incoming && impl->desktopStarted && !impl->view.videoCapabilities;
}

void Session::publishVideoCapabilities(VideoCapabilities capabilities)
{
    if (impl->view.state != SessionState::hosting || !impl->desktopStarted || impl->view.videoCapabilities) return;
    capabilities.hardwareCodecs &= impl->peerDecoderFormats;
    capabilities.chroma444 &= impl->peerDecoder444;
    capabilities.softwareCodecs &= impl->peerDecoderFormats;
    if (capabilities.resolutions.size() > maxDisplayResolutions)
        capabilities.resolutions.resize(maxDisplayResolutions);
    QJsonArray modes;
    for (const auto resolution : capabilities.resolutions) modes.append(resolutionJson(resolution));
    QJsonObject offer{{"type", "videoCapabilities"}, {"hardware", static_cast<int>(capabilities.hardwareCodecs)},
                       {"software", static_cast<int>(capabilities.softwareCodecs)},
                       {"display", resolutionJson(capabilities.display)}, {"resolutions", modes},
                 {"selectFrameRate", capabilities.canSelectFrameRate},
                       {"renderLocalCursor", capabilities.canRenderLocalCursor}, {"plainVideo", capabilities.canSelectVideoEncryption},
                       {"chroma444", capabilities.chroma444}, {"dxgi", capabilities.canUseDxgi},
                        {"amfRoi", capabilities.canUseAmfRoi}};
    if (impl->initialVideo) {
        if (impl->automaticCodecDecoders) {
            capabilities.hardwareDecoders = *impl->automaticCodecDecoders;
            offer.insert("autoCodec", true);
        }
        const auto selected = selectVideoPreferences(*impl->initialVideo, capabilities,
                                                     impl->automaticCodecDecoders.has_value());
        const auto settings = videoSettingsJson(selected);
        offer.insert("initialSettings", settings);
        recordStreamEvent(true, impl->view.traceId, {{"event", "startup_video"},
            {"requested", videoSettingsJson(*impl->initialVideo)}, {"selected", settings}});
        if (selected != impl->view.videoSettings) impl->requestedVideo = selected;
    }
    impl->sendControl(std::move(offer));
    impl->view.videoCapabilities = std::move(capabilities);
}

void Session::requestVideoEncryption(bool enabled)
{
    if (impl->view.state != SessionState::controlling || impl->view.videoSettingsPending
        || !impl->view.videoCapabilities || !impl->view.videoCapabilities->canSelectVideoEncryption
        || enabled == impl->view.videoEncrypted) return;
    impl->requestedVideoEncryption = enabled;
    impl->view.videoSettingsPending = true;
    impl->view.videoSettingsMessage.clear();
    impl->sendControl({{"type", "videoEncryption"}, {"enabled", enabled}});
}

void Session::requestVideoSettings(VideoSettings settings, bool retryHardware)
{
    if (impl->view.state != SessionState::controlling || impl->view.videoSettingsPending || !impl->view.videoCapabilities
        || !supportedVideoSettings(*impl->view.videoCapabilities, settings)
        || (settings == impl->view.videoSettings && !(retryHardware && settings.preference == EncoderPreference::automatic)))
        return;
    impl->requestedVideo = settings;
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


void Session::confirmVideoChroma(VideoCodec codec, bool chroma444, bool nativeHevc444, std::wstring error)
{
    auto& session = *impl;
    if (session.view.state != SessionState::controlling || !session.requestedVideo
        || !needsChromaConfirmation(session.view.videoSettings, *session.requestedVideo)
        || session.requestedVideo->codec != codec || session.requestedVideo->chroma444 != chroma444
        || session.requestedVideo->nativeHevc444 != nativeHevc444) return;
    session.chromaPresentation = std::move(error);
    session.completeChromaSwitch();
}

void Session::resolveVideoSettings(bool applied, std::string error)
{
    if (impl->view.state != SessionState::hosting || !impl->requestedVideo) return;
    if (applied) {
        if (impl->view.videoSettings.localCursor != impl->requestedVideo->localCursor)
            impl->lastCursorHandle = std::numeric_limits<std::uintptr_t>::max();
        impl->view.videoSettings = *impl->requestedVideo;
    }
    if (impl->initialVideo && !impl->frameNumber) recordStreamEvent(true, impl->view.traceId,
        {{"event", "startup_settings_result"}, {"applied", applied}, {"settings", videoSettingsJson(*impl->requestedVideo)}});
    impl->requestedVideo.reset();
    impl->sendControl({{"type", "videoSettingsResult"}, {"applied", applied},
                       {"error", QString::fromStdString(error).left(512)}});
}

void Session::setVideoPaused(bool paused)
{
    if (impl->view.state != SessionState::controlling || !impl->desktopStarted || impl->videoPaused == paused) return;
    impl->videoPaused = paused;
    if (impl->videoReceiver) while (impl->videoReceiver->takeFrame()) {}
    impl->waitingForKey = true;
    impl->sendControl({{"type", "videoPause"}, {"paused", paused}});
}
}
