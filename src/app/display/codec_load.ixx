export module kivovik.codec_load;

import std;

namespace kivovik {

export struct CodecLoad {
    int frameRate = 0;
    double peakEncodeMs = 0;
    double peakDecodeMs = 0;

    void observe(int fps, std::uint32_t encodeUs, std::uint32_t decodeUs)
    {
        if (frameRate != fps) *this = {.frameRate = fps};
        peakEncodeMs = std::max(peakEncodeMs, encodeUs / 1000.0);
        peakDecodeMs = std::max(peakDecodeMs, decodeUs / 1000.0);
    }

    bool operator==(const CodecLoad&) const = default;
};

}
