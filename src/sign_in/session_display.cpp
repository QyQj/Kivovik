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
    return status == DisplayStatus::running || status == DisplayStatus::updating || status == DisplayStatus::restoring;
}

bool SessionDisplay::active(bool allowUpdate) const
{
    const auto& display = link_->state().display;
    const auto status = display.status.load();
    if (display.release) return false;
    if (status == DisplayStatus::updating) return allowUpdate;
    const auto checked = display.checked.load();
    return status == DisplayStatus::running && checked && GetTickCount64() - checked < host::DisplayRequest::handoffTimeoutMs;
}

bool SessionDisplay::matches(const VideoSettings& settings) const
{
    const auto& display = link_->state().display;
    return active() && settings.layout() == display.layout;
}

void SessionDisplay::activate(const VideoSettings& settings)
{
    const auto layout = settings.layout();
    if (cancelled_ || !settings.hasVirtualOutputs() || !validVirtualLayout(layout) || !link_->live())
        throw std::runtime_error("虚拟屏请求无效。");
    auto& display = link_->state().display;
    auto status = display.status.load();
    const bool updating = status == DisplayStatus::running;
    if (updating) {
        if (!active()) throw std::runtime_error("虚拟屏已失效。");
    } else {
        if (status != DisplayStatus::idle && status != DisplayStatus::failed && status != DisplayStatus::restored)
            throw std::runtime_error("虚拟屏正在切换。");
        display.release = false;
        display.error = {};
    }
    display.layout = layout;
    if (!display.status.compare_exchange_strong(status, updating ? DisplayStatus::updating : DisplayStatus::requested))
        throw std::runtime_error("虚拟屏状态已改变。");
    const auto until = std::chrono::steady_clock::now() + 27s;
    while (!cancelled_ && !link_->state().closing && std::chrono::steady_clock::now() < until) {
        if (active()) {
            if (updating && display.updateError.front()) throw std::runtime_error(display.updateError.data());
            return;
        }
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
