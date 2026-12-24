module;
#include <QSettings>
#include <QSslCertificate>

module kivovik.session;

import kivovik.settings;
import kivovik.sign_in;
import kivovik.startup;
import :identity;
import :state;
import :host_panel;
import :reconnect_plan;
import std;

namespace kivovik {
std::vector<TrustedDevice> Session::trustedDevices() const
{
    std::vector<TrustedDevice> devices;
    auto& store = impl->store;
    const bool allowPaired = impl->bootListening();
    store.beginGroup("peers");
    for (const auto& id : store.childGroups()) {
        const auto name = store.value(id + "/name").toString();
        if (!name.isEmpty())
            devices.push_back({id.toStdString(), name.toStdWString(), store.value(id + "/" + desktopPermission, allowPaired).toBool()});
    }
    store.endGroup();
    return devices;
}

static bool validPeerId(std::string_view id)
{
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

void Session::revoke(std::string_view deviceId)
{
    if (!validPeerId(deviceId)) return;
    const QByteArray id(deviceId.data(), static_cast<qsizetype>(deviceId.size()));
    impl->store.setValue(impl->peerGroup(id) + desktopPermission, false);
    if (impl->incoming && !impl->remoteId.isEmpty() && impl->remoteId == id)
        impl->endByUser(L"已撤销该设备的控制权。");
    if (!impl->persist()) {
        setListening(false);
        impl->view.message = L"权限变更无法写入磁盘，已关闭入站控制。";
    }
}

void Session::forget(std::string_view deviceId)
{
    if (!validPeerId(deviceId)) return;
    const QByteArray id(deviceId.data(), static_cast<qsizetype>(deviceId.size()));
    impl->store.remove(impl->peerGroup(id).chopped(1));
    if (impl->remoteId == id || (impl->reconnect && impl->reconnect->device == deviceId))
        impl->endByUser(L"已取消配对。");
    if (!impl->persist()) {
        setListening(false);
        impl->view.message = L"配对变更无法写入磁盘，已关闭入站控制。";
    }
}

bool session_detail::Context::bootListening() const
{
    return managesBoot && sign_in::bootOwner() && sign_in::bootEnabled();
}

bool Session::startupEnabled() const { return impl->managesBoot && sign_in::startAfterSignIn(); }

bool session_detail::Context::pairedControl() const
{
    const auto grant = store.value(peerGroup() + desktopPermission);
    if (grant.isValid()) return grant.toBool();
    // Pairing as a controller creates a name without a grant. Explicit revocation above always wins.
    return store.contains(peerGroup() + "name") && bootListening();
}

bool session_detail::Context::syncBootDevices(bool provision)
{
    QSettings boot(bootProfilePath(), QSettings::NativeFormat);
    boot.setFallbacksEnabled(false);
    const auto certificate = identity.certificate.toDer();
    if (provision || boot.value("identity/certificate").toByteArray() != certificate) {
        if (!saveBootIdentity(boot, identity)) return false;
    }
    boot.beginGroup("peers");
    auto unused = boot.childGroups();
    store.beginGroup("peers");
    for (const auto& id : store.childGroups()) {
        const auto name = store.value(id + "/name").toString();
        if (!validPeerId(id.toStdString()) || name.isEmpty()) continue;
        unused.removeAll(id);
        boot.setValue(id + "/name", name);
        boot.setValue(id + "/" + desktopPermission, store.value(id + "/" + desktopPermission, true).toBool());
    }
    store.endGroup();
    for (const auto& id : unused) boot.remove(id);
    boot.endGroup();
    boot.sync();
    if (boot.status() != QSettings::NoError) {
        boot.setValue("Enabled", 0);
        return false;
    }
    return true;
}

void session_detail::Context::disableBootListener()
{
    QSettings boot(bootProfilePath(), QSettings::NativeFormat);
    boot.setFallbacksEnabled(false);
    // Preserve the logon task when upgrading a profile that only had Enabled.
    boot.setValue("LogonEnabled", 1);
    boot.setValue("Enabled", 0);
    boot.sync();
    if (boot.status() != QSettings::NoError || sign_in::bootEnabled())
        throw std::runtime_error("无法停用开机访问，请检查 Windows 服务权限。");
    panel.reset();
    view.listenEnabled = listener.isListening();
    boot.remove("peers");
    boot.remove("identity");
    boot.sync();
    startup::configureHost(false, loopback);
    if (boot.status() != QSettings::NoError) throw std::runtime_error("无法清除开机设备身份或配对记录。");
}

void session_detail::Context::enableBootListener()
{
    if (bootListening()) {
        attachPanel();
        return;
    }
    startup::configureHost(true, loopback);
    try {
        if (!syncBootDevices(true)) throw std::runtime_error("无法保存开机设备身份或配对记录。");
        QSettings boot(bootProfilePath(), QSettings::NativeFormat);
        boot.setValue("Enabled", 1);
        boot.sync();
        if (boot.status() != QSettings::NoError || !bootListening())
            throw std::runtime_error("无法启用开机访问，请检查 Windows 服务权限。");
        listener.close();
        attachPanel();
    } catch (...) {
        disableBootListener();
        throw;
    }
}

bool Session::setStartup(bool enabled)
{
    if (!impl->managesBoot || (enabled && impl->view.state != SessionState::idle)) return false;
    if (enabled == startupEnabled()) return true;
    const bool listening = impl->view.listenEnabled;
    const auto scope = impl->loopback ? ListenScope::loopback : ListenScope::lan;
    try {
        if (!enabled && impl->bootListening()) impl->disableBootListener();
        startup::configureLogon(enabled, impl->loopback);
        QSettings boot(bootProfilePath(), QSettings::NativeFormat);
        boot.setValue("LogonEnabled", enabled ? 1 : 0);
        boot.sync();
        if (boot.status() != QSettings::NoError || startupEnabled() != enabled)
            throw std::runtime_error("无法保存开机自启配置。");
        if (enabled && listening) {
            try {
                impl->enableBootListener();
            } catch (...) {
                startup::configureLogon(false, impl->loopback);
                boot.setValue("LogonEnabled", 0);
                boot.sync();
                if (!impl->view.listenEnabled && !setListening(true, sessionPort, scope)) return false;
                throw;
            }
        } else if (!enabled && listening && !setListening(true, sessionPort, scope)) {
            return false;
        }
        if (!enabled) impl->view.message = L"已关闭开机自启。";
        else if (listening) impl->view.message = L"已开启开机自启，已授权的设备可在 Windows 登录前连接。";
        else impl->view.message = L"登录 Windows 后将自动启动，未开启本机被控。";
        return true;
    } catch (const std::exception& error) {
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return false;
    }
}
}
