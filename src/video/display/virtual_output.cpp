module;
#include <windows.h>
#include <QLoggingCategory>

module kivovik.video:virtual_output;

import kivovik.video;
import kivovik.virtual_device;
import :display_topology;
import :display_layout;
import std;

namespace kivovik {
namespace {
using namespace std::chrono_literals;

std::pair<bool, int> readColor(const DISPLAYCONFIG_PATH_TARGET_INFO& target)
{
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2 info{};
    info.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, sizeof(info), target.adapterId, target.id};
    if (DisplayConfigGetDeviceInfo(&info.header) == ERROR_SUCCESS)
        return {info.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR, int(info.bitsPerColorChannel)};

    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO legacy{};
    legacy.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(legacy), target.adapterId, target.id};
    if (DisplayConfigGetDeviceInfo(&legacy.header) != ERROR_SUCCESS)
        throw std::runtime_error("Windows 无法确认虚拟屏的 HDR 状态和输出色深。");
    return {legacy.advancedColorEnabled != 0, int(legacy.bitsPerColorChannel)};
}

void setColor(const DISPLAYCONFIG_PATH_TARGET_INFO& target, VirtualDisplayMode mode)
{
    const std::pair desired{mode.hdr, mode.bitsPerChannel};
    auto color = readColor(target);
    if (color.first != mode.hdr) {
        DISPLAYCONFIG_SET_HDR_STATE hdr{};
        hdr.header = {DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE, sizeof(hdr), target.adapterId, target.id};
        hdr.enableHdr = mode.hdr;
        auto status = DisplayConfigSetDeviceInfo(&hdr.header);
        if (status == ERROR_INVALID_PARAMETER || status == ERROR_NOT_SUPPORTED) {
            DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE legacy{};
            legacy.header = {DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE, sizeof(legacy), target.adapterId, target.id};
            legacy.enableAdvancedColor = mode.hdr;
            status = DisplayConfigSetDeviceInfo(&legacy.header);
        }
        if (status != ERROR_SUCCESS)
            throw std::runtime_error(std::format("Windows 无法切换虚拟屏 HDR (错误 {})。", status));
    }
    for (int attempt = 0; attempt < 20; ++attempt) {
        color = readColor(target);
        if (color == desired) return;
        std::this_thread::sleep_for(50ms);
    }
    throw std::runtime_error(std::format("虚拟屏实际输出为 {} {} 位，与请求不符。",
        color.first ? "HDR" : "SDR", color.second));
}

DisplayTopology restorableLayout()
{
    auto layout = DisplayTopology::query();
    const auto status = layout.paths.empty() ? ERROR_NOT_FOUND : layout.set(SDC_VALIDATE);
    if (status != ERROR_SUCCESS)
        throw std::runtime_error(std::format("当前会话无法恢复显示器布局 (错误 {})，已取消切换。请使用本地控制台。", status));
    return layout;
}

bool verifyOriginal(DisplayTopology& original) noexcept
{
    // Check the final topology independently of the device node and the result of SetDisplayConfig.
    for (int retry = 0; retry < 10; ++retry) {
        try {
            if (DisplayTopology::query().sameLayout(original)) return true;
        } catch (const std::exception& error) {
            if (retry == 9) qWarning("Cannot check the restored desktop: %s", error.what());
        }
        if (retry == 2 || retry == 6) original.set(SDC_APPLY, true);
        std::this_thread::sleep_for(100ms);
    }
    return false;
}

std::optional<DisplayTargets> targetsFor(const DisplayTopology& available, const DisplayTopology& original,
                                         const display::Instances& instances, const VirtualLayout& layout)
{
    DisplayTopology reserved;
    reserved.paths = original.paths;
    DisplayTargets targets{};
    auto remaining = std::ranges::count_if(layout, &VirtualScreen::enabled);
    // Check each active PnP path once, even when all eight slots are occupied.
    for (const auto& candidate : available.paths) {
        if (!candidate.targetInfo.targetAvailable) continue;
        const auto id = DisplayTopology::instanceId(candidate);
        if (id.empty()) continue;
        const auto match = std::ranges::find_if(instances, [&](const auto& name) {
            return name.front() && !name.back() && !_wcsicmp(name.data(), id.c_str());
        });
        if (match == instances.end()) continue;
        const auto slot = static_cast<std::size_t>(match - instances.begin());
        if (!layout[slot].enabled() || targets[slot].targetInfo.targetAvailable) continue;
        const auto path = available.pathForTarget(candidate.targetInfo, &reserved);
        if (!path) return {};
        targets[slot] = *path;
        if (--remaining == 0) return targets;
        // Inactive paths may offer the same free source to several targets.
        reserved.paths.push_back(*path);
        reserved.paths.back().flags |= DISPLAYCONFIG_PATH_ACTIVE;
    }
    return {};
}

bool outputsActive(const DisplayTopology& original, const display::Instances& instances,
                   const VirtualLayout& layout, bool requireSignal = false, bool checkColor = true)
{
    const auto current = DisplayTopology::query();
    const auto targets = targetsFor(current, original, instances, layout);
    if (!targets || !current.sameLayout(arrangeDisplays(original, *targets, layout, false))) return false;
    for (std::size_t slot = 0; slot < layout.size(); ++slot) {
        const auto& output = layout[slot];
        if (!output.enabled()) continue;
        const auto& path = (*targets)[slot];
        if (!current.matches(path, output.size, output.mode, requireSignal)) return false;
        if (checkColor && readColor(path.targetInfo) != std::pair{output.mode.hdr, output.mode.bitsPerChannel})
            return false;
    }
    return true;
}

void configure(const DisplayTopology& original, const DisplayTargets& targets, const display::Instances& instances,
               const VirtualLayout& layout, bool updating)
{
    auto next = arrangeDisplays(original, targets, layout, updating);
    // Validation sees the previous GDI mode list. Only SDC_APPLY can refresh it.
    auto result = updating ? next.set(SDC_APPLY | SDC_FORCE_MODE_ENUMERATION) : next.set(SDC_VALIDATE, true);
    if (updating && result != ERROR_SUCCESS) {
        next = arrangeDisplays(original, targets, layout, false);
        result = next.set(SDC_APPLY | SDC_FORCE_MODE_ENUMERATION, true);
    } else if (!updating && result == ERROR_SUCCESS) result = next.set(SDC_APPLY, true);
    if (result != ERROR_SUCCESS)
        throw std::runtime_error(std::format("Windows 无法应用虚拟屏布局 (错误 {})。", result));
    if (!outputsActive(original, instances, layout, updating, false))
        throw std::runtime_error("Windows 返回的屏幕布局、尺寸或信号时序与请求不符。请尝试整数刷新率或其他分辨率。");
    for (std::size_t slot = 0; slot < layout.size(); ++slot)
        if (layout[slot].enabled()) setColor(targets[slot].targetInfo, layout[slot].mode);
    if (!outputsActive(original, instances, layout, updating))
        throw std::runtime_error("切换色彩后，虚拟屏布局或刷新率发生变化。");
}

void applyOutputs(const DisplayTopology& original, const display::Instances& instances,
                  const VirtualLayout& layout, bool updating)
{
    const auto until = std::chrono::steady_clock::now() + 5s;
    std::optional<DisplayTargets> targets;
    do {
        targets = targetsFor(DisplayTopology::query(QDC_ALL_PATHS), original, instances, layout);
        if (targets) break;
        std::this_thread::sleep_for(100ms);
    } while (std::chrono::steady_clock::now() < until);
    if (!targets) throw std::runtime_error("当前会话无法使用该虚拟输出，请检查控制台会话和驱动。");

    // Verify the replacement before disabling a panel. Never re-enable a previously hidden panel for this check.
    const auto current = DisplayTopology::query();
    auto extended = layout;
    for (auto& output : extended) {
        if (!output.enabled() || (updating && output.mode.privacy)) continue;
        output.mode.privacy = false;
        if (output.replaces.physical() && (!updating
            || std::ranges::contains(current.paths, output.replaces, &DisplayTopology::sourceId))) output.replaces = {};
    }
    if (extended != layout) configure(original, *targets, instances, extended, updating);
    configure(original, *targets, instances, layout, updating);
}
}

class VirtualOutput {
public:
    explicit VirtualOutput(const VirtualLayout& layout) : original_(restorableLayout()), layout_(layout) {}

    ~VirtualOutput()
    {
        if (!restore()) qWarning("Windows could not restore the original display topology");
    }

    void activate() { apply(layout_, false); }

    void update(const VirtualLayout& layout)
    {
        if (layout == layout_) return;
        try {
            apply(layout, true);
        } catch (...) {
            apply(layout_, true);
            throw;
        }
        layout_ = layout;
    }

    bool active(const VirtualLayout& expected) const
    {
        return layout_ == expected && outputsActive(original_, instances_, layout_);
    }

    bool restore() noexcept
    {
        if (restored_) return *restored_;
        if (std::ranges::any_of(devices_, [](const auto& device) { return device.has_value(); }))
            original_.set(SDC_APPLY);
        const bool removed = display::releaseDevices(devices_);
        // A driver can attach a monitor and then fail before its constructor returns.
        restored_ = verifyOriginal(original_) && removed;
        return *restored_;
    }

private:
    DisplayTopology original_;
    VirtualLayout layout_;
    display::Devices devices_;
    display::Instances instances_{};
    std::optional<bool> restored_;

    void apply(const VirtualLayout& layout, bool updating)
    {
        // An incomplete rollback must not be mistaken for the last confirmed set of devices.
        instances_ = {};
        const auto instances = display::prepareDevices(devices_, layout);
        applyOutputs(original_, instances, layout, updating);
        if (!display::releaseDevices(devices_, layout) || !outputsActive(original_, instances, layout))
            throw std::runtime_error("无法确认虚拟屏已移除或新布局仍然有效。");
        instances_ = instances;
    }
};

void display::saveLayout(std::span<std::byte> snapshot)
{
    restorableLayout().save(snapshot);
}

void display::activateOutput(std::span<const std::byte> snapshot, const Instances& instances,
                             const VirtualLayout& layout, bool updating)
{
    applyOutputs(DisplayTopology::load(snapshot), instances, layout, updating);
}

bool display::outputActive(std::span<const std::byte> snapshot, const Instances& instances, const VirtualLayout& layout)
{
    return outputsActive(DisplayTopology::load(snapshot), instances, layout);
}

void display::restoreLayout(std::span<const std::byte> snapshot)
{
    DisplayTopology::load(snapshot).set(SDC_APPLY);
}

bool display::verifyLayout(std::span<const std::byte> snapshot)
{
    auto original = DisplayTopology::load(snapshot);
    return verifyOriginal(original);
}
}
