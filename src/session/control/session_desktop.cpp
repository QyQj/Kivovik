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

bool session_detail::Context::sendToWorker(const QByteArray& bytes)
{
    return userExchange && !userExchange->state().closing
        && queueRecord(userExchange->state().toUser, bytes);
}

bool session_detail::Context::forwardFile(const QString& type, const QJsonObject& message)
{
    const auto id = decodeHex(message, "id", 16);
    if (id.isEmpty() || (type != "fileDrag" && type != "fileOpen" && type != "filePause" && type != "fileCancel" && type != "fileReject"))
        return false;
    if (view.signInDesktop || !userExchange || userExchange->state().closing) {
        if (type == "fileOpen") sendControl({{"type", "fileReject"}, {"id", hexField(id)}, {"reason", "请先完成 Windows 登录。"}});
        return true;
    }
    if (type == "fileDrag") {
        if (!view.fileDragAvailable || view.recovery != RecoveryStage::none) return true;
        if (message.value("pull").toBool() && !holdFileDrag(message)) {
            sendControl({{"type", "fileDragOffer"}, {"id", hexField(id)}, {"count", 0}});
            return true;
        }
    }
    if (type == "fileOpen") desktopFile = id.toHex();
    return sendToWorker(QJsonDocument(message).toJson(QJsonDocument::Compact));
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

void session_detail::Context::readWorker()
{
    auto& data = userExchange->state();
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
            sendControl(record);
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
