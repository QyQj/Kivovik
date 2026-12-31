export module kivovik.desktop_geometry;
import std;

export namespace kivovik {
struct ScreenId {
    std::uint32_t low{}, high{}, source{};

    constexpr bool physical() const { return low || high; }
    constexpr int slot() const { return !physical() && source >= 1 && source <= 8 ? int(source - 1) : -1; }
    static constexpr ScreenId virtualScreen(int slot) { return {0, 0, std::uint32_t(slot) + 1}; }
    bool operator==(const ScreenId&) const = default;
};

struct PixelPoint {
    int x{}, y{};
    bool operator==(const PixelPoint&) const = default;
};

struct PixelRect {
    int left{}, top{}, right{}, bottom{};
    constexpr std::int64_t width() const { return std::int64_t{right} - left; }
    constexpr std::int64_t height() const { return std::int64_t{bottom} - top; }
    constexpr bool contains(PixelPoint p) const
    {
        return left <= p.x && p.x < right && top <= p.y && p.y < bottom;
    }
    bool operator==(const PixelRect&) const = default;
};

// Physical pixels in a single Windows layout. The shared monitor can have
// any origin. Its dimensions never depend on video scaling or window DPI.
struct DesktopGeometry {
    PixelRect shared, desktop;
    std::uintptr_t monitor{};
    bool operator==(const DesktopGeometry&) const = default;

    constexpr bool valid() const
    {
        return shared.width() > 0 && shared.height() > 0 && desktop.width() <= 65536 && desktop.height() <= 65536
            && shared.left >= desktop.left && shared.top >= desktop.top
            && shared.right <= desktop.right && shared.bottom <= desktop.bottom;
    }

    constexpr std::optional<PixelPoint> point(int x, int y) const
    {
        if (!valid() || x < 0 || x > 65535 || y < 0 || y > 65535) return {};
        const auto axis = [](int value, int origin, std::int64_t size) {
            return static_cast<int>(origin + (value * (size - 1) + 32767) / 65535);
        };
        return PixelPoint{axis(x, shared.left, shared.width()), axis(y, shared.top, shared.height())};
    }

    constexpr std::optional<PixelPoint> normalized(PixelPoint p) const
    {
        if (!valid() || !shared.contains(p)) return {};
        const auto axis = [](int position, int origin, std::int64_t size) {
            return size <= 1 ? 0 : static_cast<int>(((position - std::int64_t{origin}) * 65535 + (size - 1) / 2) / (size - 1));
        };
        return PixelPoint{axis(p.x, shared.left, shared.width()), axis(p.y, shared.top, shared.height())};
    }

    constexpr std::optional<PixelPoint> turn(PixelPoint origin, int dx, int dy) const
    {
        if (!valid()) return {};
        return PixelPoint{
            static_cast<int>(std::clamp<std::int64_t>(std::int64_t{origin.x} + dx, shared.left, shared.right - 1)),
            static_cast<int>(std::clamp<std::int64_t>(std::int64_t{origin.y} + dy, shared.top, shared.bottom - 1))};
    }

    constexpr std::optional<PixelPoint> injection(PixelPoint p, int range = 65536) const
    {
        if (!valid() || !shared.contains(p) || desktop.width() > range || desktop.height() > range) return {};
        const auto axis = [range](int position, int origin, std::int64_t size) {
            // A rounded-down center can fall in the preceding pixel on very wide desktops.
            // Keep at least ceil(offset * range / size), the first code inside this pixel.
            const auto offset = position - std::int64_t{origin};
            const auto bias = std::max<std::int64_t>(range / 2, size - 1);
            return static_cast<int>((offset * range + bias) / size);
        };
        return PixelPoint{axis(p.x, desktop.left, desktop.width()), axis(p.y, desktop.top, desktop.height())};
    }
};

void selectDesktopMonitor(std::uintptr_t monitor);
std::uintptr_t desktopMonitor();
std::optional<DesktopGeometry> desktopGeometry();
}
