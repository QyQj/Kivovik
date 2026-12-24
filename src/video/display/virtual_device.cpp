module;
#include <windows.h>
#include <cfgmgr32.h>
#include <swdevice.h>
#include <shlobj.h>
#include <initguid.h>
#include <devpkey.h>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QScopeGuard>

module kivovik.virtual_device;

import kivovik.video;
import std;

namespace kivovik {
namespace {
using namespace std::chrono_literals;
constexpr auto settingsKey = L"SOFTWARE\\MikeTheTech\\VirtualDisplayDriver";

std::wstring privateDriverDirectory()
{
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &path))) return {};
    const auto release = qScopeGuard([&] { CoTaskMemFree(path); });
    return std::wstring(path) + L"\\Kivovik\\VirtualDisplay";
}

bool driverOverflowsClock(DEVINST node, DisplayResolution size, int milliHz)
{
    // MttVDD 26.12.3 computes width * height * reduced Hz numerator in UINT before division.
    // Check the bound driver rather than restricting requests for other versions.
    const auto numerator = milliHz / std::gcd(milliHz, 1000);
    if (std::uint64_t(size.width) * size.height * numerator <= std::numeric_limits<UINT>::max()) return false;
    wchar_t version[64]{};
    DEVPROPTYPE type{};
    ULONG bytes = sizeof(version);
    return CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_DriverVersion, &type,
               reinterpret_cast<PBYTE>(version), &bytes, 0) == CR_SUCCESS
        && type == DEVPROP_TYPE_STRING && std::wstring_view(version) == L"26.12.3.103";
}

void writeDriverSettings(DisplayResolution size, VirtualDisplayMode mode)
{
    // MttVDD reads this directory once during device startup. Do not edit an existing user's profile.
    const auto path = privateDriverDirectory();
    if (path.empty() || !VirtualDisplayDevice::configured())
        throw std::runtime_error("请先在被控机为 Kivovik 配置 MttVDD 虚拟显示驱动。");
    QSaveFile file(QString::fromStdWString(path) + "/vdd_settings.xml");
    const auto xml = std::format(
        R"(<?xml version="1.0" encoding="utf-8"?>)"
        "<vdd_settings><monitors><count>1</count></monitors><gpu><friendlyname>default</friendlyname></gpu>"
        "<resolutions><resolution><width>{}</width><height>{}</height><refresh_rate>{}.{:03}</refresh_rate>"
        "</resolution></resolutions><colour><SDR10bit>{}</SDR10bit><HDRPlus>false</HDRPlus>"
        "<ColourFormat>RGB</ColourFormat></colour><logging><SendLogsThroughPipe>false</SendLogsThroughPipe>"
        "<logging>false</logging><debuglogging>false</debuglogging></logging></vdd_settings>",
        size.width, size.height, mode.refreshMilliHz / 1000, mode.refreshMilliHz % 1000, mode.bitsPerChannel == 10);
    if (!file.open(QIODevice::WriteOnly) || file.write(xml.data(), xml.size()) != qint64(xml.size()) || !file.commit())
        throw std::runtime_error("无法写入 Kivovik 虚拟屏配置。");
}
}

bool VirtualDisplayDevice::configured()
{
    wchar_t path[MAX_PATH]{};
    DWORD bytes = sizeof(path);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, settingsKey, L"VDDPATH", RRF_RT_REG_SZ, nullptr, path, &bytes) != ERROR_SUCCESS)
        return false;
    const auto expected = privateDriverDirectory();
    if (expected.empty() || _wcsicmp(path, expected.c_str()) != 0) return false;
    const auto attributes = GetFileAttributesW(expected.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)
        && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

struct VirtualDisplayDevice::Impl {
    HSWDEVICE device = nullptr;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HRESULT result = E_PENDING;
    wchar_t instance[MAX_DEVICE_ID_LEN]{};
    std::wstring id;

    ~Impl()
    {
        if (!remove()) qWarning("Windows did not confirm removal of the Kivovik virtual display");
        if (ready) CloseHandle(ready);
    }

    bool remove() noexcept
    {
        if (!device) return true;
        // SwDeviceClose waits for the callback, but the PnP manager removes the device asynchronously.
        SwDeviceClose(std::exchange(device, nullptr));
        if (!instance[0]) return true;
        const auto until = std::chrono::steady_clock::now() + 6s;
        do {
            DEVINST node{};
            if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) == CR_NO_SUCH_DEVNODE)
                return true;
            std::this_thread::sleep_for(50ms);
        } while (std::chrono::steady_clock::now() < until);
        return false;
    }

    static void CALLBACK created(HSWDEVICE, HRESULT result, void* context, PCWSTR instance)
    {
        auto& self = *static_cast<Impl*>(context);
        self.result = result;
        if (SUCCEEDED(result) && (!instance || wcscpy_s(self.instance, instance) != 0))
            self.result = E_INVALIDARG;
        SetEvent(self.ready);
    }

    static bool monitorStarted(DEVINST adapter)
    {
        // An IddCx adapter can start even when Windows rejects all modes and no monitor arrives.
        DEVINST child{};
        if (CM_Get_Child(&child, adapter, 0) != CR_SUCCESS) return false;
        wchar_t monitor[MAX_DEVICE_ID_LEN]{};
        ULONG flags{}, problem{};
        return CM_Get_Device_IDW(child, monitor, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS
            && std::wstring_view(monitor).starts_with(L"DISPLAY\\")
            && CM_Get_DevNode_Status(&flags, &problem, child, 0) == CR_SUCCESS && (flags & DN_STARTED);
    }

    void start(DisplayResolution size, int milliHz)
    {
        constexpr wchar_t ids[] = L"MttVDD\0";
        SW_DEVICE_CREATE_INFO info{};
        info.cbSize = sizeof(info);
        info.pszInstanceId = L"RemoteDisplay";
        info.pszzHardwareIds = ids;
        info.pszzCompatibleIds = ids;
        info.CapabilityFlags = SWDeviceCapabilitiesRemovable | SWDeviceCapabilitiesDriverRequired
            | SWDeviceCapabilitiesSilentInstall;
        info.pszDeviceDescription = L"Kivovik Virtual Display";
        if (!ready) throw std::runtime_error("无法等待虚拟显示设备。");
        const auto status = SwDeviceCreate(L"Kivovik", L"HTREE\\ROOT\\0", &info, 0, nullptr, created, this, &device);
        if (FAILED(status) || WaitForSingleObject(ready, 5000) != WAIT_OBJECT_0 || FAILED(result))
            throw std::runtime_error(std::format("无法创建虚拟显示设备 (0x{:08X})。", unsigned(FAILED(status) ? status : result)));
        id = instance;
        DEVINST node{};
        ULONG flags = 0, problem = 0;
        const auto until = std::chrono::steady_clock::now() + 6s;
        do {
            if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS
                && CM_Get_DevNode_Status(&flags, &problem, node, 0) == CR_SUCCESS) {
                if (flags & DN_STARTED) {
                    if (driverOverflowsClock(node, size, milliHz))
                        throw std::runtime_error("MttVDD 26.12.3 无法正确计算该模式的像素时钟。请尝试整数刷新率或降低分辨率。");
                    if (monitorStarted(node)) return;
                }
                // The devnode exists before PnP finishes binding the staged driver.
                if ((flags & DN_HAS_PROBLEM) && problem != CM_PROB_NOT_CONFIGURED && problem != CM_PROB_REINSTALL)
                    break;
            }
            std::this_thread::sleep_for(80ms);
        } while (std::chrono::steady_clock::now() < until);
        if (flags & DN_STARTED)
            throw std::runtime_error("虚拟显示驱动已启动，但 Windows 未识别显示器。请尝试整数刷新率或降低分辨率。");
        throw std::runtime_error(std::format("MttVDD 未启动 (设备错误 {})，请检查驱动安装和系统兼容性。", problem));
    }
};

VirtualDisplayDevice::VirtualDisplayDevice(DisplayResolution size, VirtualDisplayMode mode)
    : impl(std::make_unique<Impl>())
{
    if (!validVirtualDisplay(size, mode)) throw std::invalid_argument("虚拟屏参数无效。");
    writeDriverSettings(size, mode);
    impl->start(size, mode.refreshMilliHz);
}

VirtualDisplayDevice::~VirtualDisplayDevice() = default;
bool VirtualDisplayDevice::remove() noexcept { return impl->remove(); }
const std::wstring& VirtualDisplayDevice::instanceId() const { return impl->id; }
}
