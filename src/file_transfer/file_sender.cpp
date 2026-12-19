module;
#include <windows.h>
#include <QFileInfo>
#include <QDir>
#include <QString>

module kivovik.session:file_sender;

import :file_stream;
import :file_paths;
import :file_progress;
import kivovik.files;
import std;

namespace kivovik::files {
struct Source {
    QString directory;
    QString name;
    QString relative;
    std::uint64_t size;
    bool folder;
    FILETIME modified;
    std::uint64_t index;
};

std::uint64_t fileIndex(const BY_HANDLE_FILE_INFORMATION& info)
{
    return std::uint64_t(info.nFileIndexHigh) << 32 | info.nFileIndexLow;
}

void gather(Progress& progress, const Directory& directory, const QString& name, const QString& relative,
            std::vector<Source>& manifest, std::uint64_t& total, std::size_t& pathBytes)
{
    progress.checkpoint();
    components(relative);
    pathBytes += relative.size() * 2;
    check(manifest.size() < maxEntries && pathBytes <= 16 * 1024 * 1024, "本次选择的文件过多。");
    const auto path = directory.child(name);
    const auto handle = open(native(path), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
    const auto info = inspect(handle.get());
    const bool folder = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    const auto bytes = folder ? 0 : fileSize(info);
    check(folder || info.nNumberOfLinks == 1, "不能发送硬链接。");
    check(bytes <= maxTransfer - total, "传输总长度超出范围。");
    total += bytes;
    manifest.push_back({directory.path, name, relative, bytes, folder, info.ftLastWriteTime, fileIndex(info)});
    if (!folder) return;
    const Directory source(path);
    for (const auto& entry : list(source, progress, true)) {
        const auto child = QString::fromStdWString(entry.name);
        gather(progress, source, child, relative + "/" + child, manifest, total, pathBytes);
    }
}

void sendFiles(FileStream& stream, const FileRequest& request, const Directory* sourceDirectory)
{
    std::vector<Source> manifest;
    std::uint64_t total = 0;
    std::size_t pathBytes = 0;
    for (const auto& input : request.names) {
        const auto name = QString::fromStdWString(input);
        if (sourceDirectory) gather(stream.progress, *sourceDirectory, name, name, manifest, total, pathBytes);
        else {
            const QFileInfo file(name);
            check(file.isAbsolute() && !file.fileName().isEmpty(), "请选择本地文件或普通目录。");
            gather(stream.progress, Directory(file.absolutePath()), file.fileName(), file.fileName(), manifest, total, pathBytes);
        }
    }
    check(!manifest.empty(), "未选择文件。");
    stream.progress.begin(total);
    stream.put(manifest.size());
    stream.put(total);
    std::uint64_t index = 0;
    for (const auto& source : manifest) {
        stream.progress.current(source.relative.toStdWString());
        stream.put(++index);
        stream.text(source.relative);
        stream.put(source.folder);
        stream.put(source.size);
        if (source.folder) continue;
        Directory parent(source.directory);
        auto handle = openSource(parent, source.name);
        auto verify = [&] {
            const auto info = inspect(handle.get());
            check(fileIndex(info) == source.index && fileSize(info) == source.size
                  && CompareFileTime(&info.ftLastWriteTime, &source.modified) == 0, "源文件已更改，请重新传输。");
        };
        verify();
        for (std::uint64_t offset = 0; offset < source.size;) {
            const auto count = DWORD(std::min<std::uint64_t>(chunkBytes, source.size - offset));
            stream.progress.pace(count, request.limitMbps);
            QByteArray data(count, Qt::Uninitialized);
            DWORD bytes = 0;
            check(ReadFile(handle.get(), data.data(), count, &bytes, nullptr) && bytes == count, "源文件读取失败。");
            stream.put(index);
            stream.put(offset);
            stream.put(count);
            stream.write(data);
            stream.flush();
            stream.progress.advance(count);
            offset += count;
        }
        verify();
        stream.put(index);
        if (index < manifest.size()) stream.flush();
    }
    check(stream.number(maxTransfer) == total, "接收方未确认完整写入。");
}
}
