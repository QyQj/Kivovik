// Adapted from VirtualDrivers/Virtual-Display-Driver 26.12.3 (MIT).
// Copyright (c) Microsoft Corporation and 2024 Virtual Display. See LICENSE.txt.
#define NOMINMAX
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <wdf.h>
#include <IddCx.h>

import kivovik.display_control;
import kivovik.display_modes;
import kivovik.display_swap_chain;

namespace {
using namespace kivovik::display_driver;
using namespace kivovik::display_control;
static_assert(attachMonitor == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_WRITE_ACCESS));
static_assert(addMonitor == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x802, METHOD_BUFFERED, FILE_WRITE_ACCESS));
static_assert(updateMonitor == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x803, METHOD_BUFFERED, FILE_WRITE_ACCESS));
static_assert(removeMonitor == CTL_CODE(FILE_DEVICE_UNKNOWN, 0x804, METHOD_BUFFERED, FILE_WRITE_ACCESS));

struct DisplayDevice {
    SRWLOCK lock;
    IDDCX_ADAPTER adapter;
    bool d3d12;
    struct {
        IDDCX_MONITOR monitor;
        WDFFILEOBJECT owner;
    } outputs[maxMonitors];

    NTSTATUS disconnect(unsigned id)
    {
        auto& output = outputs[id];
        const NTSTATUS status = IddCxMonitorDeparture(output.monitor);
        if (NT_SUCCESS(status)) output = {};
        return status;
    }
};

using AdapterStatus = LONG;
using FileClosing = BOOLEAN;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DisplayDevice, displayDevice)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AdapterStatus, adapterStatus)
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(FileClosing, fileClosing)

NTSTATUS NTAPI adapterInitialized(IDDCX_ADAPTER adapter, const IDARG_IN_ADAPTER_INIT_FINISHED* result)
{
    InterlockedExchange(adapterStatus(adapter), NT_SUCCESS(result->AdapterInitStatus) ? 1 : -1);
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI enterD0(WDFDEVICE device, WDF_POWER_DEVICE_STATE)
{
    auto& state = *displayDevice(device);
    if (state.adapter) return STATUS_SUCCESS;
    // IddCx 1.11 requires feature negotiation before creating the adapter.
    if (IDD_IS_FUNCTION_AVAILABLE(IddCxCheckOsFeatureSupport)) {
        IDARG_OUT_FEATURES_SUPPORTED features{};
        features.Size = sizeof(features);
        const NTSTATUS status = IddCxCheckOsFeatureSupport(&features);
        if (!NT_SUCCESS(status)) return status;
        state.d3d12 = (features.Features_1_11 & IDDCX_DEVICE_FEATURES_1_11_D3D12) != 0;
    }
    IDDCX_ADAPTER_CAPS caps{};
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = maxMonitors;
    if (highColorSupported())
        caps.Flags = IDDCX_ADAPTER_FLAGS_CAN_PROCESS_FP16;
    auto& endpoint = caps.EndPointDiagnostics;
    endpoint.Size = sizeof(endpoint);
    endpoint.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    endpoint.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    endpoint.pEndPointFriendlyName = L"Kivovik Virtual Display Adapter";
    endpoint.pEndPointManufacturerName = L"Kivovik";
    endpoint.pEndPointModelName = L"Kivovik";
    IDDCX_ENDPOINT_VERSION version{};
    version.Size = sizeof(version);
    version.MajorVer = 1;
    endpoint.pFirmwareVersion = &version;
    endpoint.pHardwareVersion = &version;

    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AdapterStatus);
    IDARG_IN_ADAPTER_INIT input{};
    input.WdfDevice = device;
    input.pCaps = &caps;
    input.ObjectAttributes = &attributes;
    IDARG_OUT_ADAPTER_INIT result{};
    const NTSTATUS status = IddCxAdapterInitAsync(&input, &result);
    if (NT_SUCCESS(status)) state.adapter = result.AdapterObject;
    return status;
}

NTSTATUS connectMonitor(DisplayDevice& state, WDFFILEOBJECT file, unsigned id, Mode mode)
{
    MonitorDescriptor edid(id, mode, highColorSupported());
    IDDCX_MONITOR_INFO info{};
    info.Size = sizeof(info);
    info.MonitorType = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    info.ConnectorIndex = id;
    info.MonitorContainerId = {0x5733a788, 0x411e, 0x4219, {0xaa, 0xb6, 0xf4, 0x96, 0x71, 0xb6, 0x24, 0x15}};
    info.MonitorContainerId.Data1 += id;
    info.MonitorDescription.Size = sizeof(info.MonitorDescription);
    info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    info.MonitorDescription.DataSize = edid.bytes[126] ? 256 : 128;
    info.MonitorDescription.pData = edid.bytes;
    WDF_OBJECT_ATTRIBUTES attributes;
    monitorAttributes(attributes);
    IDARG_IN_MONITORCREATE input{};
    input.ObjectAttributes = &attributes;
    input.pMonitorInfo = &info;
    IDARG_OUT_MONITORCREATE created{};
    NTSTATUS status = IddCxMonitorCreate(state.adapter, &input, &created);
    if (!NT_SUCCESS(status)) return status;
    configureMonitor(created.MonitorObject, state.d3d12);
    IDARG_OUT_MONITORARRIVAL arrival{};
    status = initializeMode(created.MonitorObject, mode);
    if (NT_SUCCESS(status)) status = IddCxMonitorArrival(created.MonitorObject, &arrival);
    if (NT_SUCCESS(status)) {
        state.outputs[id] = {created.MonitorObject, file};
    } else {
        WdfObjectDelete(created.MonitorObject);
    }
    return status;
}

NTSTATUS applyRequest(DisplayDevice& state, WDFFILEOBJECT file, ULONG code, MonitorRequest request)
{
    if (*fileClosing(file)) return STATUS_FILE_CLOSED;
    const auto [id, mode] = request;
    if (id >= maxMonitors) return STATUS_INVALID_PARAMETER;
    auto& output = state.outputs[id];
    if (code == removeMonitor || code == updateMonitor) {
        if (!output.monitor) return STATUS_NOT_FOUND;
        if (output.owner != file) return STATUS_ACCESS_DENIED;
        if (code == removeMonitor) return state.disconnect(id);
    } else if (output.monitor) {
        return STATUS_SHARING_VIOLATION;
    }
    if (!mode.valid()) return STATUS_INVALID_PARAMETER;
    if (mode.bitsPerChannel == 10 && !highColorSupported()) return STATUS_NOT_SUPPORTED;
    if (!state.adapter) return STATUS_DEVICE_NOT_READY;
    const LONG ready = InterlockedCompareExchange(adapterStatus(state.adapter), 0, 0);
    if (ready <= 0) return ready ? STATUS_DEVICE_CONFIGURATION_ERROR : STATUS_DEVICE_NOT_READY;

    if (code == updateMonitor) return updateMode(output.monitor, mode);
    return connectMonitor(state, file, id, mode);
}

NTSTATUS readRequest(WDFREQUEST request, ULONG code, size_t size, MonitorRequest& input)
{
    size_t required;
    switch (code) {
    case attachMonitor: required = sizeof(Mode); break;
    case addMonitor:
    case updateMonitor: required = sizeof(MonitorRequest); break;
    case removeMonitor: required = sizeof(unsigned); break;
    default: return STATUS_INVALID_DEVICE_REQUEST;
    }
    if (size != required) return STATUS_INVALID_PARAMETER;
    void* buffer = nullptr;
    const NTSTATUS status = WdfRequestRetrieveInputBuffer(request, required, &buffer, nullptr);
    if (!NT_SUCCESS(status)) return status;
    if (code == attachMonitor) input.mode = *static_cast<const Mode*>(buffer);
    else if (code == removeMonitor) input.id = *static_cast<const unsigned*>(buffer);
    else input = *static_cast<const MonitorRequest*>(buffer);
    return STATUS_SUCCESS;
}

void NTAPI control(WDFDEVICE device, WDFREQUEST request, size_t outputSize, size_t inputSize, ULONG code)
{
    WDFFILEOBJECT file = WdfRequestGetFileObject(request);
    MonitorRequest input{};
    NTSTATUS status = file && !outputSize ? readRequest(request, code, inputSize, input) : STATUS_INVALID_DEVICE_REQUEST;
    if (NT_SUCCESS(status)) {
        auto& state = *displayDevice(device);
        AcquireSRWLockExclusive(&state.lock);
        status = applyRequest(state, file, code, input);
        ReleaseSRWLockExclusive(&state.lock);
    }
    WdfRequestComplete(request, status);
}

void NTAPI cleanup(WDFFILEOBJECT file)
{
    const auto device = WdfFileObjectGetDevice(file);
    auto& state = *displayDevice(device);
    bool occupied = false;
    bool failed = false;
    AcquireSRWLockExclusive(&state.lock);
    *fileClosing(file) = TRUE;
    for (unsigned id = 0; id < maxMonitors; ++id) {
        auto& output = state.outputs[id];
        if (output.owner == file) {
            output.owner = nullptr;
            state.disconnect(id);
        }
        if (output.owner) occupied = true;
        else if (output.monitor) failed = true;
    }
    // A failed departure must not restart another owner's live displays.
    if (failed && !occupied) InterlockedExchange(adapterStatus(state.adapter), -1);
    ReleaseSRWLockExclusive(&state.lock);
    if (failed && !occupied) WdfDeviceSetFailed(device, WdfDeviceFailedAttemptRestart);
}

NTSTATUS NTAPI addDevice(WDFDRIVER, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS power;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&power);
    power.EvtDeviceD0Entry = enterD0;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &power);
    WDF_FILEOBJECT_CONFIG files;
    WDF_FILEOBJECT_CONFIG_INIT(&files, WDF_NO_EVENT_CALLBACK, WDF_NO_EVENT_CALLBACK, cleanup);
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, FileClosing);
    WdfDeviceInitSetFileObjectConfig(init, &files, &attributes);

    IDD_CX_CLIENT_CONFIG config;
    IDD_CX_CLIENT_CONFIG_INIT(&config);
    config.EvtIddCxAdapterInitFinished = adapterInitialized;
    config.EvtIddCxDeviceIoControl = control;
    configureModes(config);
    configureSwapChains(config);
    NTSTATUS status = IddCxDeviceInitConfig(init, &config);
    if (!NT_SUCCESS(status)) return status;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, DisplayDevice);
    WDFDEVICE device;
    status = WdfDeviceCreate(&init, &attributes, &device);
    if (!NT_SUCCESS(status)) return status;
    InitializeSRWLock(&displayDevice(device)->lock);
    status = IddCxDeviceInitialize(device);
    if (!NT_SUCCESS(status)) return status;
    return WdfDeviceCreateDeviceInterface(device, &interfaceId<GUID>, nullptr);
}
}

extern "C" DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING registry)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, addDevice);
    return WdfDriverCreate(driver, registry, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
