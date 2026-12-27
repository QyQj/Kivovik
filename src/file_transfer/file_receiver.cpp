module;
#include <QHash>
#include <QString>
#include <QStringList>

module kivovik.session:file_receiver;

import :file_paths;
import :file_stream;
import :file_progress;
import :incoming_file;
import kivovik.files;
import std;

namespace kivovik::files {
void receiveFiles(FileStream& stream, const Directory& destination, const std::vector<std::wstring>& selected)
{
    const auto count = stream.number(maxEntries);
    const auto total = stream.number(maxTransfer);
    check(count > 0, "未收到文件清单。");
    stream.progress.begin(total, true);
    std::uint64_t done = 0;
    QHash<QString, QString> created;
    QHash<QString, int> expected;
    for (const auto& name : selected) ++expected[QString::fromStdWString(name)];
    std::size_t pathBytes = 0;
    for (std::uint64_t index = 1; index <= count; ++index) {
        check(stream.number(count) == index, "文件编号不连续。");
        const auto relative = stream.text();
        auto parts = components(relative);
        pathBytes += relative.size() * 2;
        check(!parts.empty() && pathBytes <= 16 * 1024 * 1024, "无效的文件清单。");
        const auto name = parts.takeLast();
        const auto parentPath = parts.join('/');
        // The sender walks each selected root depth-first. Two roots from different
        // directories can have the same name and must never share child mappings.
        if (parentPath.isEmpty()) created.clear();
        if (!selected.empty() && parentPath.isEmpty()) {
            auto entry = expected.find(name);
            check(entry != expected.end(), "收到未选择的文件。");
            if (!--entry.value()) expected.erase(entry);
        }
        check(parentPath.isEmpty() || created.contains(parentPath), "目标不属于本任务的目录。");
        const auto folder = stream.number(1);
        const auto size = stream.number(total - done);
        stream.progress.current(relative.toStdWString());
        Directory parent(destination.path, created.value(parentPath));
        if (folder) {
            check(!size && !created.contains(relative), "目录清单无效或重复。");
            const auto prefix = parentPath.isEmpty() ? QString{} : created.value(parentPath) + "/";
            created.insert(relative, prefix + createFolder(parent, name, stream.progress));
            continue;
        }
        stream.progress.checkpoint();
        IncomingFile file(parent);
        for (std::uint64_t offset = 0; offset < size;) {
            check(stream.number(count) == index && stream.number(size) == offset, "文件数据偏移不一致。");
            const auto bytes = unsigned(stream.number(std::min<std::uint64_t>(chunkBytes, size - offset)));
            check(bytes > 0, "文件数据块为空。");
            // Pacing reads at the controller also slows a sender in the separate tray process via TCP.
            stream.progress.pace(bytes, 0);
            file.write(stream.read(bytes));
            stream.progress.advance(bytes);
            offset += bytes;
        }
        check(stream.number(count) == index, "源文件未确认。");
        file.commit(name, stream.progress);
        done += size;
    }
    check(done == total && expected.isEmpty(), "文件清单与实际传输不符。");
    stream.put(done);
    stream.flush();
}
}
