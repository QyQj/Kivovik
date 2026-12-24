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
        plan.step = command;
        const auto until = std::chrono::steady_clock::now() + timeout;
        while (plan.step == command && std::chrono::steady_clock::now() < until) {
            if (command == LayoutStep::apply && cancelled()) return false;
            std::this_thread::sleep_for(20ms);
        }
        return plan.step == result;
    }

    void activate(std::optional<VirtualDisplayDevice>& device)
    {
        plan.session = connection.session.load();
        plan.size = request.size;
        plan.mode = request.mode;
        plan.checked = 0;
        plan.error = {};
        if (!validVirtualDisplay(plan.size, plan.mode) || !bootEnabled() || !displayConsole(plan.session))
            throw std::runtime_error("虚拟屏需要可用的本地控制台。");
        if (!run(LayoutStep::save, LayoutStep::saved, 3s))
            throw std::runtime_error("无法保存原显示器布局。");
        if (cancelled()) return;
        plan.saved = true;
        device.emplace(plan.size, plan.mode);
        if (cancelled()) return;
        const auto& id = device->instanceId();
        if (id.empty() || id.size() >= plan.instance.size()) throw std::runtime_error("无效的虚拟显示设备。");
        *std::ranges::copy(id, plan.instance.begin()).out = 0;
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
            request.checked = checked;
            std::this_thread::sleep_for(30ms);
        }
    }

    void serve()
    {
        request.status = host::DisplayStatus::starting;
        std::optional<VirtualDisplayDevice> device;
        bool failed = false;
        try {
            if (!cancelled()) activate(device);
        } catch (const std::exception& error) {
            failed = true;
            const std::string_view reason(plan.step == LayoutStep::failed && plan.error.front()
                ? plan.error.data() : error.what());
            std::copy_n(reason.data(), std::min(reason.size(), request.error.size() - 1), request.error.data());
        }

        if (plan.saved) {
            request.status = host::DisplayStatus::restoring;
            // Re-enable physical outputs first. Even on timeout, detach the device
            // and check the actual topology after Windows has processed removal.
            run(LayoutStep::restore, LayoutStep::reverted, 3s);
            const bool removed = !device || device->remove();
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
