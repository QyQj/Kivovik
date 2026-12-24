module;
#include <windows.h>
#include <QSettings>

module kivovik.session;

import kivovik.startup;
import kivovik.sign_in;
import kivovik.host_ipc;
import :state;
import :host_panel;
import :stream_process;
import std;

namespace kivovik::session_detail {
using namespace std::chrono_literals;

void Context::attachPanel()
{
    if (!startup::startHost()) throw std::runtime_error("无法启动远程连接服务。");
    const auto until = Clock::now() + 6s;
    while (Clock::now() < until) {
        try {
            auto next = std::make_unique<HostPanel>(false);
            if (next->online()) {
                next->refresh(!transport);
                if (next->status.listenEnabled) {
                    panel = std::move(next);
                    return;
                }
            }
        } catch (const std::exception&) {
            // SCM announces SERVICE_RUNNING before Qt creates the status section.
            if (Clock::now() + 50ms >= until) throw;
        }
        std::this_thread::sleep_for(50ms);
    }
    throw std::runtime_error("远程连接服务未能开始监听，请检查服务状态和端口。");
}

void Context::updatePanel(Clock::time_point now)
{
    if (now < nextPanelCheck) return;
    nextPanelCheck = now + 80ms;
    if (onService()) {
        updateHost();
        panel->publish(view, remoteId.toStdString(), panel->needsGrant);
        return;
    }
    if (now >= nextPermissionCheck) {
        nextPermissionCheck = now + 1s;
        if (!panel->online()) {
            panel.reset();
            view.listenEnabled = false;
            view.message = L"远程连接服务已停止。";
            return;
        }
    }
    if (!panel->refresh(!transport && !reconnect)) return;
    const auto& host = panel->remote;
    if (!host.needsGrant || !host.request || panel->approved != host.request || panel->saved == host.request) return;
    const QByteArray id(host.peer.data());
    const auto group = peerGroup(id);
    if (id.size() != 64 || QByteArray::fromHex(id).toHex() != id || !host.name.front()
        || store.contains(group + desktopPermission)) {
        panel->send(HostCommand::reject);
        return;
    }
    store.setValue(group + "name", QString::fromWCharArray(host.name.data()));
    store.setValue(group + desktopPermission, true);
    if (!persist()) {
        store.remove(group.chopped(1));
        panel->send(HostCommand::reject);
        return;
    }
    panel->saved = host.request;
    panel->send(HostCommand::granted);
}

void Context::updateHost()
{
    const auto command = panel->takeCommand();
    if (!transport) return;
    if (command == HostCommand::disconnect || command == HostCommand::reject) {
        endByUser(L"已结束远控或取消配对。");
        return;
    }
    if (phase == Phase::approval && (!localApproval || panel->needsGrant || !pairedControl())) {
        if (!panel->canPair() && (!peerHasPairing || !pairedControl())) {
            deny(L"被控机已锁定或配对窗口已关闭。");
            return;
        }
        if (command == HostCommand::approve && panel->canPair()) confirmPairing(true);
        if (command == HostCommand::granted && panel->needsGrant && panel->canPair()) {
            store.sync();
            if (!pairedControl()) return deny(L"无法保存远控权限。");
            panel->needsGrant = false;
            checkApprovals();
        }
    }
    if (!stream) return;
    const auto now = Clock::now();
    if (now >= nextPermissionCheck) {
        nextPermissionCheck = now + 300ms;
        store.sync();
        if (!pairedControl()) return endByUser(L"已撤销该设备的控制权。");
    }
    stream->update();
    auto& state = stream->state();
    view.signInDesktop = state.desktop.load() != host::Desktop::user;
    view.audioActive = state.audioActive.load();
    if (state.traceReady.load()) view.traceId = state.trace.data();
    updateDesktopMessage();
}

void Context::launchStream()
{
    try {
        stream = std::make_unique<StreamProcess>(tls);
        stream->start(describePeer(), [this] {
            if (!stream) return;
            // The desktop broker can observe the disabled setting before the listener does.
            if (!sign_in::bootEnabled()) endByUser(L"已停止接受本机控制。");
            else finish(L"远程串流进程已结束。", true);
        });
        phase = Phase::delegated;
        view.state = SessionState::hosting;
        view.signInDesktop = true;
        updateDesktopMessage();
    } catch (const std::exception& error) {
        deny(QString::fromUtf8(error.what()).toStdWString());
    }
}
}
