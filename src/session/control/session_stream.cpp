module;
#include <windows.h>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QSslCertificate>

module kivovik.session;

import :state;
import :identity;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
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
            {"directFiles", peerDirectFiles}, {"audio", view.audioSupported}, {"adaptive", view.adaptiveAudio},
            {"clock", peerAudioClock}, {"revision", qint64(view.clipboardRevision)}};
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
    view.clipboardRevision = info.value("revision").toInteger();
    view.audioSupported = peerSystemAudio = info.value("audio").toBool();
    view.audioSharing = true;
    view.adaptiveAudio = info.value("adaptive").toBool();
    peerAudioClock = info.value("clock").toBool();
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
std::uint32_t Session::desktopGeneration() const { return impl->generation; }

void session_detail::Context::resetSource()
{
    hostInputCaptured = false;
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
    if (!desktopFile.isEmpty()) {
        sendControl({{"type", "fileCancel"}, {"id", QString::fromLatin1(desktopFile)}});
        desktopFile.clear();
    }
    stopAudio(false);
    if (receivingClipboard) ignoreClipboardItem = true;
}

void session_detail::Context::updateStream()
{
    auto& state = link->state();
    const auto tick = state.brokerTick.load();
    const auto now = GetTickCount64();
    if (state.closing || (tick && now - tick > 5000)) {
        finish(L"桌面会话已结束。");
        return;
    }
    const auto epoch = state.generation.load();
    if (epoch != generation) {
        if (exchange) exchange->close();
        exchange.reset();
        generation = epoch;
        if (phase == Phase::input) resetSource();
        const auto pid = state.worker.load();
        if (pid && state.session && state.desktop != host::Desktop::waiting) {
            try {
                const bool user = state.desktop == host::Desktop::user;
                exchange = std::make_shared<host::DesktopExchange>(link->workerName(epoch), true, user);
                auto& data = exchange->state();
                data.stream = GetCurrentProcessId();
                data.user = user;
                data.session = state.session.load();
                data.tick = now;
                if (user) {
                    const auto descriptor = QJsonDocument(describePeer()).toJson(QJsonDocument::Compact);
                    if (!sendToWorker(descriptor)) throw std::runtime_error("无法发送桌面会话参数。");
                }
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
        if (data.closing) state.restart = generation;
        if (data.user && !data.closing && phase == Phase::input) readWorker();
        if (!transport) return;
    }
    if (!state.traceReady && !view.traceId.empty()) {
        std::copy_n(view.traceId.data(), std::min(state.trace.size() - 1, view.traceId.size()), state.trace.data());
        state.traceReady = true;
    }
    state.audioActive = view.audioActive;
    if (view.videoSettings.virtualDisplay && !sessionDisplay->active()
        && !(requestedVideo && !requestedVideo->virtualDisplay))
        endByUser(L"虚拟屏布局已失效，已停止共享。");
}
}
