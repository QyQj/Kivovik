module;
#include <windows.h>
#include <QCoreApplication>
#include <QDir>

module kivovik.startup;

import std;

namespace kivovik::startup {
namespace {
std::optional<QDir> registeredDirectory()
{
    wchar_t installed[32768]{};
    DWORD bytes = sizeof(installed);
    const auto result = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Kivovik)", L"InstallDirectory",
                                     RRF_RT_REG_SZ, nullptr, installed, &bytes);
    if (result == ERROR_SUCCESS) {
        const QDir directory(QString::fromWCharArray(installed));
        if (!directory.isAbsolute()) throw std::runtime_error("安装目录无效，请重新安装 Kivovik。");
        return directory;
    }
    if (result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND)
        throw std::runtime_error("无法读取 Kivovik 安装目录。");

    return {};
}

void requirePlainPath(const std::filesystem::path& path, bool directory)
{
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        || bool(attributes & FILE_ATTRIBUTE_DIRECTORY) != directory)
        throw std::runtime_error("开机程序路径无效或使用了链接，请检查 " + QString::fromStdWString(path.native()).toStdString());
}
}

std::filesystem::path hostSettingsExecutable()
{
    const auto installed = registeredDirectory();
    if (installed && QDir(QCoreApplication::applicationDirPath()) != *installed)
        throw std::runtime_error("请使用已安装的 Kivovik 设置无人值守。");
    const auto path = installed ? installed->filePath("KivovikService.exe") : QCoreApplication::applicationFilePath();
    return QDir::toNativeSeparators(path).toStdWString();
}

std::wstring checkedRuntimeDirectory()
{
    const QDir source(QCoreApplication::applicationDirPath());
    if (const auto installed = registeredDirectory(); installed && source != *installed)
        throw std::runtime_error("请使用已安装的 Kivovik 设置无人值守。");

    const std::filesystem::path directory = QDir::toNativeSeparators(source.absolutePath()).toStdWString();
    auto current = directory.root_path();
    if (!directory.is_absolute() || directory.root_name().native().size() != 2 || current == directory
        || GetDriveTypeW(current.c_str()) != DRIVE_FIXED)
        throw std::runtime_error("请选择本地固定磁盘上的独立安装目录。");
    for (const auto& part : directory.relative_path()) {
        current /= part;
        requirePlainPath(current, true);
    }
    requirePlainPath(directory / L"tls", true);
    for (const auto* file : {L"Kivovik.exe", L"KivovikService.exe", L"KivovikStream.exe", L"KivovikWorker.exe",
                             L"Qt6Core.dll", L"Qt6Network.dll", L"tls\\qschannelbackend.dll"})
        requirePlainPath(directory / file, false);

    for (const auto* family : {"avcodec", "avutil", "swresample", "swscale"}) {
        const auto libraries = source.entryList({QString::fromLatin1(family) + "-*.dll"}, QDir::Files);
        if (libraries.isEmpty())
            throw std::runtime_error(std::format("缺少 {} 运行库，请使用完整的 Kivovik 安装包。", family));
        for (const auto& library : libraries) requirePlainPath(directory / library.toStdWString(), false);
    }
    return directory.native();
}
}
