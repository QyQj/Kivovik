module;
#include <QString>
#include <QStringList>

module kivovik.session:file_exchange;

import :file_stream;
import :file_progress;
import :file_paths;
import :file_sender;
import :file_receiver;
import kivovik.files;
import std;

namespace kivovik::files {
void hostExchange(FileStream& stream, FileRequest request)
{
    const auto path = stream.text();
    if (request.operation == FileOperation::upload) {
        receiveFiles(stream, Directory(path), {});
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
        const auto entries = path.isEmpty() ? fixedDrives() : list(Directory(path), stream.progress);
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
    const auto path = QString::fromStdWString(request.remoteDirectory);
    stream.text(path);
    if (request.operation == FileOperation::upload) {
        sendFiles(stream, request, nullptr);
    } else if (request.operation == FileOperation::download) {
        Directory destination(QString::fromStdWString(request.localDirectory));
        stream.put(request.names.size());
        for (const auto& input : request.names) {
            const auto name = QString::fromStdWString(input);
            validateName(name);
            stream.text(name);
        }
        receiveFiles(stream, destination, request.names);
    } else {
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
        stream.progress.directory(std::move(entries));
    }
}
}
