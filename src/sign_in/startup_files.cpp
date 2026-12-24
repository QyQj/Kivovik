module;
#include <windows.h>
#include <shlobj.h>
#include <sddl.h>
#include <aclapi.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QScopeGuard>

module kivovik.startup;

import kivovik.sign_in;
import kivovik.host_ipc;
import std;

namespace kivovik::startup {
namespace {
QDir programDirectory()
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

    PWSTR path{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT, nullptr, &path)))
        throw std::runtime_error("找不到 Program Files。");
    const auto freePath = qScopeGuard([&] { CoTaskMemFree(path); });
    return QDir(QDir(QString::fromWCharArray(path)).filePath("Kivovik"));
}

bool protectedDirectory(const std::wstring& path)
{
    PSID owner{};
    PACL acl{};
    PSECURITY_DESCRIPTOR security{};
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            &owner, nullptr, &acl, nullptr, &security)) return false;
    const auto release = qScopeGuard([&] { LocalFree(security); });
    const auto privileged = [](PSID sid) {
        return IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid);
    };
    SECURITY_DESCRIPTOR_CONTROL flags{};
    DWORD revision{};
    if (!owner || !privileged(owner) || !acl || !GetSecurityDescriptorControl(security, &flags, &revision)
        || !(flags & SE_DACL_PROTECTED)) return false;
    for (DWORD index = 0; index < acl->AceCount; ++index) {
        void* raw{};
        if (!GetAce(acl, index, &raw)) return false;
        const auto ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE
            || (!privileged(&ace->SidStart) && (ace->Mask & ~(FILE_GENERIC_READ | FILE_GENERIC_EXECUTE)))) return false;
    }
    return true;
}

void requireRealDirectory(const QString& path)
{
    const auto attributes = GetFileAttributesW(path.toStdWString().c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
        || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("开机程序目录不存在或使用了目录链接。");
}

void copyRuntime(const QDir& source, const QDir& target, bool root)
{
    const QStringList folders{"generic", "iconengines", "imageformats", "networkinformation", "platforms",
                              "qml", "tls", "translations"};
    const QStringList libraries{"Qt6*.dll", "avcodec-*.dll", "avutil-*.dll", "swresample-*.dll", "swscale-*.dll",
                                "msvcp*.dll", "vcruntime*.dll", "concrt*.dll", "vccorlib*.dll",
                                "d3dcompiler_47.dll", "dxcompiler.dll", "dxil.dll"};
    const QStringList applications{"Kivovik.exe", "KivovikService.exe", "KivovikStream.exe", "KivovikWorker.exe"};
    for (const auto& entry : source.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto name = entry.fileName();
        const auto destination = target.filePath(name);
        if (entry.isDir()) {
            if (root && !folders.contains(name)) continue;
            requireRealDirectory(entry.filePath());
            if (!target.exists(name) && !target.mkdir(name)) throw std::runtime_error("无法创建开机运行库目录。");
            requireRealDirectory(destination);
            copyRuntime(QDir(entry.filePath()), QDir(destination), false);
            continue;
        }
        if (root && !applications.contains(name) && !QDir::match(libraries, name)) continue;
        if (!root && !QDir::match({"*.dll", "*.qml", "qmldir", "*.js", "*.mjs", "*.qmltypes", "*.qm",
                                   "*.png", "*.svg", "*.ttf", "*.qsb", "*.qmlc"}, name)) continue;
        const auto from = QDir::toNativeSeparators(entry.filePath()).toStdWString();
        const auto to = QDir::toNativeSeparators(destination).toStdWString();
        const auto attributes = GetFileAttributesW(to.c_str());
        if ((GetFileAttributesW(from.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)
            || (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT)))
            throw std::runtime_error("开机运行库不能使用文件链接。");
        if (!CopyFileW(from.c_str(), to.c_str(), FALSE))
            throw std::runtime_error(std::format("无法安装开机运行库 {} (Windows {})。", name.toStdString(), GetLastError()));
    }
}
}

std::wstring installedDirectory()
{
    return QDir::toNativeSeparators(programDirectory().absolutePath()).toStdWString();
}

bool installedRuntime()
{
    return QDir(QCoreApplication::applicationDirPath()) == programDirectory();
}

std::wstring preferencesDirectory()
{
    const QDir program(QCoreApplication::applicationDirPath());
    if (sign_in::bootOwner() && program == programDirectory()) {
        wchar_t path[32768]{};
        DWORD bytes = sizeof(path);
        if (!RegGetValueW(HKEY_LOCAL_MACHINE, host::settingsKey, L"PreferencesDirectory", RRF_RT_REG_SZ,
                          nullptr, path, &bytes)) {
            const QDir original(QString::fromWCharArray(path));
            if (original.isAbsolute() && original.exists("Kivovik.ini")) return original.absolutePath().toStdWString();
        }
    }
    return program.absolutePath().toStdWString();
}

std::wstring installFiles()
{
    const QDir source(QCoreApplication::applicationDirPath());
    const QStringList required{"Kivovik.exe", "KivovikService.exe", "KivovikStream.exe", "KivovikWorker.exe", "Qt6Core.dll", "Qt6Network.dll",
                               "Qt6Gui.dll", "Qt6Qml.dll", "Qt6Quick.dll", "Qt6QuickControls2.dll",
                               "qml/QtQuick/Controls/FluentWinUI3/qmldir", "platforms/qwindows.dll", "tls/qschannelbackend.dll"};
    for (const auto& file : required)
        if (!QFile::exists(source.filePath(file)))
            throw std::runtime_error("缺少 " + file.toStdString() + "，请使用完整的 Kivovik 安装包。");

    for (const auto* family : {"avcodec", "avutil", "swresample", "swscale"}) {
        if (source.entryList({QString::fromLatin1(family) + "-*.dll"}, QDir::Files).isEmpty())
            throw std::runtime_error(std::format("缺少 {} 运行库，请使用完整的 Kivovik 安装包。", family));
    }
    const auto target = programDirectory();
    const auto directory = installedDirectory();
    PSECURITY_DESCRIPTOR security{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)",
            SDDL_REVISION_1, &security, nullptr))
        throw std::runtime_error("无法设置开机程序目录权限。");
    const auto release = qScopeGuard([&] { LocalFree(security); });
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security, FALSE};
    const bool created = CreateDirectoryW(directory.c_str(), &attributes);
    if (!created && GetLastError() != ERROR_ALREADY_EXISTS)
        throw std::runtime_error("无法创建开机程序目录，请检查安装路径并以管理员身份打开 Kivovik。");
    requireRealDirectory(target.absolutePath());
    if (!created && ((source != target && !sign_in::bootOwner()) || !protectedDirectory(directory)))
        throw std::runtime_error("开机程序目录的归属或写入权限异常，已停止更新。");
    if (source != target) copyRuntime(source, target, true);
    return directory;
}
}
