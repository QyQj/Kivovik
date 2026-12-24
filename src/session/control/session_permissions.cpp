module;
#include <QSettings>
#include <QSslCertificate>

module kivovik.session;

import kivovik.sign_in;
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

bool validPeerId(std::string_view id)
{
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

void Session::revoke(std::string_view deviceId)
{
    if (!validPeerId(deviceId)) return;
    try {
        if (impl->bootListening()) changeHost(HostChange::revoke, impl->loopback, deviceId);
    } catch (const std::exception& error) {
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return;
    }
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
    try {
        if (impl->bootListening()) changeHost(HostChange::forget, impl->loopback, deviceId);
    } catch (const std::exception& error) {
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return;
    }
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

bool session_detail::Context::savePairing(const QByteArray& id)
{
    if (!persist()) return false;
    if (!bootListening()) return true;
    try {
        changeHost(HostChange::grant, loopback, id.toStdString());
        return true;
    } catch (const std::exception& error) {
        view.message = QString::fromUtf8(error.what()).toStdWString();
        return false;
    }
}

void session_detail::Context::disableBootListener()
{
    changeHost(HostChange::disable, loopback);
    panel.reset();
    view.listenEnabled = listener.isListening();
}

void session_detail::Context::enableBootListener()
{
    if (!bootListening()) changeHost(HostChange::enable, loopback);
    attachPanel();
}

bool Session::setStartup(bool enabled)
{
    if (!impl->managesBoot || (enabled && impl->view.state != SessionState::idle)) return false;
    if (enabled == startupEnabled()) return true;
    const bool listening = impl->view.listenEnabled;
    const auto scope = impl->loopback ? ListenScope::loopback : ListenScope::lan;
    const bool handoff = enabled && impl->listener.isListening();
    if (handoff) {
        impl->listener.close();
        impl->view.listenEnabled = false;
    }
    try {
        const auto change = !enabled ? HostChange::stopLogon
            : listening ? HostChange::logonAndHost : HostChange::logon;
        changeHost(change, impl->loopback);
        if (enabled && listening) {
            impl->enableBootListener();
            impl->view.listenEnabled = true;
        } else if (!enabled) {
            impl->panel.reset();
            impl->view.listenEnabled = impl->listener.isListening();
            if (listening && !setListening(true, sessionPort, scope)) return false;
        }
        if (!enabled) impl->view.message = L"已关闭开机自启。";
        else if (listening) impl->view.message = L"已开启开机自启，已授权的设备可在 Windows 登录前连接。";
        else impl->view.message = L"登录 Windows 后将自动启动，未开启本机被控。";
        return true;
    } catch (const std::exception& error) {
        if (handoff && !impl->bootListening() && !setListening(true, sessionPort, scope)) return false;
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return false;
    }
}
}
