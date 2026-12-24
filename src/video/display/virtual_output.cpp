module;
#include <windows.h>
#include <QLoggingCategory>

module kivovik.video:virtual_output;

import kivovik.video;
import kivovik.virtual_device;
import :display_topology;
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
}

class VirtualOutput {
public:
    VirtualOutput(DisplayResolution size, VirtualDisplayMode mode)
        : size_(size), mode_(mode), original_(restorableLayout())
    {
        device_.emplace(size, mode);
        instance_ = device_->instanceId();
    }

    VirtualOutput(DisplayResolution size, VirtualDisplayMode mode, DisplayTopology original, const std::wstring& instance)
        : size_(size), mode_(mode), original_(std::move(original)), instance_(instance) {}

    ~VirtualOutput()
    {
        if (!restore()) qWarning("Windows could not restore the original display topology");
    }

    void activate()
    {
        const auto until = std::chrono::steady_clock::now() + 5s;
        do {
            const auto path = DisplayTopology::query(QDC_ALL_PATHS).findDevice(instance_);
            if (path) {
                target_ = *path;
                // Confirm the new output before disabling any existing one.
                configure(false);
                if (mode_.privacy) configure(true);
                return;
            }
            std::this_thread::sleep_for(100ms);
        } while (std::chrono::steady_clock::now() < until);
        throw std::runtime_error("系统已创建虚拟显示设备，但当前会话无法使用该输出，请检查控制台会话和驱动。");
    }

    bool active() const
    {
        const auto current = DisplayTopology::query();
        const auto target = current.findDevice(instance_);
        return target && current.matches(*target, size_, mode_) && (mode_.privacy || current.preserves(original_))
            && readColor(target->targetInfo) == std::pair{mode_.hdr, mode_.bitsPerChannel};
    }

    bool restore() noexcept
    {
        if (!device_) return true;
        if (changed_) original_.set(SDC_APPLY);
        const bool removed = device_->remove();
        device_.reset();
        return verifyOriginal(original_) && removed;
    }

private:
    DisplayResolution size_;
    VirtualDisplayMode mode_;
    DisplayTopology original_;
    std::wstring instance_;
    std::optional<VirtualDisplayDevice> device_;
    DISPLAYCONFIG_PATH_INFO target_{};
    bool changed_ = false;

    void configure(bool privacy)
    {
        auto layout = privacy ? DisplayTopology{} : original_;
        layout.makePrimary(target_, size_, mode_.refreshMilliHz);
        changed_ = true;
        layout.apply();
        auto current = DisplayTopology::query();
        auto expected = mode_;
        expected.privacy = privacy;
        if (!current.matches(target_, size_, expected) || (!privacy && !current.preserves(original_)))
            throw std::runtime_error("Windows 返回的屏幕布局、尺寸或信号时序与请求不符。请尝试整数刷新率或其他分辨率。");
        setColor(target_.targetInfo, mode_);
        current = DisplayTopology::query();
        if (!current.matches(target_, size_, expected) || (!privacy && !current.preserves(original_)))
            throw std::runtime_error("切换色彩后，虚拟屏布局或刷新率发生变化。");
    }
};

void display::saveLayout(std::span<std::byte> snapshot)
{
    restorableLayout().save(snapshot);
}

void display::activateOutput(std::span<const std::byte> snapshot, const std::wstring& instance,
                             DisplayResolution size, VirtualDisplayMode mode)
{
    VirtualOutput(size, mode, DisplayTopology::load(snapshot), instance).activate();
}

bool display::outputActive(std::span<const std::byte> snapshot, const std::wstring& instance,
                           DisplayResolution size, VirtualDisplayMode mode)
{
    return VirtualOutput(size, mode, DisplayTopology::load(snapshot), instance).active();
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
