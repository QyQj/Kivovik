export module kivovik.audio:resampler;

import :pcm;
import std;

export namespace kivovik::audio {
class Resampler {
public:
    Resampler(PcmFormat source, PcmFormat destination);
    ~Resampler();

    // Interleaved floats, valid until the next call. Empty input drains the tail.
    std::span<const float> convert(std::span<const float> input);
    std::int64_t delay(unsigned rate) const;
    void correctClock(int ppm);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
