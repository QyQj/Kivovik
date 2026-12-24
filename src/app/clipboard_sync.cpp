module;
#include <windows.h>
#include <QBuffer>
#include <QClipboard>
#include <QGuiApplication>
#include <QImageReader>
#include <QImageWriter>
#include <QMimeData>
#include <QScopedValueRollback>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

module kivovik.clipboard_sync;

import std;
import kivovik.session;
import kivovik.clipboard_files;
import :file_paste;
import :host_file_drag;

namespace kivovik {
namespace {
bool supportedImage(QSize size)
{
    return !size.isEmpty() && size.width() <= 16384 && size.height() <= 16384
        && qint64(size.width()) * size.height() <= 16 * 1024 * 1024;
}

std::string encodePng(const QImage& image)
{
    QBuffer output;
    output.open(QIODevice::WriteOnly);
    QImageWriter writer(&output, "png");
    writer.setCompression(10);
    if (!writer.write(image.convertToFormat(QImage::Format_ARGB32))
        || output.size() > maxClipboardPngBytes) return {};
    return output.data().toStdString();
}

QImage decodePng(const std::string& bytes)
{
    QByteArray buffer = QByteArray::fromRawData(bytes.data(), bytes.size());
    QBuffer input(&buffer);
    input.open(QIODevice::ReadOnly);
    QImageReader reader(&input, "png");
    reader.setAutoDetectImageFormat(false);
    if (!supportedImage(reader.size())) return {};
    return reader.read();
}
}

struct ClipboardSync::Impl : QObject {
    Impl(SessionService& service, std::function<void(FileRequest)> transfer) : service(service)
    {
        paste.start = std::move(transfer);
        images.setMaxThreadCount(1);
        readTimer.setSingleShot(true);
        connect(&readTimer, &QTimer::timeout, this, [this] { readLocal(); });
    }

    ~Impl() override
    {
        images.clear();
        images.waitForDone();
    }

    void setSession(const SessionStatus& status)
    {
        drag.update(status);
        const auto active = !status.signInDesktop && status.recovery == RecoveryStage::none ? status.clipboardSession : 0;
        if (active == session) return;
        session = active;
        directFiles = status.directFiles;
        controller = status.state == SessionState::controlling;
        invalidate();
        disconnect(changes);
        if (!session) return;
        auto* clipboard = QGuiApplication::clipboard();
        sequence = GetClipboardSequenceNumber();
        changes = connect(clipboard, &QClipboard::dataChanged, this, [this] {
            const auto current = GetClipboardSequenceNumber();
            if (writing || current == sequence) return;
            invalidate();
            sequence = current;
            // Let the copying application release the Windows clipboard before requesting its data.
            readTimer.start(10);
        });
    }

    void invalidate()
    {
        ++generation;
        paste.clear();
        localFiles.clear();
        readTimer.stop();
        images.clear();
    }

    void send(ClipboardFormat format, std::string bytes)
    {
        if (bytes.empty()) return;
        service.post([id = session, format, bytes = std::move(bytes)](Session& current) mutable {
            current.sendClipboard(id, {format, std::move(bytes)});
        });
    }

    void readLocal()
    {
        if (!session || sequence != GetClipboardSequenceNumber()) return;
        const auto ticket = generation;
        if (IsClipboardFormatAvailable(CF_HDROP)) {
            if (!directFiles) return;
            auto paths = clipboardFiles();
            if (ticket != generation || sequence != GetClipboardSequenceNumber() || paths.empty()) return;
            if (controller) localFiles = std::exchange(paths, {});
            service.post([id = session, paths = std::move(paths)](Session& current) mutable {
                current.sendClipboard(id, {.format = ClipboardFormat::files, .files = std::move(paths)});
            });
            return;
        }
        const auto* data = QGuiApplication::clipboard()->mimeData();
        if (!data || data->hasFormat("application/x-qt-windows-mime;value=\"FileGroupDescriptorW\"")
            || (data->hasUrls() && std::ranges::any_of(data->urls(), &QUrl::isLocalFile))) return;
        if (data->hasImage()) {
            auto image = QGuiApplication::clipboard()->image();
            if (ticket != generation || !supportedImage(image.size())) return;
            images.start([this, ticket, image = std::move(image)] {
                auto bytes = encodePng(image);
                QMetaObject::invokeMethod(this, [this, ticket, bytes = std::move(bytes)]() mutable {
                    if (ticket == generation && sequence == GetClipboardSequenceNumber())
                        send(ClipboardFormat::png, std::move(bytes));
                }, Qt::QueuedConnection);
            });
        } else if (data->hasFormat("text/plain")) {
            const auto text = data->text();
            if (ticket != generation || text.size() > maxClipboardTextBytes || text.contains(QChar::Null)) return;
            const auto bytes = text.toUtf8();
            if (bytes.size() <= maxClipboardTextBytes) send(ClipboardFormat::text, bytes.toStdString());
        }
    }

    bool pasteFiles()
    {
        if (!session || !directFiles || !controller || sequence != GetClipboardSequenceNumber()
            || !IsClipboardFormatAvailable(CF_HDROP)) return false;
        if (readTimer.isActive()) {
            readTimer.stop();
            readLocal();
        }
        if (localFiles.empty()) return false;
        paste.start({.operation = FileOperation::upload, .names = localFiles, .target = FileTarget::foreground});
        return true;
    }

    void write(auto apply)
    {
        if (sequence != GetClipboardSequenceNumber()) return;
        QScopedValueRollback guard(writing, true);
        apply(*QGuiApplication::clipboard());
        sequence = GetClipboardSequenceNumber();
    }

    void receive(ClipboardContent content)
    {
        if (!session || readTimer.isActive()) return;
        invalidate();
        if (content.format == ClipboardFormat::files) {
            if (!directFiles || sequence != GetClipboardSequenceNumber()) return;
            // Never expose a remote path as a local URL, or paste the previous clipboard by accident.
            write([](QClipboard& clipboard) {
                auto* marker = new QMimeData;
                marker->setData("application/x-kivovik-files", "1");
                clipboard.setMimeData(marker);
            });
            if (controller && QGuiApplication::clipboard()->ownsClipboard()
                && !paste.listen(std::move(content), sequence))
                qWarning("Cannot enable clipboard file paste");
        } else if (content.format == ClipboardFormat::text) {
            const QByteArrayView text(content.bytes.data(), content.bytes.size());
            if (text.isValidUtf8() && !text.contains('\0'))
                write([&](QClipboard& clipboard) { clipboard.setText(QString::fromUtf8(text)); });
        } else {
            images.start([this, ticket = generation, bytes = std::move(content.bytes)] {
                auto image = decodePng(bytes);
                QMetaObject::invokeMethod(this, [this, ticket, image = std::move(image)] {
                    if (ticket == generation && !image.isNull())
                        write([&](QClipboard& clipboard) { clipboard.setImage(image); });
                }, Qt::QueuedConnection);
            });
        }
    }

    SessionService& service;
    HostFileDrag drag{service};
    FilePaste paste;
    std::vector<std::wstring> localFiles;
    bool directFiles = false;
    bool controller = false;
    QMetaObject::Connection changes;
    QTimer readTimer;
    QThreadPool images;
    std::uint64_t session = 0;
    std::uint64_t generation = 0;
    DWORD sequence = 0;
    bool writing = false;
};

ClipboardSync::ClipboardSync(SessionService& service, std::function<void(FileRequest)> transfer)
    : impl(std::make_unique<Impl>(service, std::move(transfer))) {}
bool ClipboardSync::pasteFiles() { return impl->pasteFiles(); }
ClipboardSync::~ClipboardSync() = default;
void ClipboardSync::setSession(const SessionStatus& status) { impl->setSession(status); }
void ClipboardSync::receive(ClipboardContent content) { impl->receive(std::move(content)); }
}
