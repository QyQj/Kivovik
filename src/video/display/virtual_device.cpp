module;
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QVersionNumber>

module kivovik.virtual_device;

import kivovik.display_control;
import kivovik.video;
import std;

namespace kivovik {
namespace {
std::wstring adapterPath(std::wstring* id = nullptr)
{
    auto guid = display_control::interfaceId<GUID>;
    constexpr auto present = CM_GET_DEVICE_INTERFACE_LIST_PRESENT;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ULONG count{};
        if (CM_Get_Device_Interface_List_SizeW(&count, &guid, nullptr, present) != CR_SUCCESS || count < 2)
            return {};
        std::wstring path(count, L'\0');
        const auto result = CM_Get_Device_Interface_ListW(&guid, nullptr, path.data(), count, present);
        if (result == CR_BUFFER_SMALL) continue;
        if (result != CR_SUCCESS || !path.front()) return {};
        // The installer manages one adapter. Never choose arbitrarily between multiple interfaces.
        const auto length = std::wcslen(path.c_str());
        if (length + 1 >= count || path[length + 1]) return {};
        path.resize(length);

        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        DEVPROPTYPE type{};
        ULONG bytes = sizeof(instance);
        if (CM_Get_Device_Interface_PropertyW(path.c_str(), &DEVPKEY_Device_InstanceId, &type,
                reinterpret_cast<PBYTE>(instance), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING)
            return {};
        DEVINST node{};
        ULONG flags{}, problem{};
        if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS
            || CM_Get_DevNode_Status(&flags, &problem, node, 0) != CR_SUCCESS
            || !(flags & DN_STARTED) || (flags & DN_HAS_PROBLEM)) return {};
        wchar_t hardware[512]{};
        bytes = sizeof(hardware);
        if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_HardwareIds, &type,
                reinterpret_cast<PBYTE>(hardware), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING_LIST
            || _wcsicmp(hardware, L"ROOT\\KivovikDisplay")) return {};
        if (id) *id = instance;
        return path;
    }
    return {};
}

enum class MonitorState { absent, pending, started };

std::wstring monitorPrefix(unsigned slot)
{
    return std::format(L"DISPLAY\\KIV{:04X}\\", slot + 1);
}

MonitorState monitorState(std::wstring& adapterId, std::wstring_view prefix, std::wstring* startedId = nullptr)
{
    DEVINST adapter{}, child{};
    auto result = CM_Locate_DevNodeW(&adapter, adapterId.data(), CM_LOCATE_DEVNODE_NORMAL);
    if (result == CR_SUCCESS) result = CM_Get_Child(&child, adapter, 0);
    while (result == CR_SUCCESS) {
        wchar_t name[MAX_DEVICE_ID_LEN]{};
        if (CM_Get_Device_IDW(child, name, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return MonitorState::pending;
        if (!_wcsnicmp(name, prefix.data(), prefix.size())) {
            ULONG flags{}, problem{};
            if (CM_Get_DevNode_Status(&flags, &problem, child, 0) != CR_SUCCESS
                || !(flags & DN_STARTED) || (flags & DN_HAS_PROBLEM)) return MonitorState::pending;
            if (startedId) *startedId = name;
            return MonitorState::started;
        }
        result = CM_Get_Sibling(&child, child, 0);
    }
    return result == CR_NO_SUCH_DEVNODE ? MonitorState::absent : MonitorState::pending;
}

constexpr display_control::Mode driverMode(DisplayResolution size, VirtualDisplayMode mode)
{
    return {unsigned(size.width), unsigned(size.height), unsigned(mode.refreshMilliHz),
            unsigned(mode.bitsPerChannel), unsigned(mode.hdr)};
}
static_assert(driverMode({1920, 1080}, {.refreshMilliHz = 59940}).refreshMilliHz == 59940);

bool supportsLiveUpdates(std::wstring& adapterId)
{
    // Version 1.1 accepts the same IOCTL but unplugs the monitor before applying it.
    DEVINST adapter{};
    wchar_t version[64]{};
    ULONG bytes = sizeof(version);
    DEVPROPTYPE type{};
    return CM_Locate_DevNodeW(&adapter, adapterId.data(), CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS
        && CM_Get_DevNode_PropertyW(adapter, &DEVPKEY_Device_DriverVersion, &type,
               reinterpret_cast<PBYTE>(version), &bytes, 0) == CR_SUCCESS
        && type == DEVPROP_TYPE_STRING && QVersionNumber::fromString(QStringView(version)) >= QVersionNumber(1, 2);
}

template<class Input>
DWORD sendRequest(HANDLE adapter, DWORD code, Input input)
{
    const auto ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready) return GetLastError();
    const auto close = qScopeGuard([&] { CloseHandle(ready); });
    const auto deadline = GetTickCount64() + 5000;
    for (;;) {
        const auto now = GetTickCount64();
        if (now >= deadline) return ERROR_TIMEOUT;
        OVERLAPPED io{.hEvent = ready};
        DWORD bytes{};
        if (DeviceIoControl(adapter, code, &input, sizeof(input),
                            nullptr, 0, &bytes, &io)) return ERROR_SUCCESS;
        auto error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            if (GetOverlappedResultEx(adapter, &io, &bytes, DWORD(deadline - now), FALSE)) return ERROR_SUCCESS;
            error = GetLastError();
            if (error == WAIT_TIMEOUT) {
                CancelIoEx(adapter, &io);
                // Cancellation can race completion. Keep the request alive until Windows releases it.
                if (GetOverlappedResult(adapter, &io, &bytes, TRUE)) return ERROR_SUCCESS;
                return ERROR_TIMEOUT;
            }
        }
        if (error != ERROR_NOT_READY) return error;
        Sleep(50);
    }
}
}

bool VirtualDisplayDevice::configured()
{
    return !adapterPath().empty();
}

std::wstring VirtualDisplayDevice::connectedInstance(unsigned slot)
{
    std::wstring adapterId, monitorId;
    if (slot < display_control::maxMonitors && !adapterPath(&adapterId).empty())
        monitorState(adapterId, monitorPrefix(slot), &monitorId);
    return monitorId;
}

struct VirtualDisplayDevice::Impl {
    unsigned slot{};
    std::wstring prefix;
    HANDLE adapter = INVALID_HANDLE_VALUE;
    std::wstring adapterId;
    std::wstring monitorId;
    std::optional<display_control::Mode> applied;

    ~Impl()
    {
        if (!remove(GetTickCount64() + 6000)) qWarning("Windows did not confirm removal of the Kivovik virtual display");
    }

    bool remove(std::uint64_t deadlineMs) noexcept
    {
        if (adapter == INVALID_HANDLE_VALUE) return true;
        // The open file owns this monitor. Closing it leaves the installed adapter available.
        if (!CloseHandle(std::exchange(adapter, INVALID_HANDLE_VALUE))) return false;
        if (!applied) return true;
        applied.reset();
        do {
            if (monitorState(adapterId, prefix) == MonitorState::absent) return true;
            Sleep(50);
        } while (GetTickCount64() < deadlineMs);
        return false;
    }

    void start(display_control::Mode mode)
    {
        const auto path = adapterPath(&adapterId);
        if (path.empty()) throw std::runtime_error("未找到可用的 Kivovik 虚拟屏驱动，请在被控机安装或修复虚拟屏。");
        adapter = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        const auto error = adapter == INVALID_HANDLE_VALUE ? GetLastError()
            : slot == 0 ? sendRequest(adapter, display_control::attachMonitor, mode)
            : sendRequest(adapter, display_control::addMonitor, display_control::MonitorRequest{slot, mode});
        if (error == ERROR_BUSY || error == ERROR_SHARING_VIOLATION)
            throw std::runtime_error("Kivovik 虚拟屏正在使用中，请稍后重试。");
        if (error == ERROR_TIMEOUT) throw std::runtime_error("等待 Kivovik 虚拟屏驱动响应超时。");
        if (error != ERROR_SUCCESS)
            throw std::runtime_error(std::format("无法启用 Kivovik 虚拟屏 (Windows 错误 {})。", error));
        applied = mode;
        const auto deadline = GetTickCount64() + 6000;
        do {
            if (monitorState(adapterId, prefix, &monitorId) == MonitorState::started) return;
            Sleep(80);
        } while (GetTickCount64() < deadline);
        throw std::runtime_error("驱动已接受虚拟屏参数，但 Windows 未能启动显示器。请检查显示模式和驱动状态。");
    }
};

VirtualDisplayDevice::VirtualDisplayDevice(unsigned slot, DisplayResolution size, VirtualDisplayMode mode)
    : impl(std::make_unique<Impl>())
{
    if (slot >= display_control::maxMonitors || !validVirtualDisplay(size, mode))
        throw std::invalid_argument("虚拟屏参数无效。");
    impl->slot = slot;
    impl->prefix = monitorPrefix(slot);
    impl->start(driverMode(size, mode));
}

VirtualDisplayDevice::~VirtualDisplayDevice() = default;

void VirtualDisplayDevice::update(DisplayResolution size, VirtualDisplayMode mode)
{
    if (!validVirtualDisplay(size, mode)) throw std::invalid_argument("虚拟屏参数无效。");
    if (!impl->applied) throw std::runtime_error("虚拟屏已移除。");
    const auto next = driverMode(size, mode);
    if (next == *impl->applied) return; // Privacy only changes the desktop layout.
    if (!supportsLiveUpdates(impl->adapterId))
        throw std::runtime_error("请在被控机上运行新版安装包，将虚拟屏驱动升级到 1.2.0.0 或更高版本。");
    const auto error = sendRequest(impl->adapter, display_control::updateMonitor, display_control::MonitorRequest{impl->slot, next});
    if (error != ERROR_SUCCESS)
        throw std::runtime_error(std::format("无法更新虚拟屏参数 (Windows 错误 {})。", error));
    impl->applied = next;
}

bool VirtualDisplayDevice::remove(std::uint64_t deadlineMs) noexcept { return impl->remove(deadlineMs); }
const std::wstring& VirtualDisplayDevice::instanceId() const { return impl->monitorId; }

display::Instances display::prepareDevices(Devices& devices, const VirtualLayout& layout)
{
    static_assert(std::tuple_size_v<Devices> == display_control::maxMonitors);
    if (!validVirtualLayout(layout) || std::ranges::none_of(layout, &VirtualScreen::enabled))
        throw std::invalid_argument("虚拟屏布局无效。");
    Instances instances{};
    for (unsigned slot = 0; slot < layout.size(); ++slot) {
        const auto& output = layout[slot];
        if (!output.enabled()) continue;
        auto& device = devices[slot];
        if (device) device->update(output.size, output.mode);
        else device.emplace(slot, output.size, output.mode);
        const auto& id = device->instanceId();
        if (id.empty() || id.size() >= instances[slot].size()) throw std::runtime_error("无效的虚拟显示设备。");
        std::ranges::copy(id, instances[slot].begin());
    }
    return instances;
}

bool display::releaseDevices(Devices& devices, const VirtualLayout& retained) noexcept
{
    // All eight devices share the broker's single restoration timeout.
    const auto deadlineMs = GetTickCount64() + 6000;
    bool removed = true;
    for (unsigned slot = 0; slot < devices.size(); ++slot) {
        auto& device = devices[slot];
        if (!device || retained[slot].enabled()) continue;
        removed &= device->remove(deadlineMs);
        device.reset();
    }
    return removed;
}
}
