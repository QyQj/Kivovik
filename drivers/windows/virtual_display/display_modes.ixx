// Adapted from VirtualDrivers/Virtual-Display-Driver 26.12.3 (MIT).
// Copyright (c) Microsoft Corporation and 2024 Virtual Display. See LICENSE.txt.
module;
#define NOMINMAX
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <wdf.h>
#include <IddCx.h>

export module kivovik.display_modes;

import kivovik.display_control;

namespace kivovik::display_driver {
using display_control::Mode;

// The EDID describes the panel and its initial preferred timing for its whole lifetime.
// The target timing is mutable and belongs to the IddCx monitor, not to this descriptor.
export struct MonitorDescriptor {
    unsigned char bytes[256]{
        0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x2d, 0x36, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x1c, 0x22, 0x01, 0x04, 0x80, 0x32, 0x1f, 0x78, 0x07, 0xee, 0x95, 0xa3, 0x54, 0x4c, 0x99, 0x26,
        0x0f, 0x50, 0x54, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
        0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c,
        0x45, 0x00, 0x63, 0xc8, 0x10, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0xfd, 0x00, 0x17, 0xf0, 0x0f,
        0xff, 0x37, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xfc,
        0x00, 0x4b, 0x69, 0x76, 0x6f, 0x76, 0x69, 0x6b, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x00,
        0x02, 0x03, 0x20, 0x40, 0xe6, 0x06, 0x0d, 0x01, 0xa2, 0xa2, 0x10, 0xe3, 0x05, 0xd8, 0x00, 0x67,
        0xd8, 0x5d, 0xc4, 0x01, 0x6e, 0x80, 0x00, 0x68, 0x03, 0x0c, 0x00, 0x00, 0x00, 0x30, 0x00, 0x0b,
        // The rest of the CTA block is padding followed by its checksum.
    };

    constexpr MonitorDescriptor(unsigned id, Mode mode, bool highColor)
    {
        // The product code and serial number follow the connector, even when its timing changes.
        bytes[10] = bytes[12] = static_cast<unsigned char>(id + 1);
        bytes[20] = highColor ? 0xb2 : 0xa2;
        bytes[95] = static_cast<unsigned char>(mode.width);
        bytes[96] = static_cast<unsigned char>(mode.width >> 8);
        bytes[97] = static_cast<unsigned char>(mode.height);
        bytes[98] = static_cast<unsigned char>(mode.height >> 8);
        bytes[99] = static_cast<unsigned char>(mode.refreshMilliHz);
        bytes[100] = static_cast<unsigned char>(mode.refreshMilliHz >> 8);
        bytes[101] = static_cast<unsigned char>(mode.refreshMilliHz >> 16);
        bytes[126] = highColor ? 1 : 0;
        for (unsigned i = 0; i < 127; ++i) bytes[127] -= bytes[i];
        bytes[255] = 0x8c;
    }
};

namespace {
constexpr bool validIdentity(const unsigned char* bytes)
{
    return bytes[8] == 0x2d && bytes[9] == 0x36
        && bytes[10] > 0 && bytes[10] <= display_control::maxMonitors && !bytes[11]
        && bytes[12] == bytes[10] && !bytes[13] && !bytes[14] && !bytes[15];
}

constexpr Mode decode(const unsigned char* bytes)
{
    return {bytes[95] | unsigned(bytes[96]) << 8, bytes[97] | unsigned(bytes[98]) << 8,
            bytes[99] | unsigned(bytes[100]) << 8 | unsigned(bytes[101]) << 16, bytes[126] ? 10u : 8u, bytes[126]};
}

Mode nativeMode(const IDDCX_MONITOR_DESCRIPTION& description)
{
    if (description.Type != IDDCX_MONITOR_DESCRIPTION_TYPE_EDID || description.DataSize < 128 || !description.pData)
        return {};
    const auto bytes = static_cast<const unsigned char*>(description.pData);
    if (!validIdentity(bytes) || bytes[93] != 0x0f) return {};
    return decode(bytes);
}

constexpr DISPLAYCONFIG_VIDEO_SIGNAL_INFO signal(Mode mode, bool target)
{
    return display_control::signal<DISPLAYCONFIG_VIDEO_SIGNAL_INFO>(
        mode, target, DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE);
}

constexpr bool validEdids(Mode mode)
{
    for (unsigned id = 0; id < display_control::maxMonitors; ++id) {
        const MonitorDescriptor edid(id, mode, mode.hdr != 0);
        if (!validIdentity(edid.bytes) || edid.bytes[10] != id + 1 || decode(edid.bytes) != mode) return false;
        unsigned base = 0, extension = 0;
        for (unsigned i = 0; i < 128; ++i) {
            base += edid.bytes[i];
            extension += edid.bytes[i + 128];
        }
        if (base % 256 || extension % 256) return false;
    }
    return true;
}
static_assert(validEdids({3840, 2160, 59940, 10, 1}));
static_assert(validEdids({8192, 4320, 999999, 8, 0}));
static_assert(signal({3840, 2160, 59940, 10, 1}, true).pixelRate == 497166336);
static_assert(signal({8192, 4320, 1'000'000, 8, 0}, true).pixelRate == 35'389'440'000ULL);
static_assert(!Mode{8192, 4321, 60000, 10, 1}.valid() && !Mode{1920, 1080, 60000, 8, 1}.valid());

template<class Output>
constexpr void fillMode(Output& output, Mode mode)
{
    output = {};
    output.Size = sizeof(output);
    if constexpr (requires { output.BitsPerComponent; }) {
        output.BitsPerComponent.Rgb = mode.bitsPerChannel == 10 ? IDDCX_BITS_PER_COMPONENT_10 : IDDCX_BITS_PER_COMPONENT_8;
        if constexpr (requires { output.MonitorVideoSignalInfo; })
            output.BitsPerComponent.Rgb |= IDDCX_BITS_PER_COMPONENT_8;
    }
    if constexpr (requires { output.MonitorVideoSignalInfo; }) {
        output.Origin = IDDCX_MONITOR_MODE_ORIGIN_MONITORDESCRIPTOR;
        output.MonitorVideoSignalInfo = signal(mode, false);
    } else {
        output.TargetVideoSignalInfo.targetVideoSignalInfo = signal(mode, true);
    }
}

static_assert([] {
    IDDCX_TARGET_MODE2 target{};
    fillMode(target, {1920, 1080, 60'000, 8, 0});
    if (target.BitsPerComponent.Rgb != IDDCX_BITS_PER_COMPONENT_8) return false;
    fillMode(target, {3840, 2160, 119'880, 10, 1});
    const auto& timing = target.TargetVideoSignalInfo.targetVideoSignalInfo;
    return target.BitsPerComponent.Rgb == IDDCX_BITS_PER_COMPONENT_10
        && timing.activeSize.cx == 3840 && timing.activeSize.cy == 2160
        && timing.vSyncFreq.Numerator == 2997 && timing.vSyncFreq.Denominator == 25;
}());

template<class Input>
NTSTATUS NTAPI parseDescription(const Input* input, IDARG_OUT_PARSEMONITORDESCRIPTION* output)
{
    const auto mode = nativeMode(input->MonitorDescription);
    if (!mode.valid()) return STATUS_INVALID_PARAMETER;
    output->MonitorModeBufferOutputCount = 1;
    output->PreferredMonitorModeIdx = 0;
    if (input->MonitorModeBufferInputCount) {
        if (!input->pMonitorModes) return STATUS_INVALID_PARAMETER;
        fillMode(input->pMonitorModes[0], mode);
    }
    return STATUS_SUCCESS;
}

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(Mode, targetMode)
// IddCx may query the target while handling an update. Never hold this lock over an IddCx call.
SRWLOCK modeLock = SRWLOCK_INIT;

void setTargetMode(IDDCX_MONITOR monitor, Mode mode)
{
    AcquireSRWLockExclusive(&modeLock);
    *targetMode(monitor) = mode;
    ReleaseSRWLockExclusive(&modeLock);
}

template<class Input>
NTSTATUS NTAPI queryModes(IDDCX_MONITOR monitor, const Input* input, IDARG_OUT_QUERYTARGETMODES* output)
{
    output->TargetModeBufferOutputCount = 1;
    if (input->TargetModeBufferInputCount) {
        if (!input->pTargetModes) return STATUS_INVALID_PARAMETER;
        AcquireSRWLockShared(&modeLock);
        const auto mode = *targetMode(monitor);
        ReleaseSRWLockShared(&modeLock);
        fillMode(input->pTargetModes[0], mode);
    }
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI targetInfo(IDDCX_ADAPTER, IDARG_IN_QUERYTARGET_INFO*, IDARG_OUT_QUERYTARGET_INFO* output)
{
    output->TargetCaps = IDDCX_TARGET_CAPS_HIGH_COLOR_SPACE | IDDCX_TARGET_CAPS_WIDE_COLOR_SPACE;
    output->DitheringSupport = {};
    output->DitheringSupport.Rgb = IDDCX_BITS_PER_COMPONENT_8 | IDDCX_BITS_PER_COMPONENT_10;
    return STATUS_SUCCESS;
}
}

export bool highColorSupported()
{
    return IDD_IS_FIELD_AVAILABLE(IDD_CX_CLIENT_CONFIG, EvtIddCxAdapterQueryTargetInfo)
        && IDD_IS_FUNCTION_AVAILABLE(IddCxSwapChainReleaseAndAcquireBuffer2)
        && IDD_IS_FUNCTION_AVAILABLE(IddCxMonitorUpdateModes2);
}

export NTSTATUS initializeMode(IDDCX_MONITOR monitor, Mode mode)
{
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, Mode);
    const NTSTATUS status = WdfObjectAllocateContext(monitor, &attributes, nullptr);
    if (NT_SUCCESS(status)) *targetMode(monitor) = mode;
    return status;
}

export NTSTATUS updateMode(IDDCX_MONITOR monitor, Mode mode)
{
    // The device serializes all writers. Queries read this same mode even when Windows re-enumerates.
    const Mode previous = *targetMode(monitor);
    if (previous == mode) return STATUS_SUCCESS;
    setTargetMode(monitor, mode);
    NTSTATUS status;
    if (highColorSupported()) {
        IDDCX_TARGET_MODE2 target{};
        fillMode(target, mode);
        const IDARG_IN_UPDATEMODES2 update{IDDCX_UPDATE_REASON_OTHER, 1, &target};
        status = IddCxMonitorUpdateModes2(monitor, &update);
    } else {
        IDDCX_TARGET_MODE target{};
        fillMode(target, mode);
        const IDARG_IN_UPDATEMODES update{IDDCX_UPDATE_REASON_OTHER, 1, &target};
        status = IddCxMonitorUpdateModes(monitor, &update);
    }
    if (!NT_SUCCESS(status)) setTargetMode(monitor, previous);
    return status;
}

export void configureModes(IDD_CX_CLIENT_CONFIG& config)
{
    config.EvtIddCxMonitorGetDefaultDescriptionModes = [](IDDCX_MONITOR, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES*,
                                                         IDARG_OUT_GETDEFAULTDESCRIPTIONMODES*) { return STATUS_NOT_IMPLEMENTED; };
    if (highColorSupported()) {
        config.EvtIddCxAdapterQueryTargetInfo = targetInfo;
        config.EvtIddCxParseMonitorDescription2 = parseDescription<IDARG_IN_PARSEMONITORDESCRIPTION2>;
        config.EvtIddCxMonitorQueryTargetModes2 = queryModes<IDARG_IN_QUERYTARGETMODES2>;
        config.EvtIddCxAdapterCommitModes2 = [](IDDCX_ADAPTER, const IDARG_IN_COMMITMODES2*) { return STATUS_SUCCESS; };
        config.EvtIddCxMonitorSetDefaultHdrMetaData = [](IDDCX_MONITOR, const IDARG_IN_MONITOR_SET_DEFAULT_HDR_METADATA*) {
            return STATUS_SUCCESS;
        };
        config.EvtIddCxMonitorSetGammaRamp = [](IDDCX_MONITOR, const IDARG_IN_SET_GAMMARAMP*) { return STATUS_SUCCESS; };
    } else {
        config.EvtIddCxParseMonitorDescription = parseDescription<IDARG_IN_PARSEMONITORDESCRIPTION>;
        config.EvtIddCxMonitorQueryTargetModes = queryModes<IDARG_IN_QUERYTARGETMODES>;
        config.EvtIddCxAdapterCommitModes = [](IDDCX_ADAPTER, const IDARG_IN_COMMITMODES*) { return STATUS_SUCCESS; };
    }
}
}
