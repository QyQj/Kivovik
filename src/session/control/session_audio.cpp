module;
#include <QHostAddress>
#include <QJsonObject>
#include <QSslSocket>

module kivovik.session;

import :state;
import :stream_log;
import :identity;
import kivovik.audio_transport;
import kivovik.transport;
import std;

namespace kivovik {
using namespace std::chrono_literals;
namespace {
QString profileName(audio::Quality quality)
{
    switch (quality) {
    case audio::Quality::smooth: return QStringLiteral("smooth");
    case audio::Quality::high: return QStringLiteral("high");
    default: return QStringLiteral("standard");
    }
}

std::optional<audio::Quality> readQuality(const QJsonValue& value, bool adaptive)
{
    if (value == "standard") return audio::Quality::standard;
    if (adaptive && value == "smooth") return audio::Quality::smooth;
    if (adaptive && value == "high") return audio::Quality::high;
    return {};
}
}

void Session::selectAudioQuality(audio::Quality quality)
{
    auto& s = *impl;
    if (!s.view.adaptiveAudio || s.view.state != SessionState::controlling || s.reconnect
        || quality > audio::Quality::high || quality == s.view.audioPreference) return;
    s.view.audioPreference = quality;
    s.view.audioQuality = quality;
    if (s.view.audioRequested) {
        s.stopAudio(true);
        requestAudio(true);
    }
}

void Session::setAudioSharing(bool allow)
{
    auto& s = *impl;
    if (allow && (!s.view.listenEnabled || !s.soundDevices)) return;
    if (std::exchange(s.view.audioSharing, allow) == allow) return;
    if (s.view.state != SessionState::hosting || !s.view.audioSupported || s.view.signInDesktop) return;
    if (!allow) s.stopAudio(false);
    s.sendControl({{"type", "audioPermission"}, {"allowed", allow}});
}

void Session::requestAudio(bool enabled)
{
    auto& s = *impl;
    if (s.view.state != SessionState::controlling || s.reconnect) return;
    if (enabled && (!s.view.audioAllowed || !s.view.audioSupported)) return;
    s.audioMuted = !enabled;
    s.view.audioRequested = enabled;
    s.audioRetryDelay = {};
    s.audioRetryAt = {};
    s.view.audioQuality = s.view.adaptiveAudio ? s.view.audioPreference : audio::Quality::standard;
    s.view.audioMessage.clear();
    if (!enabled) s.stopAudio(true);
    else s.updateAudio(Clock::now());
}

void session_detail::Context::stopAudio(bool notify, std::wstring message)
{
    const bool opened = sound.has_value();
    sound.reset();
    audioKey.clear();
    view.audioActive = false;
    view.audioPlaying = false;
    view.audioParity = 0;
    view.audioSync.reset();
    view.audioOffsetMs.reset();
    view.audioBufferMs = view.audioCorrectionPpm = 0;
    view.audioWireKbps = 0;
    view.audioSettled = view.audioMissing = view.audioRecovered = view.audioPlcMs = 0;
    view.audioLate = view.audioUnderruns = 0;
    audioHealthySince = audioSampleAt = lastAudioMark = {};
    lastAudioBytes = 0;
    audioMetrics = {};
    audioAdaptation.reset();
    view.audioMessage = std::move(message);
    if (std::exchange(view.audioReservedBps, 0u) && congestionControl) {
        congestionControl->reserveWireRate(0);
        applyCongestionDecision();
    }
    if (notify && opened && transport && view.audioSupported)
        sendControl({{"type", "audioStop"}, {"id", int(audioSequence)}});
}

void session_detail::Context::restartAudio(audio::Quality quality)
{
    sendControl({{"type", "audioRestart"}, {"id", int(audioSequence)}, {"profile", profileName(quality)}});
    stopAudio(false);
}

void session_detail::Context::updateAudio(Clock::time_point now)
{
    if (!view.audioSupported || !desktopStarted || videoPaused || reconnect) return;
    if (!sound) {
        if (incoming || !view.audioRequested || !view.audioAllowed || !videoReady || now < audioRetryAt) return;
        if (!view.adaptiveAudio) view.audioQuality = audio::Quality::standard;
        if (audioSequence >= std::numeric_limits<int>::max()) {
            view.audioRequested = false;
            stopAudio(false, L"音频流编号已用尽，请重新连接桌面");
            return;
        }
        try {
            audioKey = secureRandom(mediaKeyBytes);
            if (audioKey.isEmpty()) throw std::runtime_error("Audio key generation failed");
            sound.emplace(localAddress().toString().toStdString());
            audioDeadline = now + 3s;
            sendControl({{"type", "audioStart"}, {"id", int(++audioSequence)}, {"port", sound->port()},
                         {"profile", profileName(view.audioQuality)}, {"preferred", profileName(view.audioPreference)},
                         {"key", hexField(audioKey)}});
        } catch (const std::exception&) {
            retryAudio(false, "open");
        }
        return;
    }

    const auto state = sound->state();
    bool insufficient = false;
    if (incoming) {
        insufficient = !adjustAudio(now);
        if (!sound) return; // A new profile needs a fresh TLS exchange.
    } else {
        sampleAudio(now);
    }
    if (!insufficient && state == audio::LinkState::active) {
        if (!view.audioActive) audioHealthySince = now;
        if (now - audioHealthySince >= 3s) audioRetryDelay = {};
        view.audioActive = true;
        view.audioMessage.clear();
        return;
    }
    if (!insufficient && state == audio::LinkState::opening && now < audioDeadline) return;
    const bool device = state == audio::LinkState::deviceChanged || state == audio::LinkState::deviceError;
    QString reason = "udp";
    if (insufficient) reason = "budget";
    else if (device) reason = "device";
    else if (state == audio::LinkState::interrupted) reason = "interrupted";
    else if (state == audio::LinkState::opening) reason = "open";
    else if (state == audio::LinkState::timeout) reason = "timeout";
    if (!incoming) {
        retryAudio(true, reason);
        return;
    }
    recordStreamEvent(true, view.traceId, {{"event", "audio_failure"}, {"audioStream", int(audioSequence)},
        {"reason", reason}});
    if (view.adaptiveAudio && !insufficient) {
        sendControl({{"type", "audioRetry"}, {"id", int(audioSequence)}, {"device", device}});
    } else {
        sendControl({{"type", "audioUnavailable"}, {"id", int(audioSequence)},
                     {"reason", insufficient ? "budget" : device ? "device" : "udp"}});
    }
    stopAudio(false, insufficient ? L"带宽不足，已暂停声音" :
              device ? L"本机声音设备不可用" : L"音频 UDP 连接失败");
}

void session_detail::Context::applyAudioPermission(bool allowed)
{
    if (view.audioAllowed == allowed) return;
    view.audioAllowed = allowed;
    view.audioRequested = allowed && !audioMuted;
    audioRetryAt = {};
    audioRetryDelay = {};
    if (!allowed) stopAudio(false);
}

void session_detail::Context::audioControl(const QString& type, const QJsonObject& msg)
{
    if (!incoming && type == "audioPermission" && msg.value("allowed").isBool()) {
        applyAudioPermission(msg.value("allowed").toBool());
        return;
    }
    const int id = msg.value("id").toInt();
    if (id <= 0 || !desktopStarted) return;
    const int port = msg.value("port").toInt();
    const bool validPort = port > 0 && port <= 65535;
    if (incoming && type == "audioStart" && unsigned(id) > audioSequence) {
        const auto reject = [&](const char* reason) {
            sendControl({{"type", "audioUnavailable"}, {"id", id}, {"reason", reason}});
        };
        if (view.state != SessionState::hosting || view.signInDesktop || !view.listenEnabled || !view.audioSharing
            || (!inStream() && !store.value(peerGroup() + desktopPermission).toBool()) || videoPaused || !congestionControl) {
            reject("permission");
            return;
        }
        auto secret = decodeHex(msg, "key", mediaKeyBytes);
        auto quality = readQuality(msg.value("profile"), view.adaptiveAudio);
        const auto preferred = view.adaptiveAudio ? readQuality(msg.value("preferred"), true) : quality;
        if (!validPort || secret.isEmpty() || !quality || !preferred || *quality > *preferred) {
            reject("format");
            return;
        }
        stopAudio(false);
        audioSequence = unsigned(id);
        try {
            // Both endpoints contribute fresh entropy even if a peer repeats its key.
            const auto hostKey = secureRandom(mediaKeyBytes);
            if (hostKey.isEmpty()) throw std::runtime_error("Audio key generation failed");
            secret.append(hostKey);
            sound.emplace(localAddress().toString().toStdString());
            hostAudioTarget = *preferred;
            view.audioQuality = *quality;
            auto reserve = audio::wireRate(sound->ipv6(), view.audioQuality);
            while (!congestionControl->reserveWireRate(reserve)) {
                if (view.adaptiveAudio && view.audioQuality > audio::Quality::smooth) {
                    view.audioQuality = audio::Quality(std::to_underlying(view.audioQuality) - 1);
                    reserve = audio::wireRate(sound->ipv6(), view.audioQuality);
                    continue;
                }
                stopAudio(false, L"带宽不足，已暂停声音");
                reject("budget");
                return;
            }
            view.audioReservedBps = reserve;
            applyCongestionDecision();
            audioDeadline = Clock::now() + 3s;
            sound->start(true, videoRemote(quint16(port)), std::as_bytes(std::span(secret)), *soundDevices,
                         view.audioQuality, view.adaptiveAudio);
            sendControl({{"type", "audioReady"}, {"id", id}, {"port", sound->port()},
                         {"profile", profileName(view.audioQuality)}, {"key", hexField(hostKey)}});
        } catch (const std::exception&) {
            stopAudio(false, L"无法建立音频通道");
            reject("udp");
        }
        return;
    }

    if (unsigned(id) != audioSequence || !sound) return;
    if (type == "audioMark" && !incoming && view.audioSync) {
        const auto frame = msg.value("frame").toInteger();
        const auto sample = msg.value("sample").toInteger(-1);
        if (frame > 0 && std::in_range<std::uint32_t>(frame) && sample >= 0)
            view.audioSync->mark(std::uint32_t(frame), sample, Clock::now());
        return;
    }
    if (type == "audioRestart" && !incoming && view.adaptiveAudio && view.audioRequested) {
        const auto quality = readQuality(msg.value("profile"), true);
        if (!quality || *quality > view.audioPreference || *quality == view.audioQuality) return;
        stopAudio(false);
        view.audioQuality = *quality;
    } else if (type == "audioRetry" && !incoming && view.adaptiveAudio && view.audioRequested) {
        retryAudio(false, peerAudioClock && msg.value("device").toBool() ? "device" : "peer");
    } else if (type == "audioStop") {
        stopAudio(false);
        view.audioRequested = false;
    } else if (!incoming && type == "audioUnavailable") {
        const auto reason = msg.value("reason").toString();
        if (reason == "udp" || reason == "device" || reason == "budget") {
            retryAudio(false, reason);
            return;
        }
        view.audioRequested = false;
        stopAudio(false, reason == "permission" ? L"对方未允许共享声音" : L"音频通道不可用");
    } else if (!incoming && type == "audioReady" && !audioKey.isEmpty()) {
        const auto hostKey = decodeHex(msg, "key", mediaKeyBytes);
        const auto quality = readQuality(msg.value("profile"), view.adaptiveAudio);
        if (!validPort || hostKey.isEmpty() || !quality || *quality > view.audioQuality) {
            view.audioRequested = false;
            stopAudio(true, L"音频通道参数无效");
            return;
        }
        try {
            audioKey.append(hostKey);
            view.audioQuality = *quality;
            sound->start(false, videoRemote(quint16(port)), std::as_bytes(std::span(audioKey)), *soundDevices,
                         view.audioQuality, view.adaptiveAudio);
            if (peerAudioClock) view.audioSync = std::make_shared<AudioSync>();
            audioKey.clear();
        } catch (const std::exception&) {
            retryAudio(true, "open");
        }
    }
}
}
