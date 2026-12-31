module;
#include <windows.h>

export module kivovik.input_desktop;

import std;
import kivovik.sign_in;
import kivovik.desktop_exchange;
import kivovik.desktop_layout;

namespace kivovik::sign_in {
// Each caller owns its thread's desktop handle. No handles are shared
// between the input thread and the capture dispatcher.
export class InputDesktop {
    using Target = host::DesktopTarget;
    using Handle = std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)>;
public:
    explicit InputDesktop(host::DesktopData& data, DesktopLayout* layout = nullptr)
        : data(data), layout(layout), original(GetThreadDesktop(GetCurrentThreadId())) {}

    ~InputDesktop()
    {
        if (attached) SetThreadDesktop(original);
    }

    Target current(bool forPlayback = false)
    {
        if (!currentSessionActive()) return Target::none;
        const auto state = stateOf(data.session);
        const bool unlocked = state == SessionState::unlocked;
        if (data.user) {
            if (!unlocked) return Target::none;
        } else if ((!unlocked && state != SessionState::locked && state != SessionState::welcome)
            || bootTarget() != data.session) {
            return Target::none;
        }

        error = 0;
        if (!receivesInput()) {
            // SendInput requires JOURNALPLAYBACK on the thread's desktop.
            // Neither DXGI nor the capture dispatcher needs this right.
            const DWORD access = DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_CREATEWINDOW
                | (forPlayback ? DESKTOP_JOURNALPLAYBACK : 0);
            Handle active(OpenInputDesktop(0, FALSE, access), CloseDesktop);
            if (!active) {
                error = GetLastError();
                return Target::none;
            }
            const auto target = identify(active.get());
            if (target == Target::none || (target == Target::wallpaper && state == SessionState::welcome)
                || (target == Target::winlogon && unlocked)) return Target::none;
            if (!SetThreadDesktop(active.get())) {
                error = GetLastError();
                // If a driver installed a window on this thread the broker must
                // launch the worker on the target desktop instead.
                if (layout) layout->requestDesktop(data.session, target == Target::wallpaper ? L"Default" : L"Winlogon");
                return Target::none;
            }
            attached = std::move(active);
        }
        const auto target = identify(GetThreadDesktop(GetCurrentThreadId()));
        if (unlocked)
            return target == Target::wallpaper && receivesInput() ? Target::user : Target::none;
        if (target == Target::wallpaper && (state != SessionState::locked || !lockAppVisible()))
            return Target::none;
        return receivesInput() ? target : Target::none;
    }

    std::chrono::steady_clock::time_point userSince{};

    bool stillActive() const { return receivesInput(); }

    bool onUserDesktop() const
    {
        return data.user && receivesInput() && identify(GetThreadDesktop(GetCurrentThreadId())) == Target::wallpaper;
    }

    Target inputTarget(bool lockKeys)
    {
        // Automatic corrections may only use the desktop already bound to this thread.
        if (lockKeys) return onUserDesktop() && currentSessionActive() ? Target::user : Target::none;
        return onUserDesktop() ? Target::user : current(true);
    }

    bool canRetry() const
    {
        if (error || data.closing || data.user) return false;
        const auto state = stateOf(data.session);
        return (state == SessionState::locked || state == SessionState::unlocked)
            && bootTarget() == data.session;
    }

    Target publish()
    {
        auto target = current();
        // The active desktop may have changed during the foreground-window query.
        if (target == Target::none && !receivesInput() && canRetry()) target = current();
        if (data.target != target || error != reportedError) {
            if (target == Target::user) {
                data.presented = false;
                userSince = std::chrono::steady_clock::now();
            }
            data.visibleTarget = Target::none;
            data.target = target;
            data.desktops.push({std::chrono::steady_clock::now(), target, error});
            reportedError = error;
        }
        return target;
    }

private:
    host::DesktopData& data;
    DesktopLayout* layout;
    HDESK original;
    Handle attached{nullptr, CloseDesktop};
    DWORD error{}, reportedError{};

    bool currentSessionActive() const
    {
        const auto tick = data.tick.load();
        return !data.closing && data.session == currentSession() && tick && GetTickCount64() - tick <= 4000;
    }

    static bool receivesInput()
    {
        BOOL active{};
        DWORD bytes{};
        return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_IO,
                                        &active, sizeof(active), &bytes) && active;
    }

    static Target identify(HDESK desktop)
    {
        wchar_t name[128]{};
        DWORD bytes{};
        if (!GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &bytes)) return Target::none;
        if (!_wcsicmp(name, L"Winlogon")) return Target::winlogon;
        if (!_wcsicmp(name, L"Default")) return Target::wallpaper;
        return Target::none;
    }

    static bool lockAppVisible()
    {
        const auto window = GetForegroundWindow();
        DWORD pid{};
        if (!window || !IsWindowVisible(window) || !GetWindowThreadProcessId(window, &pid)) return false;
        const std::unique_ptr<void, decltype(&CloseHandle)> process(
            OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), CloseHandle);
        if (!process) return false;
        wchar_t path[MAX_PATH]{};
        DWORD length = MAX_PATH;
        if (!QueryFullProcessImageNameW(process.get(), 0, path, &length)) return false;
        static const auto lockApp = [] {
            wchar_t directory[MAX_PATH]{};
            const auto size = GetSystemWindowsDirectoryW(directory, MAX_PATH);
            if (!size || size >= MAX_PATH) return std::wstring{};
            return std::wstring(directory) + LR"(\SystemApps\Microsoft.LockApp_cw5n1h2txyewy\LockApp.exe)";
        }();
        if (_wcsicmp(path, lockApp.c_str()) != 0) return false;
        RECT bounds{};
        MONITORINFO primary{sizeof(primary)};
        if (!GetWindowRect(window, &bounds)
            || !GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary)) return false;
        const auto& output = primary.rcMonitor;
        return bounds.left <= output.left && bounds.top <= output.top
            && bounds.right >= output.right && bounds.bottom >= output.bottom;
    }
};
}
