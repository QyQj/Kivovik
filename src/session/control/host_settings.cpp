module;
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <QCoreApplication>
#include <QDir>
#include <QSettings>
#include <QSslCertificate>

module kivovik.session;

import kivovik.settings;
import kivovik.sign_in;
import kivovik.startup;
import :host_panel;
import :identity;
import :state;
import std;

namespace kivovik {
namespace {
constexpr std::array<std::string_view, 9> operations{
    "logon", "logon-host", "stop-logon", "enable", "disable", "start", "grant", "revoke", "forget"
};

void flush(QSettings& boot)
{
    boot.sync();
    if (boot.status() != QSettings::NoError) throw std::runtime_error("无法保存开机访问配置。");
}

void updatePeer(QSettings& boot, QSettings& profile, const QString& id, HostChange change)
{
    const auto group = "peers/" + id;
    if (change == HostChange::forget) {
        boot.remove(group);
        return;
    }
    if (change == HostChange::grant) {
        const auto name = profile.value(group + "/name").toString();
        if (name.isEmpty()) throw std::runtime_error("未找到待授权的配对设备。");
        boot.setValue(group + "/name", name);
    }
    const auto key = group + "/" + desktopPermission;
    boot.setValue(key, change == HostChange::grant && profile.value(key, true).toBool());
}

void startListener()
{
    if (!startup::startHost()) throw std::runtime_error("无法启动远程连接服务。");
    session_detail::HostPanel::waitForListener(false);
}

void stopListener(bool local)
{
    QSettings boot(bootProfilePath(), QSettings::NativeFormat);
    boot.setFallbacksEnabled(false);
    boot.setValue("LogonEnabled", 1);
    boot.setValue("Enabled", 0);
    flush(boot);
    boot.remove("peers");
    boot.remove("identity");
    flush(boot);
    startup::configureHost(false, local);
}

void enableListener(bool local)
{
    startup::configureHost(true, local);
    try {
        auto profile = openDeviceProfile(QStringLiteral("default"));
        QSettings boot(bootProfilePath(), QSettings::NativeFormat);
        boot.setFallbacksEnabled(false);
        if (!saveBootIdentity(boot, loadIdentity(profile, true)))
            throw std::runtime_error("无法保存开机设备身份。");
        boot.remove("peers");
        profile.beginGroup("peers");
        const auto ids = profile.childGroups();
        profile.endGroup();
        for (const auto& id : ids) {
            if (validPeerId(id.toStdString())) updatePeer(boot, profile, id, HostChange::grant);
        }
        if (profile.status() != QSettings::NoError) throw std::runtime_error("无法读取设备配对记录。");
        boot.setValue("Enabled", 1);
        flush(boot);
        startListener();
    } catch (...) {
        stopListener(local);
        throw;
    }
}

void logon(bool enabled, bool local)
{
    startup::configureLogon(enabled, local);
    QSettings boot(bootProfilePath(), QSettings::NativeFormat);
    boot.setValue("LogonEnabled", int(enabled));
    flush(boot);
}
}

// Only the fixed operation, owner SID, network scope and optional device ID cross the UAC boundary.
void changeHost(HostChange change, bool loopback, std::string_view peer)
{
    const auto name = operations.at(std::to_underlying(change));
    const auto parameters = std::format(L"--host-settings {} {} {} {}", std::wstring(name.begin(), name.end()),
        startup::currentOwner(), loopback ? L"local" : L"lan", std::wstring(peer.begin(), peer.end()));
    const auto path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath()).toStdWString();
    const auto folder = QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toStdWString();
    SHELLEXECUTEINFOW request{sizeof(request)};
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.lpVerb = L"runas";
    request.lpFile = path.c_str();
    request.lpParameters = parameters.c_str();
    request.lpDirectory = folder.c_str();
    request.nShow = SW_HIDE;
    if (!ShellExecuteExW(&request))
        throw std::runtime_error(GetLastError() == ERROR_CANCELLED ? "已取消管理员授权，设置未更改。" : "无法启动系统设置。");
    const std::unique_ptr<void, decltype(&CloseHandle)> child(request.hProcess, CloseHandle);
    DWORD result{};
    if (!child || WaitForSingleObject(child.get(), INFINITE) != WAIT_OBJECT_0
        || !GetExitCodeProcess(child.get(), &result) || result)
        throw std::runtime_error("系统设置未能完成，请检查管理员授权和服务状态。");
}

void applyHostSettings(std::span<char*> args)
{
    if (args.size() < 3 || !IsUserAnAdmin()
        || startup::currentOwner() != QString::fromLatin1(args[1]).toStdWString())
        throw std::runtime_error("请使用当前登录帐户的管理员权限更改开机设置。");
    const auto it = std::ranges::find(operations, std::string_view(args[0]));
    const auto change = HostChange(it - operations.begin());
    const auto local = std::string_view(args[2]) == "local";
    const bool device = change == HostChange::grant || change == HostChange::revoke || change == HostChange::forget;
    if (it == operations.end() || (!local && std::string_view(args[2]) != "lan")
        || args.size() != (device ? 4u : 3u) || (device && !validPeerId(args[3])))
        throw std::runtime_error("开机设置参数无效。");

    if (change == HostChange::logon || change == HostChange::logonAndHost) {
        logon(true, local);
        if (change == HostChange::logonAndHost) {
            try { enableListener(local); }
            catch (...) { logon(false, local); throw; }
        }
        return;
    }
    if (!sign_in::bootOwner()) throw std::runtime_error("当前帐户未配置开机自启。");
    if (change == HostChange::enable) {
        if (!sign_in::startAfterSignIn()) throw std::runtime_error("请先开启开机自启。");
        if (sign_in::bootEnabled()) startListener();
        else enableListener(local);
    } else if (change == HostChange::stopLogon || change == HostChange::disable) {
        if (sign_in::bootEnabled()) stopListener(local);
        if (change == HostChange::stopLogon) logon(false, local);
    } else if (change == HostChange::start) {
        startListener();
    } else {
        auto profile = openDeviceProfile(QStringLiteral("default"));
        QSettings boot(bootProfilePath(), QSettings::NativeFormat);
        boot.setFallbacksEnabled(false);
        if (!sign_in::bootEnabled() || (change == HostChange::grant
            && boot.value("identity/certificate").toByteArray() != profile.value("identity/certificate").toByteArray()))
            throw std::runtime_error("开机设备身份和当前设备不匹配。");
        updatePeer(boot, profile, QString::fromLatin1(args[3]), change);
        flush(boot);
    }
}
}
