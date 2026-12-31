module;
#include <windows.h>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSslCertificate>

module kivovik.session;

import :state;
import :stream_log;
import :identity;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
import kivovik.user_exchange;
import kivovik.session_display;
import kivovik.sign_in;
import kivovik.stream_transport;
import std;

namespace kivovik {
using namespace std::chrono_literals;

QJsonObject session_detail::Context::describePeer() const
{
    return {{"local", localAddress().toString()}, {"peer", peerAddress().toString()},
            {"certificate", QString::fromLatin1(peerCertificate().toDer().toBase64())},
            {"name", QString::fromStdWString(view.peerName)}, {"clipboard", peerClipboard},
            {"directFiles", peerDirectFiles}, {"fileDrag", peerFileDrag}, {"audio", view.audioSupported}, {"adaptive", view.adaptiveAudio},
            {"upgradeWait", peerUpgradeWait}, {"clock", peerAudioClock}, {"revision", qint64(view.clipboardRevision)}};
}

bool session_detail::Context::readPeer(const QJsonObject& info)
{
    const auto address = [](const QHostAddress& ip) {
        return ip.protocol() == QAbstractSocket::IPv4Protocol && ip != QHostAddress::AnyIPv4
            && ip != QHostAddress::Broadcast && !ip.isMulticast();
    };
    forwardedLocal = QHostAddress(info.value("local").toString());
    forwardedPeer = QHostAddress(info.value("peer").toString());
    forwardedCertificate = QSslCertificate(QByteArray::fromBase64(info.value("certificate").toString().toLatin1()), QSsl::Der);
    if (!address(forwardedLocal) || !address(forwardedPeer) || forwardedCertificate.isNull()) return false;
    remoteFingerprint = sha256(forwardedCertificate.toDer());
    remoteId = remoteFingerprint.toHex();
    incoming = true;
    view.listenEnabled = true;
    view.peerName = info.value("name").toString().toStdWString();
    peerClipboard = info.value("clipboard").toBool();
    peerDirectFiles = peerClipboard && info.value("directFiles").toBool();
    peerFileDrag = peerDirectFiles && info.value("fileDrag").toBool();
    view.clipboardRevision = info.value("revision").toInteger();
    view.audioSupported = peerSystemAudio = info.value("audio").toBool();
    view.audioSharing = true;
    view.adaptiveAudio = info.value("adaptive").toBool();
    peerAudioClock = info.value("clock").toBool();
    peerUpgradeWait = info.value("upgradeWait").toBool();
    return !view.peerName.empty();
}

void Session::attachStream(sign_in::DesktopClient& client)
{
    auto& s = *impl;
    if (!s.inStream() || sign_in::currentSession()) throw std::runtime_error("无效的串流上下文。");
    s.link = std::make_shared<host::ConnectionLink>(s.ticket);
    auto& state = s.link->state();
    for (int i = 0; !state.stream && i < 100; ++i) Sleep(10);
    if (state.stream != GetCurrentProcessId() || !s.link->live()) throw std::runtime_error("串流进程标识无效。");
    auto* local = new QLocalSocket(&s);
    local->setReadBufferSize(256 * 1024);
    local->connectToServer("Kivovik.Stream." + QString::fromStdWString(s.ticket));
    ULONG pid{};
    if (!local->waitForConnected(3000)
        || !GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(local->socketDescriptor()), &pid)
        || pid != state.service) throw std::runtime_error("无法确认远程连接服务。");
    while (!local->canReadLine() && local->bytesAvailable() < 16384 && local->waitForReadyRead(3000)) {}
    if (!local->canReadLine() || !s.readPeer(QJsonDocument::fromJson(local->readLine(16384)).object()))
        throw std::runtime_error("远程设备信息无效。");
    s.transport = local;
    QObject::connect(local, &QLocalSocket::readyRead, &s, [&s] { s.readControl(); });
    QObject::connect(local, &QLocalSocket::disconnected, &s, [&s] { s.finish(L"远程连接已关闭。"); });
    s.sessionDisplay = std::make_shared<sign_in::SessionDisplay>(s.link);
    s.desktopClient = &client;
    client.bind(s.link);
    for (int retry = 0; !state.generation && retry < 50; ++retry) Sleep(10);
    s.updateStream();
    if (!s.transport) return;
    s.beginHosting(client.required());
    s.readControl();
}

std::shared_ptr<sign_in::SessionDisplay> Session::sessionDisplay() const { return impl->sessionDisplay; }
std::uint32_t Session::desktopGeneration() const { return impl->sourceRevision; }

void session_detail::Context::resetSource()
{
    hostInputCaptured = false;
    detector.reset(Clock::now());
    pointerLayout.reset();
    clearFileDrag();
    releaseHeldInput();
    if (keepDesktopInput) {
        sourcePending = true;
        publishSignIn();
    } else if (remoteCaptured) {
        releaseRemoteInput(InputReleaseReason::requested);
    }
    if (videoSender) videoSender->discardForRecovery();
    recoveryRequest = stream::LossRecoverPayload{};
    ltrMarks = {};
    confirmedFrameId = 0;
    lastCursorHandle = std::numeric_limits<std::uintptr_t>::max();
    stopAudio(false);
}

void session_detail::Context::detachTray()
{
    link->state().trayGeneration = 0;
    if (userExchange) userExchange->state().closing = true;
    if (trayVideo) trayVideo->close();
    userExchange.reset();
    trayVideo.reset();
    if (std::exchange(trayReady, false)) {
        desktopClient->setTray({});
        ++sourceRevision;
    }
    if (receivingClipboard) ignoreClipboardItem = true;
    cancelDesktopFiles();
}

void session_detail::Context::updateTray(std::uint64_t now)
{
    auto& state = link->state();
    const auto pid = state.userProcess.load();
    if (userExchange && (userExchange->state().process != pid || userExchange->state().closing))
        detachTray();
    if (!pid) return;
    if (!userExchange) {
        try {
            const auto name = std::format(L"{}.{}", state.trayTicket.data(), ++nextTray);
            userExchange = std::make_unique<host::UserExchange>(name, true);
            auto& channel = userExchange->state();
            channel.session = exchange->state().session;
            channel.tick = now;
            channel.process = pid;
            const auto descriptor = QJsonDocument(describePeer()).toJson(QJsonDocument::Compact);
            if (!sendToWorker(&channel, descriptor)) throw std::runtime_error("无法发送托盘会话参数。");
            trayVideo = std::make_shared<host::DesktopExchange>(name, true, true);
            auto& video = trayVideo->state();
            video.stream = GetCurrentProcessId();
            video.session = channel.session;
            video.user = true;
            video.tick = now;
            video.worker = pid;
            // Publish only after both mappings and the peer descriptor are ready.
            state.trayGeneration = nextTray;
        } catch (const std::exception& error) {
            qWarning("Cannot create tray channel: %s", error.what());
            detachTray();
            return;
        }
    }
    userExchange->state().tick = now;
    auto& video = trayVideo->state();
    video.tick = now;
    const bool ready = video.ready && !video.closing;
    if (ready != trayReady && (!ready || !requestedVideo)) {
        trayReady = ready;
        desktopClient->setTray(ready ? trayVideo : nullptr);
        ++sourceRevision;
    }
    if (phase == Phase::input) readWorker(userExchange->state());
}

void session_detail::Context::updateStream()
{
    auto& state = link->state();
    const auto tick = state.brokerTick.load();
    const auto now = GetTickCount64();
    if (!state.traceReady && !view.traceId.empty()) {
        std::copy_n(view.traceId.data(), std::min(state.trace.size() - 1, view.traceId.size()), state.trace.data());
        state.traceReady = true;
    }
    const auto request = state.endRequest.load();
    if (request == host::EndRequest::upgrade) return beginUpgrade();
    // The desktop broker can observe a disabled listener before the listener itself.
    if (request == host::EndRequest::disconnect || (state.closing && !sign_in::bootEnabled()))
        return endByUser(L"已结束远控。");
    if (state.closing || (tick && now - tick > 5000)) {
        finish(L"桌面会话已结束。");
        return;
    }
    const auto epoch = state.generation.load();
    if (epoch != generation) {
        if (exchange) exchange->close();
        exchange.reset();
        detachTray();
        ++sourceRevision;
        generation = epoch;
        if (phase == Phase::input) resetSource();
        const auto pid = state.worker.load();
        if (pid && state.session && state.desktop != host::Desktop::waiting) {
            try {
                const bool user = state.desktop == host::Desktop::user;
                exchange = std::make_shared<host::DesktopExchange>(link->workerName(epoch), true);
                auto& data = exchange->state();
                data.stream = GetCurrentProcessId();
                data.user = user;
                data.session = state.session.load();
                data.tick = now;
                data.worker = pid;
            } catch (const std::exception& error) {
                finish(QString::fromUtf8(error.what()).toStdWString());
                return;
            }
        }
        desktopClient->switchTo(exchange, epoch);
        soundDevices = desktopClient->devices();
    }
    if (exchange) {
        auto& data = exchange->state();
        data.tick = now;
        if (!data.user && host::canResumeUserDesktop(state.desktop, data.target,
                state.session == data.session && state.worker == data.worker.load() && state.generation == epoch, data.closing)) {
            // Invalidate old requests and input before exposing ordinary-desktop
            // features. A fresh independent frame resumes the existing grant.
            if (phase == Phase::input) resetSource();
            data.presented = false;
            data.user = true;
            desktopClient->switchTo(exchange, epoch);
            ++sourceRevision;
            recordStreamEvent(true, view.traceId, {{"event", "desktop_unlocked"},
                {"generation", int(generation)}, {"atUs", udpTimings ? udpTimings->us(Clock::now()) : -1}});
        }
        host::DesktopNotice notice;
        while (data.desktops.pop(notice)) {
            const auto name = notice.target == host::DesktopTarget::winlogon ? "Winlogon"
                : notice.target == host::DesktopTarget::none ? "Unavailable" : "Default";
            const auto us = udpTimings ? udpTimings->us(notice.changed) : -1;
            recordStreamEvent(true, view.traceId, {{"event", "capture_desktop"},
                {"desktop", name}, {"signIn", notice.target != host::DesktopTarget::user}, {"atUs", us}, {"error", int(notice.error)},
                {"ready", data.ready.load()}, {"generation", int(generation)}});
        }
        DxgiObservation sample;
        while (data.dxgi.pop(sample)) {
            const auto us = udpTimings ? udpTimings->us(sample.acquired) : -1;
            if (sample.presentUs) {
                if (udpTimings) udpTimings->add("dxgi_image", us, sample.presentUs, sample.accumulated, generation);
            } else {
                recordStreamEvent(true, view.traceId, {{"event", "dxgi_duplication"}, {"atUs", us},
                    {"generation", int(generation)}, {"result", qint64(std::uint32_t(sample.result))}});
            }
        }
        if (const auto skipped = data.skippedDxgi.exchange(0))
            recordStreamEvent(true, view.traceId, {{"event", "dxgi_skipped"}, {"count", int(skipped)}});
        if (const auto error = data.playbackError.exchange(0))
            recordStreamEvent(true, view.traceId, {{"event", "desktop_input_error"},
                {"generation", int(generation)}, {"signIn", !data.user}, {"error", int(error)}});
        if (data.closing) state.restart = generation;
        if (data.user && !data.closing) updateTray(now);
        if (pendingDesktopRead && !userExchange) {
            pendingDesktopRead = false;
            readControl();
        }
        if (!transport) return;
    }
    state.audioActive = view.audioActive;
    // A pending mode change keeps the session alive while the capture thread waits for verification.
    if (view.videoSettings.hasVirtualOutputs() && !sessionDisplay->active(true)
        && !(requestedVideo && !requestedVideo->hasVirtualOutputs()))
        endByUser(L"虚拟屏布局已失效，已停止共享。");
}
}
