module;
#include <windows.h>

export module kivovik.desktop_layout;

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.video;
import kivovik.worker_display;

namespace kivovik::sign_in {
export class DesktopLayout {
public:
    explicit DesktopLayout(std::wstring_view ticket)
        : region(WorkerDisplay::name(ticket), sizeof(WorkerDisplay), false),
          plan(*static_cast<WorkerDisplay*>(region.data())),
          broker(OpenProcess(SYNCHRONIZE, FALSE, plan.broker), CloseHandle) {}

    bool connected() const
    {
        return broker && WaitForSingleObject(broker.get(), 0) == WAIT_TIMEOUT;
    }

    bool stopping() const { return plan.shutdown || !connected(); }
    bool canCapture() const { return plan.canCapture(validated); }

    void requestDesktop(std::uint32_t session, std::wstring_view name)
    {
        if (name.empty() || name.size() >= plan.nextDesktop.size() || name.find(L'\\') != name.npos) return;
        std::ranges::copy(name, plan.nextDesktop.begin());
        plan.nextDesktop[name.size()] = 0;
        plan.nextSession = session;
    }

    void update()
    {
        using enum LayoutStep;
        const auto step = plan.step.load();
        if (step != active) validated = false;
        if (step != save && step != apply && step != active && step != suspend && step != reconfigure
            && step != resume && step != restore && step != verify) return;
        if (step == active && validated && GetTickCount64() - plan.checked < 100) return;
        if (plan.session != currentSession() || !displayConsole(plan.session)) {
            validated = false;
            return;
        }
        try {
            if (step == restore) {
                display::restoreLayout(plan.original);
                plan.complete(restore, reverted);
            } else if (step == verify) {
                if (!display::verifyLayout(plan.original)) throw std::runtime_error("无法确认原显示器布局。");
                plan.complete(verify, verified);
            } else {
                if (plan.shutdown || !bootEnabled()) {
                    validated = false;
                    return;
                }
                if (step == save) {
                    display::saveLayout(plan.original);
                    plan.complete(save, saved);
                    return;
                }
                if (step == apply || step == reconfigure)
                    display::activateOutput(plan.original, plan.instances, plan.layout, step == reconfigure);
                if (!display::outputActive(plan.original, plan.instances, plan.layout))
                    throw std::runtime_error("虚拟屏、显示布局或隐私模式已改变。");
                plan.checked = GetTickCount64();
                // The broker must release removed monitors before we validate the final desktop.
                validated = step != suspend && step != reconfigure;
                plan.complete(step, validated ? active : suspended);
            }
        } catch (const std::exception& error) {
            validated = false;
            const std::string_view message(error.what());
            plan.error = {};
            std::copy_n(message.data(), std::min(message.size(), plan.error.size() - 1), plan.error.data());
            plan.complete(step, failed);
        }
    }

    // A normal lock/unlock leaves the layout to the successor. On disconnect
    // keep the original session alive until the broker has removed its device.
    void finish()
    {
        if (currentSession() != plan.session) return;
        while (plan.saved && (plan.shutdown || plan.recovering()) && connected()) {
            if (plan.recovering()) update();
            Sleep(20);
        }
        if (plan.saved && !connected() && displayConsole(plan.session)) {
            display::restoreLayout(plan.original);
            if (!display::verifyLayout(plan.original)) throw std::runtime_error("服务中断后未能恢复原显示器布局。");
        }
    }

private:
    host::SharedRegion region;
    WorkerDisplay& plan;
    std::unique_ptr<void, decltype(&CloseHandle)> broker;
    bool validated{};
};
}
