export module kivovik.keyboard_route;

import std;

namespace kivovik {
export enum class KeyRoute { local, remote, swallow, release, fullScreen };

export class KeyboardRoute {
    std::array<int, 256> pressed{};

public:
    bool held() const;
    static int scanFor(unsigned vk, unsigned scan, bool extended);
    std::pair<KeyRoute, int> decide(unsigned vk, unsigned scan, bool extended, bool down, bool active);
};
}
