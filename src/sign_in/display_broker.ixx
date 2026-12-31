module;
#include <windows.h>

export module kivovik.display_broker;

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.video;
import kivovik.virtual_device;
import kivovik.worker_display;

namespace kivovik::sign_in {
using namespace std::chrono_literals;

export class DisplayBroker {
public:
    explicit DisplayBroker(host::ConnectionLink& link)
        : connection(link.state()), request(connection.display),
          region(WorkerDisplay::name(link.ticket()), sizeof(WorkerDisplay), true),
          plan(*std::construct_at(static_cast<WorkerDisplay*>(region.data())))
    {
        plan.broker = GetCurrentProcessId();
        thread = std::jthread([this](std::stop_token stop) {
            while (!stop.stop_requested() && !connection.closing) {
                if (request.status == host::DisplayStatus::requested) serve();
                else std::this_thread::sleep_for(25ms);
            }
            finished = true;
        });
    }

    std::wstring takeDesktop(std::uint32_t session)
    {
        if (plan.nextSession.exchange(0) != session || !session) return {};
        return plan.nextDesktop.data();
    }

    void shutdown()
    {
        plan.shutdown = true;
        request.release = true;
        thread.request_stop();
    }

    bool stopped() const { return finished; }

    std::uint32_t recoverySession() const
    {
        return plan.recovering() ? plan.session.load() : 0;
    }

private:
    host::Connection& connection;
    host::DisplayRequest& request;
    host::SharedRegion region;
    WorkerDisplay& plan;
    std::atomic_bool finished{};
    std::jthread thread;

    bool cancelled() const { return connection.closing || request.release || plan.shutdown; }

    bool run(LayoutStep command, LayoutStep result, std::chrono::milliseconds timeout)
    {
        if (command == LayoutStep::suspend) {
            auto expected = LayoutStep::active;
            if (!plan.step.compare_exchange_strong(expected, command)) return false;
        } else plan.step = command;
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (plan.step == command && std::chrono::steady_clock::now() < until) {
            if (command != LayoutStep::restore && command != LayoutStep::verify && cancelled()) return false;
            std::this_thread::sleep_for(20ms);
        }
        return plan.step == result;
    }

    void report(std::array<char, 512>& buffer, const std::exception& error) const
    {
        const std::string_view reason(plan.step == LayoutStep::failed && plan.error.front()
            ? plan.error.data() : error.what());
        buffer = {};
        std::copy_n(reason.data(), std::min(reason.size(), buffer.size() - 1), buffer.data());
    }

    void applyChanges(display::Devices& devices, const VirtualLayout& layout)
    {
        plan.instances = display::prepareDevices(devices, layout);
        if (cancelled()) return;
        plan.layout = layout;
        if (!run(LayoutStep::reconfigure, LayoutStep::suspended, 9s))
            throw std::runtime_error("未能应用新的虚拟屏布局。");
        if (cancelled()) return;
        if (!display::releaseDevices(devices, layout) || !run(LayoutStep::resume, LayoutStep::active, 3s))
            throw std::runtime_error("无法确认虚拟屏已移除或新布局仍然有效。");
    }

    void reconfigure(display::Devices& devices)
    {
        // Do not overwrite non-atomic mode or instance fields during a desktop check.
        if (!run(LayoutStep::suspend, LayoutStep::suspended, 3s))
            throw std::runtime_error("未能暂停虚拟屏布局检查。");
        if (cancelled()) return;
        const auto previous = plan.layout;
        request.updateError = {};
        try {
            applyChanges(devices, request.layout);
        } catch (const std::exception& error) {
            if (cancelled()) return;
            // A timed-out desktop may still be using the requested layout.
            if (plan.step != LayoutStep::failed && plan.step != LayoutStep::suspended) throw;
            report(request.updateError, error);
            request.layout = previous;
            applyChanges(devices, previous);
        }
    }

    void activate(display::Devices& devices)
    {
        plan.session = connection.session.load();
        plan.layout = request.layout;
        plan.checked = 0;
        plan.error = {};
        if (!validVirtualLayout(plan.layout) || !bootEnabled() || !displayConsole(plan.session))
            throw std::runtime_error("虚拟屏需要可用的本地控制台。");
        if (!run(LayoutStep::save, LayoutStep::saved, 3s))
            throw std::runtime_error("无法保存原显示器布局。");
        if (cancelled()) return;
        plan.saved = true;
        plan.instances = display::prepareDevices(devices, plan.layout);
        if (cancelled()) return;
        if (!run(LayoutStep::apply, LayoutStep::active, 9s))
            throw std::runtime_error("无法应用虚拟屏布局。");
        if (cancelled()) return;
        request.checked = plan.checked.load();
        request.status = host::DisplayStatus::running;
        while (!cancelled()) {
            const auto checked = plan.checked.load();
            if (plan.step != LayoutStep::active || GetTickCount64() - checked >= host::DisplayRequest::handoffTimeoutMs) {
                connection.closing = true;
                throw std::runtime_error("活动桌面或虚拟屏布局已改变。");
            }
            if (request.status == host::DisplayStatus::updating) {
                reconfigure(devices);
                if (cancelled()) return;
                request.checked = plan.checked.load();
                request.status = host::DisplayStatus::running;
            } else request.checked = checked;
            std::this_thread::sleep_for(30ms);
        }
    }

    void serve()
    {
        request.status = host::DisplayStatus::starting;
        display::Devices devices;
        bool failed = false;
        try {
            if (!cancelled()) activate(devices);
        } catch (const std::exception& error) {
            failed = true;
            if (request.status == host::DisplayStatus::updating && !cancelled()) connection.closing = true;
            report(request.error, error);
        }

        if (plan.saved) {
            request.status = host::DisplayStatus::restoring;
            // Re-enable physical outputs first. Even on timeout, detach the device
            // and check the actual topology after Windows has processed removal.
            run(LayoutStep::restore, LayoutStep::reverted, 3s);
            const bool removed = display::releaseDevices(devices);
            if (!run(LayoutStep::verify, LayoutStep::verified, 4s) || !removed) {
                constexpr std::string_view message = "无法确认原屏幕已恢复或虚拟设备已移除，已停止共享。";
                request.error = {};
                std::ranges::copy(message, request.error.begin());
                failed = true;
                connection.closing = true;
            }
            plan.saved = false;
        }
        plan.step = LayoutStep::idle;
        request.checked = 0;
        request.status = failed ? host::DisplayStatus::failed : host::DisplayStatus::restored;
    }
};
}
