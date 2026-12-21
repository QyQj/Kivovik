export module video_lab.pattern;
import kivovik.video;
import std;

namespace lab {
export std::vector<std::uint32_t> pattern(kivovik::DisplayResolution size, int fps, std::uint64_t sequence);
}
