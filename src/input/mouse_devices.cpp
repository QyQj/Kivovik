module;
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#include <ntddmou.h>

module kivovik.input:mouse_devices;
import std;
import kivovik.input;

namespace kivovik {
class MouseDevices {
public:
    MouseDevices()
    {
        CM_NOTIFY_FILTER filter{};
        filter.cbSize = sizeof(filter);
        filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
        filter.u.DeviceInterface.ClassGuid = GUID_DEVINTERFACE_MOUSE;
        if (CM_Register_Notification(&filter, this, changed, &notification_) != CR_SUCCESS) notification_ = nullptr;
    }
    ~MouseDevices() { if (notification_) CM_Unregister_Notification(notification_); }

    MouseEvidence evidence(bool refresh)
    {
        const auto now = std::chrono::steady_clock::now();
        if (dirty_.exchange(false) || refresh || now >= next_) {
            cached_ = enumerate();
            next_ = now + std::chrono::seconds(notification_ ? 5 : 1);
        }
        return cached_;
    }

private:
    static DWORD CALLBACK changed(HCMNOTIFICATION, void* self, CM_NOTIFY_ACTION, PCM_NOTIFY_EVENT_DATA, DWORD)
    {
        static_cast<MouseDevices*>(self)->dirty_ = true;
        return ERROR_SUCCESS;
    }

    static MouseEvidence deviceEvidence(HANDLE handle)
    {
        UINT size{};
        if (!handle || GetRawInputDeviceInfoW(handle, RIDI_DEVICENAME, nullptr, &size) == UINT(-1) || !size) return MouseEvidence::unknown;
        std::vector<wchar_t> path(size + 1);
        if (GetRawInputDeviceInfoW(handle, RIDI_DEVICENAME, path.data(), &size) == UINT(-1)) return MouseEvidence::unknown;
        wchar_t instance[MAX_DEVICE_ID_LEN]{};
        DEVPROPTYPE type{};
        ULONG bytes = sizeof(instance);
        if (CM_Get_Device_Interface_PropertyW(path.data(), &DEVPKEY_Device_InstanceId, &type,
                reinterpret_cast<PBYTE>(instance), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING) return MouseEvidence::unknown;
        DEVINST node{};
        if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return MouseEvidence::unknown;
        // A HID name alone cannot distinguish a virtual input driver.
        for (int depth = 0; depth < 10; ++depth) {
            if (CM_Get_Device_IDW(node, instance, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) break;
            for (const auto prefix : {L"USB\\VID_", L"BTHENUM\\", L"BTHLEDEVICE\\", L"I2C\\", L"ACPI\\PNP0F"})
                if (!_wcsnicmp(instance, prefix, std::wcslen(prefix))) return MouseEvidence::local;
            if (!_wcsnicmp(instance, L"ROOT\\", 5)) {
                wchar_t ids[512]{};
                bytes = sizeof(ids);
                if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_HardwareIds, &type,
                        reinterpret_cast<PBYTE>(ids), &bytes, 0) == CR_SUCCESS && type == DEVPROP_TYPE_STRING_LIST
                    && !_wcsicmp(ids, L"ROOT\\KivovikHid")) return MouseEvidence::absent;
            }
            DEVINST parent{};
            if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) break;
            node = parent;
        }
        return MouseEvidence::unknown;
    }

    static MouseEvidence enumerate()
    {
        const bool present = GetSystemMetrics(SM_MOUSEPRESENT) != 0;
        UINT count{};
        if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) == UINT(-1))
            return MouseEvidence::unknown;
        std::vector<RAWINPUTDEVICELIST> list(count);
        if (count) {
            const auto used = GetRawInputDeviceList(list.data(), &count, sizeof(RAWINPUTDEVICELIST));
            if (used == UINT(-1)) return MouseEvidence::unknown;
            list.resize(used);
        }
        bool own = false, other = false;
        for (const auto& item : list) {
            if (item.dwType != RIM_TYPEMOUSE) continue;
            const auto evidence = deviceEvidence(item.hDevice);
            if (present && evidence == MouseEvidence::local) return evidence;
            if (evidence == MouseEvidence::absent) own = true;
            else other = true;
        }
        // SM_MOUSEPRESENT includes our own HID collections.
        return !other && (own || !present) && !GetSystemMetrics(SM_REMOTESESSION)
            ? MouseEvidence::absent : MouseEvidence::unknown;
    }

    HCMNOTIFICATION notification_{};
    std::atomic_bool dirty_{true};
    MouseEvidence cached_ = MouseEvidence::unknown;
    std::chrono::steady_clock::time_point next_{};
};
}
