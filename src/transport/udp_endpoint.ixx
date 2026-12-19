export module kivovik.transport:endpoint;

import std;

export namespace kivovik::stream {
using TransportClock = std::chrono::steady_clock;
using TransportTime = TransportClock::time_point;

inline std::uint32_t timestampUs(TransportTime now)
{
    return static_cast<std::uint32_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count());
}

struct UdpSocketOptions {
    bool connResetDisabled;
    bool dontFragment;
    bool gsoAvailable;
};

UdpSocketOptions configureUdpSocket(std::uintptr_t socket, bool ipv6);

struct UdpPeer {
    std::string address;
    std::uint16_t port = 0;
};

enum class UdpReceiveMode { Blocking, Nonblocking, EventDriven };

struct UdpEndpointConfig {
    std::string localAddress;
    UdpReceiveMode receiveMode = UdpReceiveMode::Blocking;
    int bufferBytes = 2 * 1024 * 1024;
    std::chrono::milliseconds receiveTimeout{50};
};

class UdpEndpoint {
public:
    explicit UdpEndpoint(const UdpEndpointConfig& config);
    ~UdpEndpoint();
    UdpEndpoint(const UdpEndpoint&) = delete;
    UdpEndpoint& operator=(const UdpEndpoint&) = delete;

    bool ipv6() const;
    std::uint16_t localPort() const;
    bool setPeer(const UdpPeer& peer);
    bool supportsSegmentation() const;
    // Send returns zero or a native error code. Read returns bytes, zero for a
    // rejected source, or a negative error code. The caller owns the storage.
    int send(std::span<const std::byte> packet) const;
    int sendSegments(std::span<const std::byte> data, std::size_t segmentBytes) const;
    int read(std::span<std::byte> packet, TransportTime& at) const;
    bool hasPendingDatagram() const;

    // Event-driven endpoints have a single reader. Other threads may wake it.
    // Returns false on timeout, true on socket activity or an explicit wake.
    bool waitUntil(TransportTime deadline) const;
    void wake() const;

private:
    struct Impl;
    const std::unique_ptr<Impl> impl_;
};
}
