module;
#include <QHostAddress>
#include <QJsonObject>
#include <QSslSocket>

module kivovik.session;

import :state;
import :identity;
import kivovik.audio_transport;
import kivovik.transport;
import std;

namespace kivovik {
using namespace std::chrono_literals;

void Session::setAudioSharing(bool allow)
{
    auto& s = *impl;
    if (allow && (!s.view.listenEnabled || !s.soundDevices)) return;
    if (std::exchange(s.view.audioSharing, allow) == allow) return;
    if (s.view.state != SessionState::hosting || !s.view.audioSupported) return;
    if (!allow) s.stopAudio(false);
    s.sendControl({{"type", "audioPermission"}, {"allowed", allow}});
}

void Session::requestAudio(bool enabled)
{
    auto& s = *impl;
    if (s.view.state != SessionState::controlling || s.reconnect) return;
    if (enabled && (!s.view.audioAllowed || !s.view.audioSupported)) return;
    s.view.audioRequested = enabled;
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
    view.audioMessage = std::move(message);
    if (std::exchange(view.audioReservedBps, 0u) && congestionControl) {
        congestionControl->reserveWireRate(0);
        applyCongestionDecision();
    }
    if (notify && opened && transport && view.audioSupported)
        sendControl({{"type", "audioStop"}, {"id", int(audioSequence)}});
}

void session_detail::Context::updateAudio(Clock::time_point now)
{
    if (!view.audioSupported || !desktopStarted || videoPaused || reconnect) return;
    if (!sound) {
        if (incoming || !view.audioRequested || !view.audioAllowed || !videoReady) return;
        try {
            audioKey = secureRandom(mediaKeyBytes);
            if (audioKey.isEmpty() || audioSequence >= std::numeric_limits<int>::max())
                throw std::runtime_error("Cannot start a new audio key epoch");
            sound.emplace(transport->localAddress().toString().toStdString());
            audioDeadline = now + 3s;
            sendControl({{"type", "audioStart"}, {"id", int(++audioSequence)}, {"port", sound->port()},
                         {"profile", "standard"}, {"key", hexField(audioKey)}});
        } catch (const std::exception&) {
            view.audioRequested = false;
            stopAudio(false, L"无法建立本地音频通道");
        }
        return;
    }

    const auto state = sound->state();
    const bool insufficient = incoming && !congestionControl->reserveWireRate(view.audioReservedBps);
    if (!insufficient && state == audio::LinkState::active) {
        view.audioActive = true;
        return;
    }
    if (!insufficient && state == audio::LinkState::opening && now < audioDeadline) return;
    const bool device = state == audio::LinkState::deviceError;
    if (incoming) {
        sendControl({{"type", "audioUnavailable"}, {"id", int(audioSequence)},
                     {"reason", insufficient ? "budget" : device ? "device" : "udp"}});
    }
    view.audioRequested = false;
    stopAudio(!incoming, insufficient ? L"带宽不足，已暂停声音" :
              device ? L"本机声音设备不可用" : L"音频 UDP 连接失败");
}

void session_detail::Context::audioControl(const QString& type, const QJsonObject& msg)
{
    if (!incoming && type == "audioPermission" && msg.value("allowed").isBool()) {
        view.audioAllowed = msg.value("allowed").toBool();
        if (!view.audioAllowed) {
            view.audioRequested = false;
            stopAudio(false);
        }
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
        if (view.state != SessionState::hosting || !view.listenEnabled || !view.audioSharing
            || !store.value(peerGroup() + desktopPermission).toBool() || videoPaused || !congestionControl) {
            reject("permission");
            return;
        }
        auto secret = decodeHex(msg, "key", mediaKeyBytes);
        if (!validPort || secret.isEmpty() || msg.value("profile") != "standard") {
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
            sound.emplace(transport->localAddress().toString().toStdString());
            const auto reserve = audio::wireRate(sound->ipv6());
            if (!congestionControl->reserveWireRate(reserve)) {
                stopAudio(false, L"带宽不足，已暂停声音");
                reject("budget");
                return;
            }
            view.audioReservedBps = reserve;
            applyCongestionDecision();
            audioDeadline = Clock::now() + 3s;
            sound->start(true, videoRemote(quint16(port)), std::as_bytes(std::span(secret)), *soundDevices);
            sendControl({{"type", "audioReady"}, {"id", id}, {"port", sound->port()},
                         {"profile", "standard"}, {"key", hexField(hostKey)}});
        } catch (const std::exception&) {
            stopAudio(false, L"无法建立音频通道");
            reject("udp");
        }
        return;
    }

    if (unsigned(id) != audioSequence || !sound) return;
    if (type == "audioStop") {
        stopAudio(false);
        view.audioRequested = false;
    } else if (!incoming && type == "audioUnavailable") {
        const auto reason = msg.value("reason").toString();
        view.audioRequested = false;
        stopAudio(false, reason == "permission" ? L"对方未允许共享声音" :
                  reason == "device" ? L"对方声音设备不可用" :
                  reason == "budget" ? L"带宽不足，已暂停声音" : L"音频通道不可用");
    } else if (!incoming && type == "audioReady" && !audioKey.isEmpty()) {
        const auto hostKey = decodeHex(msg, "key", mediaKeyBytes);
        try {
            if (!validPort || hostKey.isEmpty() || msg.value("profile") != "standard")
                throw std::runtime_error("Invalid audio response");
            audioKey.append(hostKey);
            sound->start(false, videoRemote(quint16(port)), std::as_bytes(std::span(audioKey)), *soundDevices);
            audioKey.clear();
        } catch (const std::exception&) {
            view.audioRequested = false;
            stopAudio(true, L"无法建立音频通道");
        }
    }
}
}
