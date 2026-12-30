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
std::optional<QDir> registeredDirectory(const wchar_t* name)
{
    wchar_t installed[32768]{};
    DWORD bytes = sizeof(installed);
    const auto result = RegGetValueW(HKEY_LOCAL_MACHINE, LR"(SOFTWARE\Kivovik)", name,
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

QDir systemDirectory(REFKNOWNFOLDERID folder)
{
    PWSTR path{};
    if (FAILED(SHGetKnownFolderPath(folder, KF_FLAG_DEFAULT, nullptr, &path)))
        throw std::runtime_error("找不到 Windows 程序目录。");
    const auto freePath = qScopeGuard([&] { CoTaskMemFree(path); });
    return QDir(QDir(QString::fromWCharArray(path)).filePath("Kivovik"));
}

QDir programDirectory()
{
    if (const auto client = registeredDirectory(L"InstallDirectory")) return *client;
    return systemDirectory(FOLDERID_ProgramFiles);
}

std::optional<QDir> serviceDirectory()
{
    const auto location = registeredDirectory(L"ServiceDirectory");
    if (!location) return {};
    const auto machine = systemDirectory(FOLDERID_ProgramFilesCommon);
    if (location->absolutePath().compare(machine.absolutePath(), Qt::CaseInsensitive))
        throw std::runtime_error("服务目录无效，请重新安装 Kivovik。");
    return machine;
}

using FileHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

FileHandle openDirectory(const std::wstring& path)
{
    const auto raw = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (raw == INVALID_HANDLE_VALUE)
        throw std::runtime_error(std::format("无法打开开机程序目录（Windows {}）。", GetLastError()));
    FileHandle directory(raw, CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("开机程序目录不存在或使用了目录链接。");
    return directory;
}

enum class FolderRole { drive, parent, installation };

bool protectedDirectory(HANDLE directory, FolderRole role)
{
    PSID owner{};
    PACL acl{};
    PSECURITY_DESCRIPTOR security{};
    if (GetSecurityInfo(directory, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
            &owner, nullptr, &acl, nullptr, &security)) return false;
    const auto release = qScopeGuard([&] { LocalFree(security); });
    const bool installation = role == FolderRole::installation;
    PSID installer{};
    if (!installation && !ConvertStringSidToSidW(
            L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &installer)) return false;
    const auto freeInstaller = qScopeGuard([&] { if (installer) LocalFree(installer); });
    const auto privileged = [installer](PSID sid) {
        return IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid)
            || (installer && EqualSid(sid, installer));
    };
    SECURITY_DESCRIPTOR_CONTROL flags{};
    DWORD revision{};
    if (!owner || !acl || (role != FolderRole::drive && !privileged(owner))) return false;
    if (installation && (!GetSecurityDescriptorControl(security, &flags, &revision)
        || !(flags & SE_DACL_PROTECTED))) return false;
    const DWORD replace = FILE_DELETE_CHILD | GENERIC_ALL
        | (role == FolderRole::drive ? 0 : DELETE | WRITE_DAC | WRITE_OWNER);
    for (DWORD index = 0; index < acl->AceCount; ++index) {
        void* raw{};
        if (!GetAce(acl, index, &raw)) return false;
        const auto ace = static_cast<ACCESS_ALLOWED_ACE*>(raw);
        if (!installation && (ace->Header.AceFlags & INHERIT_ONLY_ACE || ace->Header.AceType == ACCESS_DENIED_ACE_TYPE))
            continue;
        if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        const DWORD forbidden = installation ? ~(FILE_GENERIC_READ | FILE_GENERIC_EXECUTE) : replace;
        if (!privileged(&ace->SidStart) && (ace->Mask & forbidden)) return false;
    }
    return true;
}

std::vector<FileHandle> holdInstallParents(const std::filesystem::path& path)
{
    auto current = path.root_path();
    if (!path.is_absolute() || path.root_name().native().size() != 2 || current == path
        || GetDriveTypeW(current.c_str()) != DRIVE_FIXED)
        throw std::runtime_error("请选择本地固定磁盘上的独立安装目录。");
    std::vector<FileHandle> parents;
    parents.push_back(openDirectory(current.native()));
    if (!protectedDirectory(parents.back().get(), FolderRole::drive))
        throw std::runtime_error("安装磁盘允许其他用户替换程序目录。");
    for (const auto& part : path.parent_path().relative_path()) {
        current /= part;
        parents.push_back(openDirectory(current.native()));
        if (!protectedDirectory(parents.back().get(), FolderRole::parent))
            throw std::runtime_error("开机程序上级目录的归属或写入权限异常。");
    }
    return parents;
}

FileHandle openRuntimeFile(const std::wstring& path, const QString& name, bool source)
{
    const auto raw = CreateFileW(path.c_str(), source ? GENERIC_READ : GENERIC_WRITE | FILE_READ_ATTRIBUTES,
        source ? FILE_SHARE_READ : 0, nullptr, source ? OPEN_EXISTING : OPEN_ALWAYS,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        throw std::runtime_error(std::format("无法打开开机运行库 {}（Windows {}）。", name.toStdString(), error));
    }
    FileHandle file(raw, CloseHandle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(raw, &info))
        throw std::runtime_error(std::format("无法查询开机运行库属性（Windows {}）。", GetLastError()));
    if ((info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY))
        || (!source && info.nNumberOfLinks != 1))
        throw std::runtime_error("开机运行库不能使用文件链接。");
    return file;
}

void copyRuntimeFile(const QString& from, const QString& to, const QString& name)
{
    // Keep both checked handles until the copy finishes. OPEN_ALWAYS does not
    // truncate a pre-existing destination before its attributes are checked.
    const auto input = openRuntimeFile(QDir::toNativeSeparators(from).toStdWString(), name, true);
    const auto output = openRuntimeFile(QDir::toNativeSeparators(to).toStdWString(), name, false);
    std::array<std::byte, 65536> buffer;
    for (;;) {
        DWORD bytes{}, written{};
        if (!ReadFile(input.get(), buffer.data(), DWORD(buffer.size()), &bytes, nullptr))
            throw std::runtime_error(std::format("读取开机运行库失败（Windows {}）。", GetLastError()));
        if (!bytes) break;
        if (!WriteFile(output.get(), buffer.data(), bytes, &written, nullptr) || written != bytes)
            throw std::runtime_error(std::format("写入开机运行库失败（Windows {}）。", GetLastError()));
    }
    if (!SetEndOfFile(output.get()))
        throw std::runtime_error(std::format("安装开机运行库失败（Windows {}）。", GetLastError()));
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
            const auto sourceDirectory = openDirectory(QDir::toNativeSeparators(entry.filePath()).toStdWString());
            if (!target.exists(name) && !target.mkdir(name)) throw std::runtime_error("无法创建开机运行库目录。");
            const auto targetDirectory = openDirectory(QDir::toNativeSeparators(destination).toStdWString());
            copyRuntime(QDir(entry.filePath()), QDir(destination), false);
            continue;
        }
        if (root && !applications.contains(name) && !QDir::match(libraries, name)) continue;
        if (!root && !QDir::match({"*.dll", "*.qml", "qmldir", "*.js", "*.mjs", "*.qmltypes", "*.qm",
                                   "*.png", "*.svg", "*.ttf", "*.qsb", "*.qmlc"}, name)) continue;
        copyRuntimeFile(entry.filePath(), destination, name);
    }
}
}

bool installedRuntime()
{
    return QDir(QCoreApplication::applicationDirPath()) == programDirectory();
}

std::filesystem::path hostSettingsExecutable()
{
    const auto machine = serviceDirectory();
    const auto path = machine ? machine->filePath("Kivovik.exe") : QCoreApplication::applicationFilePath();
    return QDir::toNativeSeparators(path).toStdWString();
}

std::wstring preferencesDirectory()
{
    const auto client = programDirectory();
    QDir program(QCoreApplication::applicationDirPath());
    // The settings helper lives beside the services but keeps the original client preferences.
    if (program != client && program == systemDirectory(FOLDERID_ProgramFilesCommon)) program = client;
    if (sign_in::bootOwner() && program == client) {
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
    const auto machine = serviceDirectory();
    if (machine && source != *machine)
        throw std::runtime_error("请使用已安装的 Kivovik 设置无人值守。");
    QStringList required{"Kivovik.exe", "KivovikService.exe", "KivovikStream.exe", "KivovikWorker.exe",
                         "Qt6Core.dll", "Qt6Network.dll", "Qt6Gui.dll", "Qt6Qml.dll", "Qt6Quick.dll",
                         "Qt6QuickControls2.dll", "platforms/qwindows.dll", "tls/qschannelbackend.dll"};
    if (!machine) required.append("qml/QtQuick/Controls/FluentWinUI3/qmldir");
    for (const auto& file : required)
        if (!QFile::exists(source.filePath(file)))
            throw std::runtime_error("缺少 " + file.toStdString() + "，请使用完整的 Kivovik 安装包。");

    for (const auto* family : {"avcodec", "avutil", "swresample", "swscale"}) {
        if (source.entryList({QString::fromLatin1(family) + "-*.dll"}, QDir::Files).isEmpty())
            throw std::runtime_error(std::format("缺少 {} 运行库，请使用完整的 Kivovik 安装包。", family));
    }
    // Setup installs the service runtime directly. Never copy a writable client into it.
    if (machine) return QDir::toNativeSeparators(machine->absolutePath()).toStdWString();

    const auto target = programDirectory();
    const auto directory = QDir::toNativeSeparators(target.absolutePath()).toStdWString();
    const auto parents = holdInstallParents(directory);
    PSECURITY_DESCRIPTOR security{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)",
            SDDL_REVISION_1, &security, nullptr))
        throw std::runtime_error("无法设置开机程序目录权限。");
    const auto release = qScopeGuard([&] { LocalFree(security); });
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), security, FALSE};
    const bool created = CreateDirectoryW(directory.c_str(), &attributes);
    if (!created && GetLastError() != ERROR_ALREADY_EXISTS)
        throw std::runtime_error("无法创建开机程序目录，请检查安装路径并以管理员身份打开 Kivovik。");
    const auto installation = openDirectory(directory);
    if ((!created && source != target && !sign_in::bootOwner())
        || !protectedDirectory(installation.get(), FolderRole::installation))
        throw std::runtime_error("开机程序目录的归属或写入权限异常，已停止更新。");
    if (source != target) {
        const auto sourceDirectory = openDirectory(QDir::toNativeSeparators(source.absolutePath()).toStdWString());
        copyRuntime(source, target, true);
    }
    return directory;
}
}
