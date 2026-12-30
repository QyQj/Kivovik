#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <wdf.h>
#include <hidport.h>
#include <sddl.h>

import kivovik.hid_reports;

namespace {
namespace hid = kivovik::hid;
constexpr wchar_t pipeName[] = LR"(\\.\pipe\KivovikHid-{789ab540-a0d2-4fa6-ae76-2bb2cab0616a})";
constexpr HID_DEVICE_ATTRIBUTES attributes{sizeof(HID_DEVICE_ATTRIBUTES), 0, 0x4b56, 0x0100};
constexpr HID_DESCRIPTOR deviceDescriptor{sizeof(HID_DESCRIPTOR), HID_HID_DESCRIPTOR_TYPE,
    0x0111, 0, 1, {{HID_REPORT_DESCRIPTOR_TYPE, sizeof(hid::descriptor)}}};

struct Device {
    WDFQUEUE reads;
    HANDLE stop, ready, completed, pipe, worker;
    volatile LONG leds;
    bool keysHeld, relativeButtonsHeld, absoluteButtonsHeld;
    BYTE lastPosition[4];
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Device, context)

bool completeOutput(WDFREQUEST request, const void* source, size_t size)
{
    void* target{};
    const auto status = WdfRequestRetrieveOutputBuffer(request, size, &target, nullptr);
    if (NT_SUCCESS(status)) CopyMemory(target, source, size);
    WdfRequestCompleteWithInformation(request, status, NT_SUCCESS(status) ? size : 0);
    return NT_SUCCESS(status);
}

EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL deviceControl;
void deviceControl(WDFQUEUE queue, WDFREQUEST request, size_t outputSize, size_t inputSize, ULONG code)
{
    auto& device = *context(WdfIoQueueGetDevice(queue));
    void* input{};
    NTSTATUS status = STATUS_INVALID_PARAMETER;
    switch (code) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        completeOutput(request, &deviceDescriptor, sizeof(deviceDescriptor));
        return;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        completeOutput(request, &attributes, sizeof(attributes));
        return;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        completeOutput(request, hid::descriptor, sizeof(hid::descriptor));
        return;
    case IOCTL_HID_GET_STRING: {
        status = WdfRequestRetrieveInputBuffer(request, sizeof(ULONG), &input, nullptr);
        if (!NT_SUCCESS(status)) break;
        switch (LOWORD(*static_cast<ULONG*>(input))) {
        case HID_STRING_ID_IMANUFACTURER:
            completeOutput(request, L"Kivovik", sizeof(L"Kivovik"));
            return;
        case HID_STRING_ID_IPRODUCT:
            completeOutput(request, L"Kivovik Virtual Input", sizeof(L"Kivovik Virtual Input"));
            return;
        default:
            status = STATUS_NOT_SUPPORTED;
        }
        break;
    }
    case IOCTL_HID_READ_REPORT:
        // WDF owns and cancels queued reads until the pipe thread supplies a report.
        status = WdfRequestForwardToIoQueue(request, device.reads);
        if (NT_SUCCESS(status)) {
            SetEvent(device.ready);
            return;
        }
        break;
    case IOCTL_HID_WRITE_REPORT:
    case IOCTL_UMDF_HID_SET_OUTPUT_REPORT: {
        // MsHidUmdf marshals the report ID in the size of the output buffer.
        if (outputSize != hid::keyboard || inputSize != 2) break;
        status = WdfRequestRetrieveInputBuffer(request, 2, &input, nullptr);
        if (!NT_SUCCESS(status)) break;
        auto report = static_cast<const BYTE*>(input);
        if (report[0] != hid::keyboard || report[1] > 31) {
            status = STATUS_INVALID_PARAMETER;
            break;
        }
        InterlockedExchange(&device.leds, 0x80 | report[1]);
        WdfRequestCompleteWithInformation(request, STATUS_SUCCESS, inputSize);
        return;
    }
    default:
        status = STATUS_NOT_SUPPORTED;
    }
    WdfRequestComplete(request, status);
}

bool submit(Device& device, const BYTE* report, DWORD length)
{
    WDFREQUEST request{};
    const HANDLE signals[]{device.stop, device.ready};
    const auto until = GetTickCount64() + 100;
    while (WaitForSingleObject(device.stop, 0) == WAIT_TIMEOUT) {
        const auto status = WdfIoQueueRetrieveNextRequest(device.reads, &request);
        if (NT_SUCCESS(status)) return completeOutput(request, report, length);
        if (status != STATUS_NO_MORE_ENTRIES && status != STATUS_WDF_PAUSED) return false;
        const auto now = GetTickCount64();
        if (now >= until || WaitForMultipleObjects(2, signals, FALSE, DWORD(until - now)) != WAIT_OBJECT_0 + 1)
            return false;
    }
    return false;
}

bool releaseHeld(Device& device)
{
    constexpr BYTE keys[hid::keyboardSize]{hid::keyboard};
    constexpr BYTE buttons[hid::pointerSize]{hid::pointer};
    if (device.keysHeld && submit(device, keys, sizeof(keys))) device.keysHeld = false;
    if (device.relativeButtonsHeld && submit(device, buttons, sizeof(buttons))) device.relativeButtonsHeld = false;
    if (device.absoluteButtonsHeld) {
        BYTE position[hid::positionSize]{hid::position};
        CopyMemory(position + 2, device.lastPosition, sizeof(device.lastPosition));
        if (submit(device, position, sizeof(position))) device.absoluteButtonsHeld = false;
    }
    return !device.keysHeld && !device.relativeButtonsHeld && !device.absoluteButtonsHeld;
}

bool dispatch(Device& device, const BYTE* command, DWORD size)
{
    if (size < 2 || command[0] != hid::version) return false;
    const auto report = command + 1;
    if (!hid::valid(report, size - 1)) return false;
    if (report[0] == hid::query) return true;
    if (report[0] == hid::release) return releaseHeld(device);
    if (!submit(device, report, size - 1)) return false;
    if (report[0] == hid::keyboard) {
        device.keysHeld = false;
        for (unsigned i = 1; i < hid::keyboardSize; ++i)
            device.keysHeld |= report[i] != 0;
    } else if (report[0] == hid::pointer) {
        device.relativeButtonsHeld = report[1] != 0;
    } else if (report[0] == hid::position) {
        device.absoluteButtonsHeld = report[1] != 0;
        CopyMemory(device.lastPosition, report + 2, sizeof(device.lastPosition));
    }
    return true;
}

bool finishIo(Device& device, OVERLAPPED& io, DWORD& count)
{
    if (GetLastError() != ERROR_IO_PENDING) return false;
    const HANDLE signals[]{device.stop, io.hEvent};
    if (WaitForMultipleObjects(2, signals, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) {
        CancelIoEx(device.pipe, &io);
        GetOverlappedResult(device.pipe, &io, &count, TRUE);
        return false;
    }
    return GetOverlappedResult(device.pipe, &io, &count, FALSE) != FALSE;
}

DWORD WINAPI serve(void* data)
{
    auto& device = *static_cast<Device*>(data);
    while (WaitForSingleObject(device.stop, 0) == WAIT_TIMEOUT) {
        // Never accept a new owner until broken pipes and power transitions have released old input.
        if (!releaseHeld(device)) {
            WaitForSingleObject(device.stop, 10);
            continue;
        }
        OVERLAPPED io{.hEvent = device.completed};
        DWORD count{};
        if (!ConnectNamedPipe(device.pipe, &io) && GetLastError() != ERROR_PIPE_CONNECTED
            && !finishIo(device, io, count)) {
            DisconnectNamedPipe(device.pipe);
            WaitForSingleObject(device.stop, 10);
            continue;
        }
        while (WaitForSingleObject(device.stop, 0) == WAIT_TIMEOUT) {
            BYTE command[1 + hid::keyboardSize];
            io = {.hEvent = device.completed};
            if (!ReadFile(device.pipe, command, sizeof(command), &count, &io) && !finishIo(device, io, count)) break;
            const bool accepted = dispatch(device, command, count);
            const BYTE reply[]{hid::version, BYTE(accepted ? 0 : 1), BYTE(InterlockedCompareExchange(&device.leds, 0, 0))};
            io = {.hEvent = device.completed};
            if (!WriteFile(device.pipe, reply, sizeof(reply), &count, &io) && !finishIo(device, io, count)) break;
            if (count != sizeof(reply)) break;
        }
        DisconnectNamedPipe(device.pipe);
    }
    return 0;
}

EVT_WDF_DEVICE_D0_EXIT powerDown;
NTSTATUS powerDown(WDFDEVICE handle, WDF_POWER_DEVICE_STATE)
{
    auto& device = *context(handle);
    if (device.worker) {
        SetEvent(device.stop);
        WaitForSingleObject(device.worker, INFINITE);
        CloseHandle(device.worker);
        device.worker = nullptr;
    }
    if (device.pipe && device.pipe != INVALID_HANDLE_VALUE) CloseHandle(device.pipe);
    if (device.stop) CloseHandle(device.stop);
    if (device.ready) CloseHandle(device.ready);
    if (device.completed) CloseHandle(device.completed);
    device.pipe = device.stop = device.ready = device.completed = nullptr;
    return STATUS_SUCCESS;
}

EVT_WDF_DEVICE_D0_ENTRY powerUp;
NTSTATUS powerUp(WDFDEVICE handle, WDF_POWER_DEVICE_STATE)
{
    auto& device = *context(handle);
    PSECURITY_DESCRIPTOR security{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;RC;;;OW)", SDDL_REVISION_1, &security, nullptr))
        return STATUS_ACCESS_DENIED;
    SECURITY_ATTRIBUTES access{sizeof(access), security, FALSE};
    device.pipe = CreateNamedPipeW(pipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 64, 64, 0, &access);
    LocalFree(security);
    if (device.pipe == INVALID_HANDLE_VALUE) return STATUS_DEVICE_NOT_READY;
    device.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    device.ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    device.completed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    device.leds = 0;
    if (device.stop && device.ready && device.completed)
        device.worker = CreateThread(nullptr, 0, serve, &device, 0, nullptr);
    if (device.worker) return STATUS_SUCCESS;
    powerDown(handle, WdfPowerDeviceD3);
    return STATUS_INSUFFICIENT_RESOURCES;
}

EVT_WDF_DRIVER_DEVICE_ADD addDevice;
NTSTATUS addDevice(WDFDRIVER, PWDFDEVICE_INIT init)
{
    WdfFdoInitSetFilter(init);
    WDF_PNPPOWER_EVENT_CALLBACKS callbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&callbacks);
    callbacks.EvtDeviceD0Entry = powerUp;
    callbacks.EvtDeviceD0Exit = powerDown;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &callbacks);

    WDF_OBJECT_ATTRIBUTES config;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&config, Device);
    WDFDEVICE handle{};
    auto status = WdfDeviceCreate(&init, &config, &handle);
    if (!NT_SUCCESS(status)) return status;

    WDF_IO_QUEUE_CONFIG queue;
    WDF_IO_QUEUE_CONFIG_INIT(&queue, WdfIoQueueDispatchManual);
    queue.PowerManaged = WdfTrue;
    status = WdfIoQueueCreate(handle, &queue, WDF_NO_OBJECT_ATTRIBUTES, &context(handle)->reads);
    if (!NT_SUCCESS(status)) return status;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queue, WdfIoQueueDispatchParallel);
    queue.PowerManaged = WdfTrue;
    queue.EvtIoDeviceControl = deviceControl;
    return WdfIoQueueCreate(handle, &queue, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}
}

extern "C" DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, addDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
