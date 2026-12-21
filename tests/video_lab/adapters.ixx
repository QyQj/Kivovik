export module video_lab.adapters;

import std;

namespace lab {

export struct Adapter {
    std::uint64_t luid;
    std::wstring name;
    std::string vendor;
    std::wstring encoder;
};

export std::vector<Adapter> enumerateAdapters();
export bool textureMatches(void* nativeTexture, std::uint64_t luid);
}
