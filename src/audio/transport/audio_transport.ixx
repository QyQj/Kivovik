export module kivovik.audio_transport;

import std;
import kivovik.audio;
import kivovik.transport;

export namespace kivovik::audio {
enum class LinkState { opening, active, timeout, deviceError, networkError };

constexpr unsigned wireRate(bool ipv6)
{
    return ((ipv6 ? 40 : 20) + 8 + stream::packetOverheadBytes + packetBytes)
           * 8 * standardFormat.sampleRate / samplesPerChannel;
}

// Bind before the TLS exchange. Each channel starts exactly once with fresh keys.
class Channel {
public:
    explicit Channel(std::string localAddress);
    ~Channel();
    std::uint16_t port() const;
    bool ipv6() const;
    void start(bool sender, const stream::UdpPeer& peer, std::span<const std::byte> secret, Devices devices);
    LinkState state() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
