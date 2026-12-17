module;
#include <windows.h>
#include <QUuid>
#include <QString>

module kivovik.session:incoming_file;

import :file_paths;
import :file_progress;
import std;

namespace kivovik::files {
class IncomingFile {
    const Directory& parent;
    Handle file;
    bool committed = false;

public:
    explicit IncomingFile(const Directory& directory)
        : parent(directory), file(open(native(parent.child(
            ".kivovik-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".part")),
            GENERIC_WRITE | DELETE, 0, CREATE_NEW))
    {
        check(bool(file), "无法创建临时文件，请检查写入权限和磁盘空间。");
    }

    ~IncomingFile()
    {
        if (!committed) {
            FILE_DISPOSITION_INFO remove{TRUE};
            if (!SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove)))
                OutputDebugStringW(L"Kivovik: cannot discard a cancelled transfer's temporary file.\n");
        }
    }

    void write(const QByteArray& data)
    {
        DWORD written = 0;
        check(WriteFile(file.get(), data.constData(), DWORD(data.size()), &written, nullptr)
              && written == data.size(), "文件写入失败，请检查磁盘空间。");
    }

    void commit(const QString& name, Progress& progress)
    {
        for (int i = 0; i < 10000; ++i) {
            const auto path = native(parent.child(uniqueName(name, i, false)));
            const auto bytes = DWORD(path.size() * sizeof(wchar_t));
            std::vector<std::byte> buffer(sizeof(FILE_RENAME_INFO) + bytes);
            auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
            rename->ReplaceIfExists = FALSE;
            rename->FileNameLength = bytes;
            std::memcpy(rename->FileName, path.data(), bytes);
            const auto error = progress.commit([&] {
                return SetFileInformationByHandle(file.get(), FileRenameInfo, rename, DWORD(buffer.size()))
                    ? ERROR_SUCCESS : GetLastError();
            });
            if (!error) {
                committed = true;
                return;
            }
            check(error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS, "无法保存文件，请检查目标目录权限。");
        }
        throw std::runtime_error("目标位置存在过多同名文件。");
    }
};
}
