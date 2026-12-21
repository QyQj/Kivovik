export module video_lab.pattern;
import kivovik.video;
import std;

namespace lab {
inline constexpr std::array<std::uint32_t, 8> bars{0xf5f5f5, 0xffdb4b, 0x3be5ee, 0x40dc91, 0xe75fd4, 0xf9545d, 0x4466f4, 0x10131a};

inline double patternTime(std::uint64_t sequence, int fps)
{
    return std::min<double>(sequence % (fps * 12), fps * 10) / fps;
}

export std::function<void(void*, std::uint64_t)> gpuPattern(int fps);
export std::vector<std::uint32_t> pattern(kivovik::DisplayResolution size, int fps, std::uint64_t sequence);
}
