module;
#include <windows.h>
#include <QBuffer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslSocket>
#include <QtEndian>

module kivovik.session;

import :state;
import kivovik.user_exchange;
import kivovik.sign_in;
import std;

namespace kivovik {
namespace {
bool queueRecord(auto& ring, const QByteArray& bytes)
{
    if (bytes.isEmpty() || bytes.size() > host::maxRecord) return false;
    host::DesktopRecord record{};
    record.size = std::uint32_t(bytes.size());
    std::memcpy(record.data.data(), bytes.constData(), bytes.size());
    return ring.push(record);
}
}

void Session::attachDesktop()
{
    auto& s = *impl;
    if (!s.inDesktop() || !sign_in::bootOwner()
        || sign_in::stateOf(sign_in::currentSession()) != sign_in::SessionState::unlocked)
        throw std::runtime_error("用户桌面不可用。");
    s.userExchange = host::UserExchange::join(s.ticket);
    auto& data = s.userExchange->state();
    host::DesktopRecord peer{};
    if (data.session != sign_in::currentSession() || !data.toUser.pop(peer) || peer.size > host::maxRecord
        || !s.readPeer(QJsonDocument::fromJson(QByteArray(peer.data.data(), peer.size)).object()))
        throw std::runtime_error("用户桌面的连接信息无效。");
    // File sockets use the signed-in user's identity, never a SYSTEM file handle.
    s.tls = new QSslSocket(&s);
    s.configureTls(s.tls);
    s.transport = new QBuffer(&s);
    s.phase = Phase::input;
    s.view.state = SessionState::hosting;
    s.view.clipboardSession = s.peerClipboard ? s.nextClipboardSession++ : 0;
    s.updateDesktopMessage();
}

qint64 session_detail::Context::pendingControl() const
{
    if (inDesktop()) return qint64(userExchange->state().toStream.pending()) * maxMessageBytes;
    return transport->bytesToWrite() + (tls ? tls->encryptedBytesToWrite() : 0);
}

bool session_detail::Context::writeControl(const QByteArray& bytes)
{
    if (inDesktop()) {
        auto& data = userExchange->state();
        return !data.closing && queueRecord(data.toStream, bytes);
    }
    return transport && transport->write(bytes) == bytes.size();
}

bool session_detail::Context::sendToWorker(host::UserData* channel, const QByteArray& bytes)
{
    return channel && !channel->closing && queueRecord(channel->toUser, bytes);
}

void session_detail::Context::cancelDesktopFiles()
{
    if (!desktopPull.isEmpty())
        sendControl({{"type", "fileDragOffer"}, {"id", std::exchange(desktopPull, QString{})}, {"count", 0}});
    if (!desktopFile.isEmpty())
        sendControl({{"type", "fileCancel"}, {"id", std::exchange(desktopFile, QString{})}});
}

bool session_detail::Context::forwardFile(host::UserData* channel, const QString& type, const QJsonObject& message)
{
    const auto id = decodeHex(message, "id", 16);
    const bool drag = type == "fileDrag";
    if (id.isEmpty() || (!drag && type != "fileOpen" && type != "filePause" && type != "fileCancel" && type != "fileReject"))
        return false;
    const auto token = hexField(id);
    const bool pull = drag && message.value("pull").toBool();
    const bool end = drag && message.value("end").toBool();
    if (drag && (!peerFileDrag || (pull && end))) return false;
    if (end && desktopPull == token) desktopPull.clear();
    if (type == "fileCancel" && desktopFile == token) desktopFile.clear();

    // Applying the final pointer position can wait for another process. The tray
    // can close during that wait, even if it was available when the request arrived.
    const bool available = !view.signInDesktop && channel && !channel->closing;
    const bool canForward = available && (!drag || (view.fileDragAvailable && view.recovery == RecoveryStage::none));
    if (canForward && (!pull || holdFileDrag(message))
        && sendToWorker(channel, QJsonDocument(message).toJson(QJsonDocument::Compact))) {
        if (type == "fileOpen") desktopFile = token;
        if (pull) desktopPull = token;
    } else if (pull) {
        sendControl({{"type", "fileDragOffer"}, {"id", token}, {"count", 0}});
    } else if (type == "fileOpen") {
        sendControl({{"type", "fileReject"}, {"id", token},
                     {"reason", view.signInDesktop ? "请先完成 Windows 登录。" : "文件传输需要被控端托盘程序。"}});
    }
    return true;
}

bool session_detail::Context::forwardClipboard(const QByteArray& record)
{
    if (record.size() < 18 || !peerClipboard) return false;
    const auto revision = qFromBigEndian<quint64>(record.constData() + 2);
    const auto total = qFromBigEndian<quint32>(record.constData() + 10);
    const auto offset = qFromBigEndian<quint32>(record.constData() + 14);
    if (!total || offset >= total || total > maxClipboardPngBytes || (revision & 1)
        || record.size() != 18 + std::min<qsizetype>(total - offset, maxMessageBytes - 18)) return false;
    view.clipboardRevision = std::max<std::uint64_t>(view.clipboardRevision, revision);
    return writeControl(record);
}

void session_detail::Context::readWorker(host::UserData& data)
{
    if (pendingDesktopRead && data.toUser.pending() < 64) {
        pendingDesktopRead = false;
        readControl();
        if (!transport) return;
    }
    host::DesktopRecord item{};
    while (pendingControl() < 64 * 1024 && data.toStream.pop(item)) {
        if (!item.size || item.size > host::maxRecord) return finish(L"无效的桌面消息。");
        // The socket may retain a write after pop() reuses the stack record.
        const QByteArray bytes(item.data.data(), item.size);
        if (bytes.startsWith('B')) {
            if (!forwardClipboard(bytes)) return finish(L"无效的桌面剪贴板消息。");
        } else {
            const auto record = QJsonDocument::fromJson(bytes).object();
            const auto kind = record.value("type").toString();
            if ((kind != "filePort" && kind != "fileReject" && kind != "fileCancel"
                 && !(peerFileDrag && kind == "fileDragOffer"))
                || decodeHex(record, "id", 16).isEmpty()) return finish(L"无效的桌面文件消息。");
            const auto id = record.value("id").toString();
            if (kind == "fileDragOffer") {
                if (desktopPull != id) continue;
                desktopPull.clear();
            } else if ((kind == "fileReject" || kind == "fileCancel") && desktopFile == id) {
                desktopFile.clear();
            }
            sendControl(record);
            if (!transport) return;
        }
    }
}

void session_detail::Context::updateDesktop()
{
    if (!transport || !userExchange || userExchange->state().closing
        || sign_in::stateOf(userExchange->state().session) != sign_in::SessionState::unlocked
        || GetTickCount64() - userExchange->state().tick.load() > 4000) {
        if (transport) finish(L"用户桌面已关闭。");
        return;
    }
    auto& data = userExchange->state();
    host::DesktopRecord item{};
    while (data.toUser.pop(item)) {
        if (!item.size || item.size > host::maxRecord) return finish(L"无效的用户桌面消息。");
        const QByteArray bytes(item.data.data(), item.size);
        if (bytes.startsWith('B')) {
            auto* buffer = static_cast<QBuffer*>(transport);
            buffer->setData(bytes);
            if (!buffer->open(QIODevice::ReadOnly) || !readClipboard() || !buffer->atEnd()) {
                if (transport) finish(L"剪贴板数据不完整。");
                return;
            }
            buffer->close();
        } else {
            const auto record = QJsonDocument::fromJson(bytes).object();
            if (!fileControl(record.value("type").toString(), record)) return finish(L"无效的文件操作。");
            if (!transport) return;
        }
    }
    updateFiles(Clock::now());
    if (transport && sendingClipboard) writeClipboard();
}
}
