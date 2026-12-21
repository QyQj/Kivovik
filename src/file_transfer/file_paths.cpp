module;
#include <windows.h>
#include <QDir>
#include <QString>

module kivovik.session:file_paths;

import std;
import kivovik.files;
import :file_progress;

namespace kivovik::files {
using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;

void check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

Handle open(const std::wstring& path, DWORD access, DWORD sharing, DWORD creation)
{
    const auto raw = CreateFileW(path.c_str(), access, sharing, nullptr, creation,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    return Handle(raw == INVALID_HANDLE_VALUE ? nullptr : raw, CloseHandle);
}

BY_HANDLE_FILE_INFORMATION inspect(HANDLE handle)
{
    BY_HANDLE_FILE_INFORMATION info{};
    check(handle && GetFileInformationByHandle(handle, &info)
        && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT), "路径不可访问或包含重解析点。");
    return info;
}

const char* nameError(const QString& name)
{
    if (name.isEmpty() || name.size() > 255 || name.endsWith('.') || name.endsWith(' ')
        || !name.isValidUtf16()) return "文件名无效。";
    for (const auto ch : name)
        if (ch.unicode() < 32 || QStringLiteral("<>:\"/\\|?*").contains(ch)) return "文件名包含非法字符。";
    const auto stem = name.section('.', 0, 0).trimmed().toUpper();
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL"
        || stem == "CONIN$" || stem == "CONOUT$"
        || ((stem.startsWith("COM") || stem.startsWith("LPT")) && stem.size() == 4
            && QStringLiteral("0123456789¹²³").contains(stem.back()))) return "不允许使用设备名。";
    return nullptr;
}

void validateName(const QString& name)
{
    if (const auto error = nameError(name)) throw std::runtime_error(error);
}

QStringList components(const QString& relative)
{
    if (relative.isEmpty()) return {};
    const auto parts = relative.split('/');
    check(parts.size() <= 64 && relative.size() < 16000, "目录层级或路径过长。");
    for (const auto& part : parts) validateName(part);
    return parts;
}

std::wstring native(const QString& path)
{
    return (QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(path)).toStdWString();
}

bool isDriveRoot(const QString& path)
{
    if (path.size() != 3 || !path.endsWith(":/")) return false;
    const auto letter = path.front().toLatin1();
    return (letter >= 'A' && letter <= 'Z') || (letter >= 'a' && letter <= 'z');
}

bool fixedDrive(const QString& root)
{
    return isDriveRoot(root) && GetDriveTypeW(QDir::toNativeSeparators(root).toStdWString().c_str()) == DRIVE_FIXED;
}

std::vector<FileEntry> fixedDrives()
{
    const auto mask = GetLogicalDrives();
    check(mask != 0, "无法获取磁盘列表。");
    std::vector<FileEntry> result;
    for (int index = 0; index < 26; ++index) {
        if (!(mask & (1u << index))) continue;
        const auto root = QString(QChar('A' + index)) + ":/";
        if (fixedDrive(root)) result.push_back({root.toStdWString(), true});
    }
    return result;
}

// Keep every ancestor open without delete sharing until the last child handle closes.
class Directory {
    std::vector<Handle> parents;

    void pin()
    {
        auto handle = open(native(path), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, OPEN_EXISTING);
        const auto info = inspect(handle.get());
        check(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY, "指定的目录不存在。");
        parents.push_back(std::move(handle));
    }

public:
    QString path;

    explicit Directory(const QString& base, const QString& relative = {})
    {
        // QDir::fromNativeSeparators can strip a Windows device prefix before validation.
        auto root = base;
        root.replace('\\', '/');
        check(fixedDrive(root.left(3)), "请选择本机固定磁盘上的普通目录。");
        path = root.left(3);
        pin();
        const auto parts = components(root.mid(3)) + components(relative);
        for (const auto& part : parts) {
            path = child(part);
            pin();
        }
    }

    QString child(const QString& name) const
    {
        validateName(name);
        return path + (path.endsWith('/') ? "" : "/") + name;
    }
};

QString uniqueName(const QString& name, int index, bool directory)
{
    if (!index) return name;
    const auto dot = directory ? -1 : name.lastIndexOf('.');
    const auto suffix = QStringLiteral(" (%1)").arg(index + 1);
    const auto prefix = [](const QString& text, qsizetype length) {
        if (length < text.size() && length > 0 && text.at(length - 1).isHighSurrogate()) --length;
        return text.left(length);
    };
    const auto budget = 255 - suffix.size();
    if (dot <= 0) return prefix(name, budget) + suffix;

    // Keep at least the first complete character of the stem, even for a very long extension.
    const auto minimum = name.front().isHighSurrogate() ? 2 : 1;
    auto extension = prefix(name.mid(dot), budget - minimum);
    while (extension.endsWith(' ') || extension.endsWith('.')) extension.chop(1);
    return prefix(name.left(dot), budget - extension.size()) + suffix + extension;
}

QString createFolder(const Directory& parent, const QString& name, Progress& progress)
{
    for (int i = 0; i < 10000; ++i) {
        const auto candidate = uniqueName(name, i, true);
        const auto path = native(parent.child(candidate));
        const auto error = progress.commit([&] { return CreateDirectoryW(path.c_str(), nullptr) ? ERROR_SUCCESS : GetLastError(); });
        if (!error) return candidate;
        check(error == ERROR_ALREADY_EXISTS, "无法在目标位置新建目录。");
    }
    throw std::runtime_error("目标位置存在过多同名目录。");
}

std::uint64_t fileSize(const BY_HANDLE_FILE_INFORMATION& info)
{
    return std::uint64_t(info.nFileSizeHigh) << 32 | info.nFileSizeLow;
}

Handle openSource(const Directory& parent, const QString& name)
{
    auto file = open(native(parent.child(name)), GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    const auto info = inspect(file.get());
    check(!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info.nNumberOfLinks == 1,
          "不能传输目录链接或硬链接。");
    return file;
}

std::vector<FileEntry> list(const Directory& dir, const Progress& progress, bool copying = false)
{
    std::vector<FileEntry> result;
    WIN32_FIND_DATAW data{};
    const auto mask = dir.path + (dir.path.endsWith('/') ? "*" : "/*");
    const auto raw = FindFirstFileExW(native(mask).c_str(), FindExInfoBasic, &data, FindExSearchNameMatch,
                                      nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (raw == INVALID_HANDLE_VALUE) {
        check(GetLastError() == ERROR_FILE_NOT_FOUND, "目录不可读。");
        return {};
    }
    const std::unique_ptr<void, decltype(&FindClose)> finder(raw, FindClose);
    std::size_t chars = 0;
    do {
        progress.checkpoint();
        const auto name = QString::fromWCharArray(data.cFileName);
        if (name == "." || name == "..") continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            check(!copying, "所选目录包含链接或重解析点，请选择普通文件。");
            continue;
        }
        if (const auto error = nameError(name)) {
            if (copying) throw std::runtime_error(error);
            continue;
        }
        chars += name.size();
        check(result.size() < 50000 && chars <= 8 * 1024 * 1024, "目录内容过多，请选择子目录。");
        const bool folder = data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
        const auto size = (std::uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        result.push_back({name.toStdWString(), folder, folder ? 0 : size});
    } while (FindNextFileW(finder.get(), &data));
    check(GetLastError() == ERROR_NO_MORE_FILES, "目录读取中断。");
    std::ranges::sort(result, [](const FileEntry& a, const FileEntry& b) {
        if (a.directory != b.directory) return a.directory;
        return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    return result;
}
}
