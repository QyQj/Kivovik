module;
#include <windows.h>

module kivovik.keyboard_route;

import std;

namespace kivovik {
bool KeyboardRoute::begin(const std::bitset<256>& down)
{
    // Do not split a local shortcut across the two desktops.
    if (down[VK_SHIFT] || down[VK_CONTROL] || down[VK_MENU] || down[VK_LWIN] || down[VK_RWIN] || down[VK_F12])
        return false;
    localUntilUp = down;
    return true;
}

bool KeyboardRoute::localHold(unsigned vk, bool down)
{
    if (vk >= localUntilUp.size() || !localUntilUp[vk]) return false;
    if (!down) localUntilUp.reset(vk);
    return true;
}

bool KeyboardRoute::held() const
{
    return std::ranges::any_of(pressed, [](int code) { return code != 0; });
}

bool KeyboardRoute::pasteShortcut() const
{
    // Captured modifiers never reach the local desktop's asynchronous key state.
    return pressed['V'] && (pressed[VK_LCONTROL] || pressed[VK_RCONTROL])
        && !pressed[VK_LSHIFT] && !pressed[VK_RSHIFT] && !pressed[VK_LMENU] && !pressed[VK_RMENU]
        && !pressed[VK_LWIN] && !pressed[VK_RWIN];
}

bool KeyboardRoute::isLockKey(unsigned vk)
{
    return vk == VK_CAPITAL || vk == VK_NUMLOCK;
}

int KeyboardRoute::scanFor(unsigned vk, unsigned scan, bool extended)
{
    if (!vk || vk >= 256 || vk == VK_PACKET) return 0;
    // Virtual keyboards can supply just the virtual key. Keep hardware scans intact.
    const auto mapped = (scan & 0xff) ? scan : MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
    if (!(mapped & 0xff)) return 0;
    // The low-level hook can flag right Shift as extended, but E0 36 is not a Shift make code.
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) return int(mapped & 0xff);
    return int(mapped & 0xff) | (extended || (mapped & 0xff00) == 0xe000 ? 0x100 : 0);
}

std::pair<KeyRoute, int> KeyboardRoute::decide(unsigned vk, unsigned scan, bool extended, bool down, bool active)
{
    if (localHold(vk, down)) return {KeyRoute::local, 0};
    if (isLockKey(vk)) {
        if (!active || !down) return {KeyRoute::local, 0};
        localUntilUp.set(vk);
        return {KeyRoute::lockKey, 0};
    }
    const auto mapped = scanFor(vk, scan, extended);
    if (!mapped) return {KeyRoute::local, 0};
    if (vk == VK_CONTROL) vk = (mapped & 0x100) ? VK_RCONTROL : VK_LCONTROL;
    if (vk == VK_MENU) vk = (mapped & 0x100) ? VK_RMENU : VK_LMENU;
    if (vk == VK_SHIFT) vk = (mapped & 0xff) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    // Num Lock can change the virtual key during a press. The keypad has
    // distinct physical scans from the extended navigation cluster.
    constexpr unsigned keypad[] = {
        VK_NUMPAD7, VK_NUMPAD8, VK_NUMPAD9, VK_SUBTRACT,
        VK_NUMPAD4, VK_NUMPAD5, VK_NUMPAD6, VK_ADD,
        VK_NUMPAD1, VK_NUMPAD2, VK_NUMPAD3, VK_NUMPAD0, VK_DECIMAL
    };
    auto& owned = pressed[mapped >= 0x47 && mapped <= 0x53 ? keypad[mapped - 0x47] : vk];
    if (!active) {
        if (!owned) return {KeyRoute::local, 0};
        if (!down) owned = 0;
        return {KeyRoute::swallow, 0};
    }
    if (!down) return owned ? std::pair{KeyRoute::remote, std::exchange(owned, 0)}
                            : std::pair{KeyRoute::local, 0};

    const bool control = pressed[VK_LCONTROL] || pressed[VK_RCONTROL];
    const bool alt = pressed[VK_LMENU] || pressed[VK_RMENU];
    const bool shift = pressed[VK_LSHIFT] || pressed[VK_RSHIFT];
    if ((vk == VK_DELETE && control && alt) || (vk == 'L' && (pressed[VK_LWIN] || pressed[VK_RWIN])))
        return {KeyRoute::local, 0};
    if (!owned) owned = mapped;
    if (vk == VK_F12) return {KeyRoute::release, 0};
    if (vk == 'X' && control && alt && shift) return {KeyRoute::fullScreen, 0};
    return {KeyRoute::remote, owned};
}
}
