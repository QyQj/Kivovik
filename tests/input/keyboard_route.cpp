module;
#include <windows.h>

module kivovik.tests;

import std;
import kivovik.keyboard_route;

namespace kivovik::tests {
void checkKeyboardRoute()
{
    KeyboardRoute keys;
    const auto press = [&](unsigned key, unsigned scan = 0, bool extended = false) {
        return keys.decide(key, scan, extended, true, true);
    };
    const auto up = [&](unsigned key, bool active = true) {
        return keys.decide(key, 0, false, false, active);
    };

    std::bitset<256> down;
    for (const int key : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN, VK_F12}) {
        down.set(key);
        require(!keys.begin(down), "Wait for a local shortcut before forwarding keys");
        down.reset(key);
    }
    for (const int key : {VK_CAPITAL, VK_NUMLOCK}) {
        down.set(key);
        require(keys.begin(down) && press(key).first == KeyRoute::local && up(key).first == KeyRoute::local,
                "Do not forward a lock key held before capture");
        down.reset(key);
        require(press(key).first == KeyRoute::lockKey && press(key).first == KeyRoute::local
                && up(key).first == KeyRoute::local && !keys.held()
                && press(key).first == KeyRoute::lockKey && up(key, false).first == KeyRoute::local,
                "Pass lock keys through to Windows and synchronize only the first down of each press");
        require(keys.decide(key, 0, false, true, false).first == KeyRoute::local,
                "Ignore lock keys outside foreground capture");
    }
    for (const int first : {VK_NUMPAD1, VK_END}) {
        const auto second = first == VK_END ? VK_NUMPAD1 : VK_END;
        require(press(first, 0x4f).second == 0x4f && press(VK_END, 0x4f, true).second == 0x14f
                && press(VK_NUMLOCK).first == KeyRoute::lockKey && up(VK_NUMLOCK).first == KeyRoute::local
                && keys.decide(second, 0x4f, false, false, true).second == 0x4f
                && keys.decide(VK_END, 0x4f, true, false, true).second == 0x14f && !keys.held(),
                "Keep keypad 1 and End independently held across a Num Lock change");
    }
    require(press(VK_SCROLL).first == KeyRoute::remote && up(VK_SCROLL).first == KeyRoute::remote,
            "Do not change the existing Scroll Lock route");
    down.set('A').set(VK_F23);
    require(keys.begin(down) && !keys.held() && press('A').first == KeyRoute::local
            && press('B').first == KeyRoute::remote && up('B').first == KeyRoute::remote
            && up('A').first == KeyRoute::local && press('A').first == KeyRoute::remote
            && up('A').first == KeyRoute::remote && !keys.held(),
            "Held local keys do not block other keys or leak repeats and releases");
    require(keys.localHold(VK_F23, true) && keys.localHold(VK_F23, false)
            && !keys.localHold(VK_F23, true), "Window messages skip local repeats through key-up");
    require(keys.begin(down) && keys.begin({}) && press('A').first == KeyRoute::remote
            && up('A').first == KeyRoute::remote, "Reacquiring discards stale local holds");

    require(keys.decide('C', 0x2e, false, true, false).first == KeyRoute::local && !keys.held(),
            "Never take new keys outside confirmed foreground capture");
    require(up(VK_LCONTROL).first == KeyRoute::local, "An unowned modifier release remains local");
    require(press(VK_PACKET, 0x3a).first == KeyRoute::local, "Ignore Unicode packets");
    require(press(VK_RSHIFT, 0x36, true) == std::pair{KeyRoute::remote, 0x36}
            && press(VK_OEM_2, 0x35) == std::pair{KeyRoute::remote, 0x35}
            && keys.decide(VK_OEM_2, 0x35, false, false, true) == std::pair{KeyRoute::remote, 0x35}
            && up(VK_RSHIFT) == std::pair{KeyRoute::remote, 0x36} && !keys.held(),
            "Forward right Shift + slash without an E0 prefix on either key");
    require(KeyboardRoute::scanFor(VK_SHIFT, 0x36, true) == 0x36
            && KeyboardRoute::scanFor(VK_LSHIFT, 0xe02a, false) == 0x2a
            && KeyboardRoute::scanFor(VK_DIVIDE, 0x35, true) == 0x135,
            "Normalize Shift in window messages while keeping keypad divide extended");
    require(press(VK_LCONTROL, 0x1d) == std::pair{KeyRoute::remote, 0x1d}
            && press('C').first == KeyRoute::remote && up('C').first == KeyRoute::remote
            && up(VK_LCONTROL).second == 0x1d, "Handle a virtual Ctrl+C with no scan and a hardware modifier");
    for (const auto ctrl : {VK_LCONTROL, VK_RCONTROL}) {
        press(ctrl);
        require(press('V').first == KeyRoute::remote && keys.pasteShortcut(),
                "Recognize Ctrl+V from captured modifiers even when Windows did not receive Ctrl");
        for (const auto modifier : {VK_LSHIFT, VK_RMENU, VK_LWIN}) {
            press(modifier);
            require(!keys.pasteShortcut(), "Leave modified paste combinations unchanged");
            up(modifier);
        }
        up('V');
        require(!keys.pasteShortcut(), "Do not repeat a file paste at key-up");
        up(ctrl);
    }
    for (auto key : {VK_F11, VK_ESCAPE, VK_TAB, VK_F4, VK_LWIN, VK_RWIN}) {
        require(press(key).first == KeyRoute::remote && up(key).first == KeyRoute::remote, "Pass regular system keys");
    }
    require(press(VK_MENU, 0x38, true).second == 0x138 && press(VK_TAB).first == KeyRoute::remote
            && up(VK_TAB).first == KeyRoute::remote && up(VK_RMENU).second == 0x138,
            "Right Alt and Tab preserve extended scan codes");
    require(press(VK_LWIN).first == KeyRoute::remote && press('E').first == KeyRoute::remote
            && up('E').first == KeyRoute::remote && press('L').first == KeyRoute::local
            && up('L').first == KeyRoute::local && up(VK_LWIN).first == KeyRoute::remote, "Route Win+E and exclude Win+L");
    require(press('X', 0x2d).second == 0x2d && press('X', 0x2c).second == 0x2d && up('X').second == 0x2d,
            "A repeated key owns its initial scan until release");
    require(press(VK_CONTROL, 0x1d, true).second == 0x11d && press(VK_LMENU).first == KeyRoute::remote
            && press(VK_SHIFT, 0x36).second == 0x36 && press(VK_DELETE, 0x53, true).first == KeyRoute::local
            && press('X').first == KeyRoute::fullScreen, "Recognize reserved combinations with right modifiers");
    for (auto key : {VK_RCONTROL, VK_LMENU, VK_RSHIFT, int('X')})
        require(up(key, false).first == KeyRoute::swallow, "Drain only keys owned before the local shortcut");
    require(!keys.held() && press(VK_F12).first == KeyRoute::release
            && keys.decide(VK_F12, 0, false, true, false).first == KeyRoute::swallow
            && up(VK_F12, false).first == KeyRoute::swallow && !keys.held(), "F12 release is local and consumes repeats");
}
}
