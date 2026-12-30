export module kivovik.keyboard_route;

import std;

namespace kivovik {
export enum class KeyRoute { local, remote, swallow, release, fullScreen, lockKey };

export class KeyboardRoute {
    std::array<int, 256> pressed{};
    std::bitset<256> localUntilUp;

public:
    bool begin(const std::bitset<256>& down);
    bool localHold(unsigned vk, bool down);
    bool held() const;
    bool pasteShortcut() const;
    static bool isLockKey(unsigned vk);
    static int scanFor(unsigned vk, unsigned scan, bool extended);
    std::pair<KeyRoute, int> decide(unsigned vk, unsigned scan, bool extended, bool down, bool active);
};
}
