export module kivovik.audio:pcm;

import std;

export namespace kivovik::audio {
struct PcmFormat {
    unsigned sampleRate;
    unsigned channels;
    std::uint32_t channelMask = 0;
};

inline constexpr PcmFormat standardFormat{48'000, 2};
inline constexpr unsigned samplesPerChannel = standardFormat.sampleRate / 200;
inline constexpr unsigned bitrate = 128'000;
inline constexpr unsigned packetBytes = bitrate * samplesPerChannel / (8 * standardFormat.sampleRate);

struct Frame {
    std::uint64_t firstSample{};
    std::array<float, samplesPerChannel * standardFormat.channels> samples{};
};

struct Packet {
    std::uint64_t firstSample{};
    std::array<std::byte, packetBytes> bytes{};
};

// Retains a partial 5 ms frame between device callbacks.
class FrameAssembler {
public:
    void append(std::span<const float> stereo, const std::function<void(const Frame&)>& consume);

private:
    Frame frame_;
    std::size_t used_{};
};
}
