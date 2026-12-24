module;
#include <QFileInfo>
#include <QString>
#include <QStringList>

module kivovik.session:file_exchange;

import :file_stream;
import :file_progress;
import :file_paths;
import :file_listing;
import :file_sender;
import :file_receiver;
import kivovik.files;
import std;

namespace kivovik::files {
QString readLocation(FileStream& stream)
{
    const auto path = stream.text();
    if (!path.isEmpty()) {
        check(isDriveRoot(path.left(3)), "远端目录路径无效。");
        components(path.mid(3));
    }
    return path;
}

void hostExchange(FileStream& stream, FileRequest request)
{
    const auto path = stream.text();
    if (request.operation == FileOperation::upload) {
        receiveFiles(stream, Directory(request.target == FileTarget::directory
            ? path : QString::fromStdWString(request.remoteDirectory)), {});
    } else if (!request.dragId.empty()) {
        // Keep large multi-selections off the control socket. Paths stay on the host.
        stream.put(request.names.size());
        for (const auto& path : request.names) stream.text(QFileInfo(QString::fromStdWString(path)).fileName());
        sendFiles(stream, request, nullptr);
    } else if (request.clipboardRevision) {
        sendFiles(stream, request, nullptr);
    } else if (request.operation == FileOperation::download) {
        const Directory source(path);
        const auto count = stream.number(maxEntries);
        std::size_t chars = 0;
        for (quint64 i = 0; i < count; ++i) {
            const auto name = stream.text();
            validateName(name);
            chars += name.size();
            check(chars <= 8 * 1024 * 1024, "选择的文件过多。");
            request.names.push_back(name.toStdWString());
        }
        sendFiles(stream, request, &source);
    } else {
        const auto listing = browse(path, request.openDesktop, request.includeLocations, stream.progress);
        if (request.openDesktop) stream.text(QString::fromStdWString(listing.path));
        if (request.includeLocations) {
            stream.text(QString::fromStdWString(listing.desktop));
            stream.text(QString::fromStdWString(listing.home));
            stream.text(QString::fromStdWString(listing.downloads));
            stream.text(QString::fromStdWString(listing.documents));
            stream.text(QString::fromStdWString(listing.pictures));
            stream.put(listing.drives.size());
            for (const auto& root : listing.drives) stream.text(QString::fromStdWString(root));
        }
        stream.put(listing.entries.size());
        for (const auto& entry : listing.entries) {
            stream.text(QString::fromStdWString(entry.name));
            stream.put(entry.directory);
            stream.put(entry.size);
        }
        stream.flush();
    }
}

void clientExchange(FileStream& stream, const FileRequest& request)
{
    auto path = QString::fromStdWString(request.remoteDirectory);
    stream.text(path);
    if (request.operation == FileOperation::upload) {
        sendFiles(stream, request, nullptr);
    } else if (request.operation == FileOperation::download) {
        Directory destination(QString::fromStdWString(request.localDirectory));
        if (!request.dragId.empty()) {
            const auto count = stream.number(maxEntries);
            check(count && count == request.dragCount, "拖动项数量已改变。");
            std::vector<std::wstring> selected;
            std::size_t chars = 0;
            for (quint64 i = 0; i < count; ++i) {
                const auto name = stream.text();
                validateName(name);
                check((chars += name.size()) <= 8 * 1024 * 1024, "选择的文件过多。");
                selected.push_back(name.toStdWString());
            }
            check(selected.front() == request.names.front(), "拖动项已改变。");
            receiveFiles(stream, destination, selected);
            return;
        }
        if (!request.clipboardRevision) {
            stream.put(request.names.size());
            for (const auto& input : request.names) {
                const auto name = QString::fromStdWString(input);
                validateName(name);
                stream.text(name);
            }
        }
        receiveFiles(stream, destination, request.names);
    } else {
        FileListing listing;
        if (request.openDesktop) path = readLocation(stream);
        listing.path = path.toStdWString();
        if (request.includeLocations) {
            listing.desktop = readLocation(stream).toStdWString();
            listing.home = readLocation(stream).toStdWString();
            listing.downloads = readLocation(stream).toStdWString();
            listing.documents = readLocation(stream).toStdWString();
            listing.pictures = readLocation(stream).toStdWString();
            const auto drives = stream.number(26);
            for (quint64 i = 0; i < drives; ++i) {
                const auto root = stream.text();
                check(isDriveRoot(root), "无效的快捷磁盘。");
                listing.drives.push_back(root.toStdWString());
            }
        } else if (request.openDesktop) {
            listing.desktop = listing.path;
        }
        const auto count = stream.number(path.isEmpty() ? 26 : maxEntries);
        std::size_t chars = 0;
        for (quint64 i = 0; i < count; ++i) {
            auto name = stream.text();
            const bool folder = stream.number(1);
            const auto size = stream.number(maxTransfer);
            if (path.isEmpty()) check(isDriveRoot(name) && folder && !size, "无效的磁盘条目。");
            else validateName(name);
            chars += name.size();
            check(chars <= 8 * 1024 * 1024, "目录内容过多。");
            listing.entries.push_back({name.toStdWString(), folder, size});
        }
        stream.progress.directory(std::move(listing));
    }
}
}
