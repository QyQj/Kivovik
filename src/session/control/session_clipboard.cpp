module;
#include <QSslSocket>
#include <QtEndian>

module kivovik.session;

import :state;
import std;

namespace kivovik {
namespace {
// B, format, revision, total bytes, offset. Only the last block can be short.
constexpr qsizetype headerBytes = 18;
constexpr std::size_t blockBytes = maxMessageBytes - headerBytes;
constexpr qsizetype writeWindow = 64 * 1024;

bool validClipboardSize(ClipboardFormat format, std::size_t bytes)
{
    if (!bytes) return false;
    switch (format) {
    case ClipboardFormat::text: return bytes <= maxClipboardTextBytes;
    case ClipboardFormat::png: return bytes <= maxClipboardPngBytes;
    default: return false;
    }
}
}

bool Session::sendClipboard(std::uint64_t session, ClipboardContent content)
{
    auto& s = *impl;
    if (!session || session != s.view.clipboardSession || s.view.recovery != RecoveryStage::none
        || !validClipboardSize(content.format, content.bytes.size())) return false;

    // Advance the shared logical clock. The controller wins simultaneous copies.
    content.revision = (s.view.clipboardRevision / 2 + 1) * 2 + (s.incoming ? 0 : 1);
    s.view.clipboardRevision = content.revision;
    s.receivedClipboard.reset();
    s.sendingClipboard = std::move(content);
    s.clipboardSent = 0;
    s.writeClipboard();
    return true;
}

std::optional<ClipboardContent> Session::takeClipboard()
{
    auto content = std::exchange(impl->receivedClipboard, {});
    if (impl->view.recovery != RecoveryStage::none) return {};
    return content;
}

void session_detail::Context::writeClipboard()
{
    if (view.recovery != RecoveryStage::none) {
        sendingClipboard.reset();
        return;
    }
    // Bound both cleartext and encrypted queues so control messages can interleave.
    for (qsizetype budget = writeWindow; budget > 0 && sendingClipboard; budget -= maxMessageBytes) {
        if (transport->bytesToWrite() + transport->encryptedBytesToWrite() >= writeWindow) return;
        const auto& item = *sendingClipboard;
        const auto count = std::min(blockBytes, item.bytes.size() - clipboardSent);
        QByteArray packet(headerBytes + count, Qt::Uninitialized);
        packet[0] = 'B';
        packet[1] = static_cast<char>(item.format);
        qToBigEndian<quint64>(item.revision, packet.data() + 2);
        qToBigEndian<quint32>(static_cast<quint32>(item.bytes.size()), packet.data() + 10);
        qToBigEndian<quint32>(static_cast<quint32>(clipboardSent), packet.data() + 14);
        std::memcpy(packet.data() + headerBytes, item.bytes.data() + clipboardSent, count);
        clipboardSent += count;
        if (clipboardSent == item.bytes.size()) sendingClipboard.reset();
        if (transport->write(packet) != packet.size()) {
            transportLost(L"剪贴板数据发送失败。");
            return;
        }
        lastControlWrite = Clock::now();
    }
}

bool session_detail::Context::readClipboard()
{
    if (!view.clipboardSession || phase != Phase::input || !transport->isEncrypted()) {
        finish(L"当前会话未启用剪贴板同步。");
        return false;
    }
    const auto header = transport->peek(headerBytes);
    if (header.size() < headerBytes) return false;
    const auto format = static_cast<ClipboardFormat>(header[1]);
    const auto revision = qFromBigEndian<quint64>(header.constData() + 2);
    const auto total = qFromBigEndian<quint32>(header.constData() + 10);
    const auto offset = qFromBigEndian<quint32>(header.constData() + 14);
    if (!validClipboardSize(format, total) || offset >= total || revision < 2 || revision >= (1ull << 63)
        || (revision & 1) != incoming
        || (offset && (!receivingClipboard || receivingClipboard->format != format
            || receivingClipboard->revision != revision || clipboardExpected != total
            || receivingClipboard->bytes.size() != offset))) {
        finish(L"收到无效的剪贴板数据块。");
        return false;
    }
    const auto count = std::min<std::size_t>(blockBytes, total - offset);
    if (transport->bytesAvailable() < headerBytes + qsizetype(count)) return false;
    if (!offset) {
        // A new copy supersedes a partially received image on this ordered stream.
        receivingClipboard.emplace(format, std::string{}, revision);
        clipboardExpected = total;
    }
    transport->skip(headerBytes);
    auto& bytes = receivingClipboard->bytes;
    bytes.resize(offset + count);
    if (transport->read(bytes.data() + offset, count) != qsizetype(count)) {
        transportLost(L"剪贴板数据接收失败。");
        return false;
    }
    if (bytes.size() == total) {
        if (revision > view.clipboardRevision && view.recovery == RecoveryStage::none) {
            view.clipboardRevision = revision;
            sendingClipboard.reset();
            receivedClipboard = std::move(receivingClipboard);
        }
        receivingClipboard.reset();
    }
    return true;
}
}
