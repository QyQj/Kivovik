module;
#include <windows.h>

module kivovik.virtual_hid;

import std;
import kivovik.hid_reports;
import kivovik.desktop_geometry;

namespace kivovik {
namespace {
constexpr bool changeBit(unsigned char& value, int bit, bool down)
{
    const auto previous = value;
    const auto mask = 1u << bit;
    value = static_cast<unsigned char>(down ? value | mask : value & ~mask);
    return value != previous;
}

constexpr bool keyChange(std::array<unsigned char, hid::keyboardSize>& keys, unsigned char usage, bool down)
{
    if (usage < 4 || usage > 0xe7) return false;
    return changeBit(keys[usage >= 0xe0 ? 1 : 2 + usage / 8], usage % 8, down);
}

constexpr void put16(unsigned char* dest, int value)
{
    dest[0] = static_cast<unsigned char>(value);
    dest[1] = static_cast<unsigned char>(static_cast<unsigned>(value) >> 8);
}

using MouseReport = std::array<unsigned char, hid::pointerSize>;

constexpr void setPosition(MouseReport& report, int x, int y)
{
    put16(report.data() + 2, x);
    put16(report.data() + 4, y);
}

constexpr MouseReport scroll(MouseReport report, int steps, bool horizontal)
{
    put16(report.data() + (horizontal ? 8 : 6), steps);
    return report;
}

constexpr MouseReport* changeButton(MouseReport& relative, MouseReport& absolute, bool desktop, int index, bool down)
{
    const auto mask = 1u << index;
    const bool held = ((relative[1] | absolute[1]) & mask) != 0;
    if (held == down) return nullptr;
    // A button stays with the collection that pressed it, even across mode changes.
    const bool useAbsolute = down ? desktop : (absolute[1] & mask) != 0;
    auto& report = useAbsolute ? absolute : relative;
    changeBit(report[1], index, down);
    return &report;
}

constexpr int ticks(int& remainder, int delta)
{
    const auto total = remainder + delta;
    remainder = total % 120;
    return total / 120;
}

constexpr bool splitMove(int dx, int dy, std::uint32_t& count, std::uint32_t& sent, auto write)
{
    count = std::max(1, (std::max(dx < 0 ? -dx : dx, dy < 0 ? -dy : dy) + 32766) / 32767);
    sent = 0;
    for (int left = int(count); left; --left) {
        const auto x = dx / left;
        const auto y = dy / left;
        if (!write(x, y)) return false;
        dx -= x;
        dy -= y;
        ++sent;
    }
    return true;
}

static_assert([] {
    MouseReport relative{hid::pointer}, absolute{hid::position};
    setPosition(absolute, 0x1234, 0x7fff);
    if (changeButton(relative, absolute, true, 1, true) != &absolute || absolute[1] != 2
        || changeButton(relative, absolute, false, 1, true)) return false;
    if (changeButton(relative, absolute, false, 0, true) != &relative || relative[1] != 1) return false;
    const auto vertical = scroll(absolute, -1, false);
    const auto horizontal = scroll(absolute, 2, true);
    if (vertical != MouseReport{hid::position, 2, 0x34, 0x12, 0xff, 0x7f, 0xff, 0xff}
        || horizontal[6] || horizontal[8] != 2 || absolute[6] || absolute[8]) return false;
    setPosition(absolute, 100, 200);
    return absolute[1] == 2 && changeButton(relative, absolute, false, 1, false) == &absolute
        && !absolute[1] && relative[1] == 1 && changeButton(relative, absolute, true, 0, false) == &relative
        && !relative[1] && !changeButton(relative, absolute, true, 0, false);
}());

static_assert([] {
    std::array<unsigned char, hid::keyboardSize> keys{hid::keyboard};
    for (unsigned char usage : {4, 5, 0x39, 0x53, 0xdf, 0xe0, 0xe5, 0xe7})
        if (!keyChange(keys, usage, true) || keyChange(keys, usage, true)) return false;
    if (!keyChange(keys, 4, false) || keys[1] != 0xa1 || keys[2] != 0x20 || keys.back() != 0x80
        || !hid::valid(keys.data(), unsigned(keys.size()))) return false;
    int rem{}, x{}, y{};
    if (ticks(rem, -70) || ticks(rem, -60) != -1 || ticks(rem, 130) != 1 || rem) return false;
    std::uint32_t count{}, sent{};
    if (!splitMove(-65535, 32768, count, sent, [&](int dx, int dy) {
        x += dx;
        y += dy;
        MouseReport report{hid::pointer, 31};
        setPosition(report, dx, dy);
        return hid::valid(report.data(), unsigned(report.size()));
    }) || count != 3 || sent != 3 || x != -65535 || y != 32768) return false;
    return !splitMove(32768, 0, count, sent, [&](int, int) { return !sent; }) && count == 2 && sent == 1;
}());
}

bool VirtualHid::key(unsigned char usage, bool down)
{
    if (failed) return !down;
    // A held HID key repeats in Windows. Do not emit a second make for typematic input.
    return !keyChange(keys, usage, down) || send(keys);
}

bool VirtualHid::button(int index, bool down, std::uint32_t generation)
{
    if (failed) return !down;
    const bool desktop = positionGeneration == generation;
    auto* report = changeButton(relative, absolute, desktop, index, down);
    if (!report) return true;
    if (report == &absolute && !desktop) {
        // Releasing a desktop button mid-turn must not warp to its old press point.
        POINT cursor{};
        const auto layout = desktopGeometry();
        if (layout && GetPhysicalCursorPos(&cursor)) {
            if (const auto point = layout->injection({cursor.x, cursor.y}, 32768))
                setPosition(absolute, point->x, point->y);
        }
    }
    return send(*report);
}

bool VirtualHid::wheel(int delta, bool horizontal, std::uint32_t generation)
{
    const auto steps = ticks(remainder[horizontal], delta);
    return !steps || send(scroll(positionGeneration == generation ? absolute : relative, steps, horizontal));
}

bool VirtualHid::point(int x, int y, std::optional<std::uint32_t> desktopGeneration)
{
    setPosition(absolute, x, y);
    if (!send(absolute)) return false;
    positionGeneration = desktopGeneration;
    return true;
}

bool VirtualHid::move(int dx, int dy, std::uint32_t& count, std::uint32_t& sent)
{
    positionGeneration.reset();
    return splitMove(dx, dy, count, sent, [&](int x, int y) {
        auto report = relative;
        setPosition(report, x, y);
        return send(report);
    });
}
}
