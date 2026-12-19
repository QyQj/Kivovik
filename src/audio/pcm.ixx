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
enum class Quality : std::uint8_t { smooth, standard, high };

struct Profile {
    unsigned bitrate;
    unsigned samples;
    unsigned bytes;
    unsigned data;
    unsigned maxParity;
};

constexpr Profile profile(Quality quality)
{
    switch (quality) {
    case Quality::smooth: return {64'000, 480, 80, 2, 1};
    case Quality::high: return {256'000, 240, 160, 4, 2};
    default: return {128'000, 240, 80, 4, 2};
    }
}

inline constexpr unsigned groupSamples = standardFormat.sampleRate / 50;
inline constexpr unsigned maxPacketBytes = profile(Quality::high).bytes;

struct Frame {
    std::uint64_t firstSample{};
    std::array<float, samplesPerChannel * standardFormat.channels> samples{};
    // Local timing only. The capture and render devices belong to different clocks.
    std::chrono::steady_clock::time_point deviceTime{};
    int correctionPpm{};
    std::chrono::steady_clock::time_point rawDeviceTime{};
};

struct Packet {
    std::uint64_t firstSample{};
    std::array<std::byte, maxPacketBytes> bytes{};
    unsigned size = profile(Quality::standard).bytes;
    std::span<const std::byte> payload() const { return std::span(bytes).first(size); }
};

// Retains a partial 5 ms frame between device callbacks.
class FrameAssembler {
public:
    void append(std::span<const float> stereo, const std::function<void(const Frame&)>& consume);
    unsigned pendingSamples() const { return unsigned(used_ / standardFormat.channels); }

private:
    Frame frame_;
    std::size_t used_{};
};
}
