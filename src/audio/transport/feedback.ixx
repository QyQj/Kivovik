export module kivovik.audio_transport:feedback;

import std;
import kivovik.audio;
import kivovik.transport;

export namespace kivovik::audio {
constexpr unsigned wireRate(bool ipv6, Quality quality = Quality::standard, unsigned parity = 0)
{
    const auto format = profile(quality);
    return ((ipv6 ? 40 : 20) + 8 + stream::packetOverheadBytes + format.bytes)
           * 8 * 50 * (format.data + parity);
}

// All byte counts include IP, UDP, the common header and the authentication tag.
// Only received datagrams contribute. Reconstruction and PLC never add bytes.
struct Report {
    std::uint32_t sequence{};
    std::uint64_t elapsedMs{};
    std::uint64_t dataBytes{}, parityBytes{};
    std::uint64_t settled{}, missing{}, doubleLoss{}, recovered{}, plcMs{};
    std::uint64_t late{}, lateParity{}, underruns{}, longestRun{};
    std::uint64_t parityPackets{}, parityUseful{};
};

struct Metrics {
    Report received{};
    stream::TransportTime receivedAt{};
    std::uint64_t sentData{}, sentParity{}, feedbackBytes{};
    double sentBps{}, sustainedBps{}, deliveredBps{};
    unsigned parity{};
    stream::TransportTime deviceTime{};
    stream::TransportTime rawDeviceTime{};
    stream::TransportTime lastAudible{};
    std::uint64_t deviceSample{};
    int bufferMs{}, correctionPpm{};
};
}
