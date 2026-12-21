export module kivovik.audio_transport;

export import :feedback;
export import :adaptation;
import std;
import kivovik.audio;
import kivovik.transport;

export namespace kivovik::audio {
enum class LinkState { opening, active, timeout, deviceError, deviceChanged, networkError, interrupted };

bool waitForAudioWorkers(std::chrono::milliseconds timeout);

// Bind before the TLS exchange. Each channel starts exactly once with fresh keys.
class Channel {
public:
    explicit Channel(std::string localAddress);
    ~Channel();
    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;
    std::uint16_t port() const;
    bool ipv6() const;
    void start(bool sender, const stream::UdpPeer& peer, std::span<const std::byte> secret, Devices devices,
               Quality quality = Quality::standard, bool adaptive = false);
    void setParity(unsigned parity);
    void setBufferTarget(int milliseconds);
    Metrics metrics() const;
    LinkState state() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}
