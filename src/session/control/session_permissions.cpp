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
    const bool startup = startupEnabled();
    store.beginGroup("peers");
    for (const auto& id : store.childGroups()) {
        const auto name = store.value(id + "/name").toString();
        if (!name.isEmpty())
            devices.push_back({id.toStdString(), name.toStdWString(), store.value(id + "/" + desktopPermission, startup).toBool()});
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

bool session_detail::Context::startupEnabled() const
{
    return managesBoot && sign_in::bootOwner() && sign_in::bootEnabled();
}

bool Session::startupEnabled() const { return impl->startupEnabled(); }

bool session_detail::Context::pairedControl() const
{
    const auto grant = store.value(peerGroup() + desktopPermission);
    if (grant.isValid()) return grant.toBool();
    // Pairing as a controller creates a name without a grant. Explicit revocation above always wins.
    return store.contains(peerGroup() + "name") && startupEnabled();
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

bool Session::setStartup(bool enabled)
{
    if (!impl->managesBoot || (enabled && (!impl->view.listenEnabled || impl->view.state != SessionState::idle)))
        return false;
    try {
        if (enabled && startupEnabled()) return true;
        if (enabled) startup::configure(true, impl->loopback);
        if (!sign_in::bootOwner()) return !enabled;
        QSettings boot(bootProfilePath(), QSettings::NativeFormat);
        boot.setFallbacksEnabled(false);
        boot.setValue("Enabled", 0);
        boot.sync();
        if (boot.status() != QSettings::NoError || sign_in::bootEnabled())
            throw std::runtime_error("无法更新开机访问，请检查 Windows 服务权限。");
        if (enabled) {
            if (!impl->syncBootDevices(true)) throw std::runtime_error("无法保存开机设备身份或配对记录。");
            boot.setValue("Enabled", 1);
        } else {
            impl->panel.reset();
            boot.remove("peers");
            boot.remove("identity");
            startup::configure(false, impl->loopback);
        }
        boot.sync();
        if (boot.status() != QSettings::NoError || startupEnabled() != enabled)
            throw std::runtime_error("无法保存开机配置。");
        if (enabled) {
            impl->listener.close();
            try {
                impl->attachPanel();
            } catch (...) {
                boot.setValue("Enabled", 0);
                boot.remove("peers");
                boot.remove("identity");
                boot.sync();
                startup::configure(false, impl->loopback);
                impl->view.listenEnabled = false;
                setListening(true, sessionPort, impl->loopback ? ListenScope::loopback : ListenScope::lan);
                throw;
            }
        } else if (impl->view.listenEnabled) {
            impl->view.listenEnabled = false;
            if (!setListening(true, sessionPort, impl->loopback ? ListenScope::loopback : ListenScope::lan)) return false;
        }
        impl->view.message = enabled ? L"已开启开机自启，已配对的设备可在 Windows 登录时连接。" : L"已关闭开机自启。";
        return true;
    } catch (const std::exception& error) {
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return false;
    }
}
}
