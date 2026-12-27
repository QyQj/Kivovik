module;
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSslSocket>
#include <QtEndian>

module kivovik.session;

import :state;
import std;

namespace kivovik {
namespace {
// B, format, revision, total bytes, offset. Only the last block can be short.
constexpr auto revisionLimit = 1ull << 63;
constexpr qsizetype headerBytes = 18;
constexpr std::size_t blockBytes = maxMessageBytes - headerBytes;
constexpr qsizetype writeWindow = 64 * 1024;

bool validClipboardSize(ClipboardFormat format, std::size_t bytes)
{
    if (!bytes) return false;
    switch (format) {
    case ClipboardFormat::text: return bytes <= maxClipboardTextBytes;
    case ClipboardFormat::files: return bytes <= maxClipboardPngBytes;
    case ClipboardFormat::png: return bytes <= maxClipboardPngBytes;
    default: return false;
    }
}
}

bool Session::sendClipboard(std::uint64_t session, ClipboardContent content)
{
    auto& s = *impl;
    if (!session || session != s.view.clipboardSession || s.view.signInDesktop || s.view.recovery != RecoveryStage::none
        || s.view.clipboardRevision >= revisionLimit - 2
        || (content.format == ClipboardFormat::files && !s.view.directFiles)) return false;
    if (content.format == ClipboardFormat::files) {
        // An empty array tells the host a local selection replaced its clipboard.
        // The host cannot initiate a request for files on the controller.
        if (s.incoming == content.files.empty() || content.files.size() > 50000) return false;
        QJsonArray names;
        std::size_t chars = 0;
        for (const auto& path : content.files) {
            if ((chars += path.size()) > 8 * 1024 * 1024) return false;
            const QFileInfo info(QString::fromStdWString(path));
            if (!info.isAbsolute() || info.fileName().isEmpty()) return false;
            names.append(info.fileName());
        }
        content.bytes = QJsonDocument(names).toJson(QJsonDocument::Compact).toStdString();
    } else if (!content.files.empty()) return false;
    if (!validClipboardSize(content.format, content.bytes.size())) return false;
    s.clipboardSources = std::move(content.files);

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
    if (impl->view.signInDesktop || impl->view.recovery != RecoveryStage::none) return {};
    return content;
}

void session_detail::Context::writeClipboard()
{
    if (view.signInDesktop || view.recovery != RecoveryStage::none) {
        sendingClipboard.reset();
        return;
    }
    // Bound both cleartext and encrypted queues so control messages can interleave.
    for (qsizetype budget = writeWindow; budget > 0 && sendingClipboard; budget -= maxMessageBytes) {
        if (pendingControl() >= writeWindow) return;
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
        if (!writeControl(packet)) {
            transportLost(L"剪贴板数据发送失败。");
            return;
        }
        lastControlWrite = Clock::now();
    }
}

bool session_detail::Context::readClipboard()
{
    if (!view.clipboardSession || phase != Phase::input || !secureControl()) {
        finish(L"当前会话未启用剪贴板同步。");
        return false;
    }
    const auto header = transport->peek(headerBytes);
    if (header.size() < headerBytes) return false;
    const auto format = static_cast<ClipboardFormat>(header[1]);
    const auto revision = qFromBigEndian<quint64>(header.constData() + 2);
    const auto total = qFromBigEndian<quint32>(header.constData() + 10);
    const auto offset = qFromBigEndian<quint32>(header.constData() + 14);
    if ((format == ClipboardFormat::files && !view.directFiles && !view.signInDesktop)
        || !validClipboardSize(format, total) || offset >= total || revision < 2 || revision >= revisionLimit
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
        ignoreClipboardItem = view.signInDesktop;
        receivingClipboard.emplace(format, std::string{}, revision);
        clipboardExpected = total;
    }
    if (inStream() && !ignoreClipboardItem && !view.signInDesktop) {
        if (!sendToWorker(trayChannel(), transport->peek(headerBytes + count))) {
            ignoreClipboardItem = true;
        }
    }
    transport->skip(headerBytes);
    auto& bytes = receivingClipboard->bytes;
    bytes.resize(offset + count);
    if (transport->read(bytes.data() + offset, count) != qsizetype(count)) {
        transportLost(L"剪贴板数据接收失败。");
        return false;
    }
    if (bytes.size() == total) {
        if (inStream()) {
            if (!ignoreClipboardItem && !view.signInDesktop) view.clipboardRevision = std::max<std::uint64_t>(view.clipboardRevision, revision);
            receivingClipboard.reset();
            return true;
        }
        if (!ignoreClipboardItem && !view.signInDesktop && revision > view.clipboardRevision
            && view.recovery == RecoveryStage::none) {
            if (format == ClipboardFormat::files) {
                const auto json = QJsonDocument::fromJson(QByteArray::fromRawData(bytes.data(), bytes.size()));
                const auto names = json.array();
                if (!json.isArray() || incoming != names.isEmpty() || names.size() > 50000) {
                    finish(L"文件剪贴板清单无效。");
                    return false;
                }
                std::size_t chars = 0;
                for (const auto& entry : names) {
                    const auto name = entry.toString();
                    if (name.isEmpty() || name.size() > 255 || name.contains('/') || name.contains('\\')
                        || name.contains(QChar::Null) || (chars += name.size()) > 8 * 1024 * 1024) {
                        finish(L"文件剪贴板名称无效。");
                        return false;
                    }
                    receivingClipboard->files.push_back(name.toStdWString());
                }
                bytes.clear();
            }
            clipboardSources.clear();
            view.clipboardRevision = revision;
            sendingClipboard.reset();
            receivedClipboard = std::move(receivingClipboard);
        }
        receivingClipboard.reset();
    }
    return true;
}
}
