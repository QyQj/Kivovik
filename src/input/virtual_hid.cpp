module;
#include <windows.h>
#include <QDebug>

module kivovik.virtual_hid;

import std;
import kivovik.host_ipc;
import kivovik.sign_in;
import kivovik.hid_reports;
import :pipe;

namespace kivovik {
namespace {
bool activeUserDesktop()
{
    DWORD session{}, bytes{};
    BOOL active{};
    wchar_t name[32]{};
    const auto desktop = GetThreadDesktop(GetCurrentThreadId());
    return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session && session == WTSGetActiveConsoleSessionId()
        && GetUserObjectInformationW(desktop, UOI_IO, &active, sizeof(active), &bytes) && active
        && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &bytes) && !_wcsicmp(name, L"Default");
}

constexpr int lockBits(unsigned char leds)
{
    // HID defines Num Lock first, while the session protocol puts Caps Lock first.
    return ((leds & 1) << 1) | ((leds & 2) >> 1);
}

static_assert(lockBits(0x81) == 2 && lockBits(0x82) == 1 && lockBits(0x9c) == 0 && lockBits(0x83) == 3);

hid::Handle startRelay()
{
    using Service = std::unique_ptr<SC_HANDLE__, decltype(&CloseServiceHandle)>;
    const Service manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT), CloseServiceHandle);
    const Service service(manager ? OpenServiceW(manager.get(), inputService, SERVICE_START) : nullptr, CloseServiceHandle);
    if (service) {
        const auto ticket = host::newTicket();
        const wchar_t* args[]{ticket.c_str()};
        const auto name = hid::relayName(ticket);
        const auto deadline = GetTickCount64() + 1200;
        // A quick re-grant can overlap the previous one-shot service's shutdown.
        while (!StartServiceW(service.get(), 1, args)) {
            if (GetLastError() != ERROR_SERVICE_ALREADY_RUNNING || GetTickCount64() >= deadline)
                return {nullptr, CloseHandle};
            Sleep(15);
        }
        do {
            if (auto pipe = hid::openPipe(name.c_str())) {
                ULONG server{};
                if (GetNamedPipeServerProcessId(pipe.get(), &server) && server && host::serviceProcess(inputService) == server)
                    return pipe;
                break;
            }
            Sleep(10);
        } while (GetTickCount64() < deadline);
    }
    return {nullptr, CloseHandle};
}
}

VirtualHid::~VirtualHid() { disconnect(); }

void VirtualHid::open()
{
    if (selected()) return;
    if (activeUserDesktop() && sign_in::stateOf(sign_in::currentSession()) == sign_in::SessionState::unlocked) {
        auto driver = hid::openDriver();
        if (!driver && GetLastError() == ERROR_ACCESS_DENIED) {
            try {
                driver = startRelay();
            } catch (const std::exception& error) {
                qWarning("Cannot start local input relay: %s", error.what());
            }
        }
        if (driver) {
            ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            pipe = driver.release();
            constexpr unsigned char query[]{hid::query};
            if (!ready || !send(query)) {
                disconnect();
                failed = false;
            }
        }
    }
    qInfo("Input backend: %s", pipe ? "Kivovik UMDF 2 HID" : "Windows SendInput");
}

bool VirtualHid::activeDesktop() const
{
    return !selected() || (!failed && activeUserDesktop());
}

std::optional<int> VirtualHid::readLocks(int windowsState)
{
    if (!selected()) return windowsState;
    constexpr unsigned char query[]{hid::query};
    if (!send(query)) return {};
    // Before the first LED output Windows is the only source of the toggles.
    return leds & 0x80 ? lockBits(leds) : windowsState;
}

void VirtualHid::disconnect()
{
    if (pipe) CloseHandle(std::exchange(pipe, nullptr));
    if (ready) CloseHandle(std::exchange(ready, nullptr));
}

bool VirtualHid::send(std::span<const unsigned char> report)
{
    if (!pipe) return false;
    hid::Command command{hid::version};
    hid::Reply reply{};
    if (report.size() < command.size() && hid::valid(report.data(), unsigned(report.size()))
        && (report.front() == hid::release || activeUserDesktop())) {
        std::ranges::copy(report, command.begin() + 1);
        if (hid::request(pipe, ready, command, DWORD(report.size() + 1), reply)) {
            leds = reply[2];
            return true;
        }
    }
    failed = true;
    disconnect();
    qWarning("Virtual HID disconnected or the active desktop changed.");
    return false;
}

bool VirtualHid::close()
{
    constexpr unsigned char release[]{hid::release};
    const bool released = !pipe || send(release);
    disconnect();
    keys = {hid::keyboard};
    leds = 0;
    relative = {hid::pointer};
    absolute = {hid::position};
    positionGeneration.reset();
    remainder[0] = remainder[1] = 0;
    failed = false;
    return released;
}
}
