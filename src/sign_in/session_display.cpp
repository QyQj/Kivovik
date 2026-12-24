module;
#include <windows.h>

module kivovik.session_display;

import kivovik.sign_in;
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
        && GetTickCount64() - checked < 1500;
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
    const auto until = std::chrono::steady_clock::now() + 18s;
    while (!cancelled_ && std::chrono::steady_clock::now() < until) {
        if (active()) return;
        if (display.status == DisplayStatus::failed) {
            if (display.error.front()) throw std::runtime_error(display.error.data());
            throw std::runtime_error("Windows 无法启动虚拟屏。");
        }
        std::this_thread::sleep_for(20ms);
    }
    display.release = true;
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
    const auto until = std::chrono::steady_clock::now() + 9s;
    while (std::chrono::steady_clock::now() < until) {
        if (display.status == DisplayStatus::restored) return;
        if (display.status == DisplayStatus::failed) break;
        std::this_thread::sleep_for(20ms);
    }
    throw std::runtime_error("Windows 未能确认虚拟屏恢复。");
}

int holdSessionDisplay(std::wstring ticket)
{
    host::ConnectionLink link(std::move(ticket));
    auto& state = link.state();
    auto& display = state.display;
    if (!link.live() || display.status != DisplayStatus::starting || display.release)
        return ERROR_ACCESS_DENIED;
    const std::unique_ptr<void, decltype(&CloseHandle)> service(
        OpenProcess(SYNCHRONIZE, FALSE, state.service), CloseHandle);
    const std::unique_ptr<void, decltype(&CloseHandle)> stream(
        OpenProcess(SYNCHRONIZE, FALSE, state.stream), CloseHandle);
    if (!service || !stream) return ERROR_ACCESS_DENIED;
    const HANDLE wait[]{service.get(), stream.get()};
    try {
        const auto target = currentSession();
        const auto size = display.size;
        const auto mode = display.mode;
        if (!validVirtualDisplay(size, mode) || !allowedDisplaySession(target))
            throw std::runtime_error("虚拟屏需要可用的本地控制台。");
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        DesktopVideo layout;
        layout.setSettings({.display = size, .virtualDisplay = mode});
        while (!display.release && !state.closing && WaitForMultipleObjects(2, wait, FALSE, 0) == WAIT_TIMEOUT) {
            if (!allowedDisplaySession(target) || !layout.virtualDisplayIntact())
                throw std::runtime_error("活动桌面或虚拟屏布局已改变。");
            display.checked = GetTickCount64();
            display.status = DisplayStatus::running;
            if (WaitForMultipleObjects(2, wait, FALSE, 100) != WAIT_TIMEOUT) break;
        }
        display.status = DisplayStatus::restoring;
        layout.setSettings({});
        display.status = DisplayStatus::restored;
        return ERROR_SUCCESS;
    } catch (const std::exception& error) {
        const std::string_view reason(error.what());
        std::copy_n(reason.data(), std::min(reason.size(), display.error.size() - 1), display.error.data());
        display.status = DisplayStatus::failed;
        return ERROR_GEN_FAILURE;
    }
}
}
