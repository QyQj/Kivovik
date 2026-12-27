module;
#include <windows.h>

module kivovik.session_display;

import kivovik.host_ipc;
import std;

namespace kivovik::sign_in {
using namespace std::chrono_literals;
using host::DisplayStatus;

SessionDisplay::SessionDisplay(std::shared_ptr<host::ConnectionLink> link) : link_(std::move(link)) {}

bool SessionDisplay::attached() const
{
    const auto status = link_->state().display.status.load();
    return status == DisplayStatus::running || status == DisplayStatus::restoring;
}

bool SessionDisplay::active() const
{
    const auto& display = link_->state().display;
    const auto checked = display.checked.load();
    return checked && !display.release.load() && display.status.load() == DisplayStatus::running
        && GetTickCount64() - checked < host::DisplayRequest::handoffTimeoutMs;
}

bool SessionDisplay::matches(const VideoSettings& settings) const
{
    const auto& display = link_->state().display;
    return active() && settings.display == display.size && settings.virtualDisplay == display.mode;
}

void SessionDisplay::activate(const VideoSettings& settings)
{
    if (cancelled_ || !settings.virtualDisplay || !validVirtualDisplay(settings.display, *settings.virtualDisplay)
        || !link_->live()) throw std::runtime_error("虚拟屏请求无效。");
    auto& display = link_->state().display;
    const auto status = display.status.load();
    if (status != DisplayStatus::idle && status != DisplayStatus::failed && status != DisplayStatus::restored)
        throw std::runtime_error("请先恢复当前显示器。");
    display.release = false;
    display.size = settings.display;
    display.mode = *settings.virtualDisplay;
    display.error = {};
    display.status = DisplayStatus::requested;
    const auto until = std::chrono::steady_clock::now() + 24s;
    while (!cancelled_ && !link_->state().closing && std::chrono::steady_clock::now() < until) {
        if (active()) return;
        if (display.status == DisplayStatus::failed) {
            if (display.error.front()) throw std::runtime_error(display.error.data());
            throw std::runtime_error("Windows 无法启动虚拟屏。");
        }
        std::this_thread::sleep_for(20ms);
    }
    display.release = true;
    if (cancelled_ || link_->state().closing) throw std::runtime_error("会话已结束，已取消虚拟屏切换。");
    throw std::runtime_error("等待虚拟屏就绪超时。");
}

void SessionDisplay::cancel()
{
    cancelled_ = true;
    link_->state().display.release = true;
}

void SessionDisplay::restore()
{
    auto& display = link_->state().display;
    display.release = true;
    const auto until = std::chrono::steady_clock::now() + 15s;
    while (std::chrono::steady_clock::now() < until) {
        if (display.status == DisplayStatus::restored) return;
        // The broker owns restoration after the stream disconnects.
        if (cancelled_ || !link_->live()) throw std::runtime_error("会话已结束，已停止等待虚拟屏恢复。");
        if (display.status == DisplayStatus::failed) {
            if (display.error.front()) throw std::runtime_error(display.error.data());
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    throw std::runtime_error("Windows 未能确认虚拟屏恢复。");
}
}
