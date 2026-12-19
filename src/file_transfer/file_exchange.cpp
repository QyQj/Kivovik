module;
#include <QStandardPaths>
#include <QString>
#include <QStringList>
#include <QtLogging>

module kivovik.session:file_exchange;

import :file_stream;
import :file_progress;
import :file_paths;
import :file_sender;
import :file_receiver;
import kivovik.files;
import std;

namespace kivovik::files {
std::pair<QString, std::vector<FileEntry>> desktopListing(const Progress& progress)
{
    try {
        const Directory desktop(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
        return {desktop.path, list(desktop, progress)};
    } catch (const std::runtime_error& failure) {
        progress.checkpoint();
        qWarning("Cannot list the remote desktop, showing drives: %s", failure.what());
        return {QString{}, fixedDrives()};
    }
}

void hostExchange(FileStream& stream, FileRequest request)
{
    const auto path = stream.text();
    if (request.operation == FileOperation::upload) {
        receiveFiles(stream, Directory(request.target == FileTarget::directory
            ? path : QString::fromStdWString(request.remoteDirectory)), {});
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
        std::vector<FileEntry> entries;
        if (request.openDesktop) {
            auto [directory, items] = desktopListing(stream.progress);
            stream.text(directory);
            entries = std::move(items);
        } else {
            entries = path.isEmpty() ? fixedDrives() : list(Directory(path), stream.progress);
        }
        stream.put(entries.size());
        for (const auto& entry : entries) {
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
        if (request.openDesktop) {
            path = stream.text();
            if (!path.isEmpty()) {
                check(isDriveRoot(path.left(3)), "远端桌面路径无效。");
                components(path.mid(3));
            }
        }
        const auto count = stream.number(path.isEmpty() ? 26 : maxEntries);
        std::vector<FileEntry> entries;
        std::size_t chars = 0;
        for (quint64 i = 0; i < count; ++i) {
            auto name = stream.text();
            const bool folder = stream.number(1);
            const auto size = stream.number(maxTransfer);
            if (path.isEmpty()) check(isDriveRoot(name) && folder && !size, "无效的磁盘条目。");
            else validateName(name);
            chars += name.size();
            check(chars <= 8 * 1024 * 1024, "目录内容过多。");
            entries.push_back({name.toStdWString(), folder, size});
        }
        stream.progress.directory(path.toStdWString(), std::move(entries));
    }
}
}
