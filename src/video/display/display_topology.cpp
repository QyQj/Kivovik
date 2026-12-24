module;
#include <windows.h>
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>

module kivovik.video:display_topology;

import kivovik.video;
import std;

namespace kivovik {
namespace {
using Path = DISPLAYCONFIG_PATH_INFO;

bool sameTarget(const Path& a, const Path& b)
{
    return a.targetInfo.id == b.targetInfo.id && a.targetInfo.adapterId.HighPart == b.targetInfo.adapterId.HighPart
        && a.targetInfo.adapterId.LowPart == b.targetInfo.adapterId.LowPart;
}

bool ownedInterface(const wchar_t* path, const std::wstring& instance, bool monitor)
{
    wchar_t actual[MAX_DEVICE_ID_LEN]{};
    DEVPROPTYPE type{};
    ULONG bytes = sizeof(actual);
    if (CM_Get_Device_Interface_PropertyW(path, &DEVPKEY_Device_InstanceId, &type,
            reinterpret_cast<PBYTE>(actual), &bytes, 0) != CR_SUCCESS || type != DEVPROP_TYPE_STRING)
        return false;
    if (monitor) {
        DEVINST node{}, parent{};
        if (CM_Locate_DevNodeW(&node, actual, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS
            || CM_Get_Parent(&parent, node, 0) != CR_SUCCESS
            || CM_Get_Device_IDW(parent, actual, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return false;
    }
    return _wcsicmp(actual, instance.c_str()) == 0;
}

bool onDevice(const Path& path, const std::wstring& instance)
{
    const auto& target = path.targetInfo;
    DISPLAYCONFIG_TARGET_DEVICE_NAME monitor{};
    monitor.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(monitor), target.adapterId, target.id};
    if (DisplayConfigGetDeviceInfo(&monitor.header) == ERROR_SUCCESS && monitor.monitorDevicePath[0])
        return ownedInterface(monitor.monitorDevicePath, instance, true);
    DISPLAYCONFIG_ADAPTER_NAME adapter{};
    adapter.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, sizeof(adapter), target.adapterId, 0};
    return DisplayConfigGetDeviceInfo(&adapter.header) == ERROR_SUCCESS
        && ownedInterface(adapter.adapterDevicePath, instance, false);
}

bool sameRate(DISPLAYCONFIG_RATIONAL a, DISPLAYCONFIG_RATIONAL b)
{
    if (!a.Denominator || !b.Denominator) return false;
    return std::abs(double(a.Numerator) / a.Denominator - double(b.Numerator) / b.Denominator) <= 0.001;
}
}

class DisplayTopology {
public:
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;

    // Only flat Windows records cross the process boundary. Never share vector pointers.
    void save(std::span<std::byte> buffer) const
    {
        const auto pathBytes = std::as_bytes(std::span(paths));
        const auto modeBytes = std::as_bytes(std::span(modes));
        const UINT32 counts[]{UINT32(paths.size()), UINT32(modes.size())};
        if (paths.empty() || modes.empty() || sizeof(counts) + pathBytes.size() + modeBytes.size() > buffer.size())
            throw std::runtime_error("无法完整保存原显示器布局。");
        auto out = std::ranges::copy(std::as_bytes(std::span(counts)), buffer.begin()).out;
        out = std::ranges::copy(pathBytes, out).out;
        std::ranges::copy(modeBytes, out);
    }

    static DisplayTopology load(std::span<const std::byte> buffer)
    {
        UINT32 counts[2]{};
        if (buffer.size() < sizeof(counts)) throw std::runtime_error("缺少原显示器布局。");
        std::memcpy(counts, buffer.data(), sizeof(counts));
        buffer = buffer.subspan(sizeof(counts));
        DisplayTopology result;
        const auto read = [&](auto& records, std::size_t count) {
            if (!count || count > buffer.size() / sizeof(records.front()))
                throw std::runtime_error("原显示器布局不完整。");
            records.resize(count);
            const auto bytes = std::as_writable_bytes(std::span(records));
            std::memcpy(bytes.data(), buffer.data(), bytes.size());
            buffer = buffer.subspan(bytes.size());
        };
        read(result.paths, counts[0]);
        read(result.modes, counts[1]);
        return result;
    }

    static DisplayTopology query(UINT32 flags = QDC_ONLY_ACTIVE_PATHS)
    {
        DisplayTopology config;
        LONG status = ERROR_INSUFFICIENT_BUFFER;
        for (int retry = 0; retry < 5 && status == ERROR_INSUFFICIENT_BUFFER; ++retry) {
            UINT32 pathCount{}, modeCount{};
            status = GetDisplayConfigBufferSizes(flags, &pathCount, &modeCount);
            if (status != ERROR_SUCCESS) break;
            config.paths.resize(pathCount);
            config.modes.resize(modeCount);
            status = QueryDisplayConfig(flags, &pathCount, config.paths.data(), &modeCount, config.modes.data(), nullptr);
            if (status == ERROR_SUCCESS) {
                config.paths.resize(pathCount);
                config.modes.resize(modeCount);
                return config;
            }
        }
        throw std::runtime_error(std::format("Windows 无法读取显示器配置 (错误 {})。请在本地控制台会话操作。", status));
    }

    std::optional<DISPLAYCONFIG_PATH_INFO> findDevice(const std::wstring& id) const
    {
        // Indirect display drivers may report HDMI. Never infer ownership from a connector or a friendly name.
        for (const bool active : {true, false})
            for (const auto& path : paths)
                if (bool(path.flags & DISPLAYCONFIG_PATH_ACTIVE) == active && path.targetInfo.targetAvailable
                    && onDevice(path, id)) return path;
        return {};
    }

    void makePrimary(DISPLAYCONFIG_PATH_INFO path, DisplayResolution size, int milliHz)
    {
        LONG left = 0;
        for (const auto& info : modes) {
            if (info.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) left = std::min(left, info.sourceMode.position.x);
        }
        // Move the existing desktop as a unit, preserving clone groups and relative positions.
        for (auto& info : modes) {
            if (info.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
                info.sourceMode.position.x += size.width - left;
        }
        DISPLAYCONFIG_MODE_INFO source{};
        source.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
        source.adapterId = path.sourceInfo.adapterId;
        source.id = path.sourceInfo.id;
        source.sourceMode.width = size.width;
        source.sourceMode.height = size.height;
        source.sourceMode.pixelFormat = DISPLAYCONFIG_PIXELFORMAT_32BPP;
        path.sourceInfo.modeInfoIdx = static_cast<UINT32>(modes.size());
        modes.push_back(source);
        path.flags = DISPLAYCONFIG_PATH_ACTIVE;
        path.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
        path.targetInfo.rotation = DISPLAYCONFIG_ROTATION_IDENTITY;
        path.targetInfo.scaling = DISPLAYCONFIG_SCALING_PREFERRED;
        path.targetInfo.scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
        path.targetInfo.refreshRate = {static_cast<UINT32>(milliHz), 1000};
        paths.insert(paths.begin(), path);
    }

    LONG set(UINT32 action, bool flexible = false)
    {
        return SetDisplayConfig(static_cast<UINT32>(paths.size()), paths.data(),
            static_cast<UINT32>(modes.size()), modes.data(), action | SDC_USE_SUPPLIED_DISPLAY_CONFIG
                | (flexible ? SDC_ALLOW_CHANGES : 0));
    }

    void apply()
    {
        auto result = set(SDC_VALIDATE, true);
        if (result == ERROR_SUCCESS) result = set(SDC_APPLY, true);
        if (result != ERROR_SUCCESS)
            throw std::runtime_error(std::format("Windows 无法应用虚拟屏布局 (错误 {})。", result));
    }

    DISPLAYCONFIG_RATIONAL refreshRate(const DISPLAYCONFIG_PATH_INFO& path) const
    {
        const auto index = path.targetInfo.modeInfoIdx;
        if (index < modes.size() && modes[index].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
            // When a target mode is supplied, Windows uses its signal timing instead of the path hint.
            return modes[index].targetMode.targetVideoSignalInfo.vSyncFreq;
        }
        return path.targetInfo.refreshRate;
    }

    bool matches(const DISPLAYCONFIG_PATH_INFO& expected, DisplayResolution size, VirtualDisplayMode mode) const
    {
        if (mode.privacy && paths.size() != 1) return false;
        for (const auto& path : paths) {
            if (!(path.flags & DISPLAYCONFIG_PATH_ACTIVE) || !path.targetInfo.targetAvailable
                || !sameTarget(expected, path) || path.sourceInfo.modeInfoIdx >= modes.size()) continue;
            const auto& info = modes[path.sourceInfo.modeInfoIdx];
            const auto& source = info.sourceMode;
            const auto hz = refreshRate(path);
            if (info.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE || source.position.x || source.position.y
                || source.width != size.width || source.height != size.height
                || !sameRate(hz, {static_cast<UINT32>(mode.refreshMilliHz), 1000})) return false;
            if (path.targetInfo.modeInfoIdx < modes.size()) {
                const auto& target = modes[path.targetInfo.modeInfoIdx];
                if (target.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) return false;
                const auto& signal = target.targetMode.targetVideoSignalInfo;
                if (signal.activeSize.cx != size.width || signal.activeSize.cy != size.height
                    || signal.AdditionalSignalInfo.vSyncFreqDivider > 1) return false;
                // A fractional mode can carry a plausible VSync but an inconsistent pixel clock.
                if (signal.pixelRate && signal.totalSize.cx && signal.totalSize.cy) {
                    const double signalHz = double(signal.pixelRate) / signal.totalSize.cx / signal.totalSize.cy;
                    if (std::abs(signalHz - mode.refreshMilliHz / 1000.0) > 0.001) return false;
                }
            }
            return true;
        }
        return false;
    }

    bool sameLayout(const DisplayTopology& other) const
    {
        if (paths.size() != other.paths.size()) return false;
        for (const auto& original : other.paths) {
            const auto it = std::ranges::find_if(paths, [&](const auto& path) { return sameTarget(path, original); });
            if (it == paths.end() || it->sourceInfo.modeInfoIdx >= modes.size()
                || original.sourceInfo.modeInfoIdx >= other.modes.size()) return false;
            const auto& a = modes[it->sourceInfo.modeInfoIdx].sourceMode;
            const auto& b = other.modes[original.sourceInfo.modeInfoIdx].sourceMode;
            if (a.position.x != b.position.x || a.position.y != b.position.y || a.width != b.width || a.height != b.height
                || it->targetInfo.rotation != original.targetInfo.rotation
                || !sameRate(refreshRate(*it), other.refreshRate(original))) return false;
        }
        return true;
    }

    bool preserves(const DisplayTopology& other) const
    {
        return std::ranges::all_of(other.paths, [&](const auto& original) {
            return std::ranges::any_of(paths, [&](const auto& current) { return sameTarget(current, original); });
        });
    }
};
}
