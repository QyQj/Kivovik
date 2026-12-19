module kivovik.audio_transport;

import :playout;
import kivovik.audio;
import kivovik.transport;
import std;

namespace kivovik::audio {
using namespace std::chrono_literals;
using namespace kivovik::stream;

namespace {
constexpr std::byte hello{1}, ready{2}, confirm{3};
constexpr auto timeout = 1500ms;

bool isSignal(const OpenedPacket& packet, std::byte code)
{
    const auto& h = packet.header;
    return h.type == PacketType::Feedback && h.flags == encryptedFlag && h.fecK == 1 && !h.fecM
        && !h.shardStride && !h.shardIndex && !h.dataShards && !h.frameId
        && packet.payload.size() == 1 && packet.payload.front() == code;
}
}

struct Channel::Impl {
    UdpEndpoint endpoint;
    std::optional<PacketProtection> protection;
    std::atomic<LinkState> state{LinkState::opening};
    std::mutex captureMutex;
    std::array<Frame, groupFrames> captureQueue;
    std::size_t head{}, queued{};
    std::optional<Playout> playout;
    std::stop_source stop;
    std::jthread network;
    std::jthread device;

    explicit Impl(std::string address)
        : endpoint({std::move(address), UdpReceiveMode::EventDriven, 64 * 1024}) {}

    ~Impl()
    {
        stop.request_stop();
        endpoint.wake();
        if (network.joinable()) network.join(); // Only the network thread creates the device worker.
        if (device.joinable()) device.join();
    }

    void fail(LinkState reason)
    {
        if (stop.request_stop()) state = reason;
        endpoint.wake();
    }

    void openDevice(bool sender, Devices devices)
    {
        if (!sender) playout.emplace();
        device = std::jthread([this, sender, devices = std::move(devices)] {
            const auto token = stop.get_token();
            if (token.stop_requested()) return;
            try {
                if (sender) {
                    devices.capture(token, [&](const Frame& frame) {
                        if (token.stop_requested()) return;
                        {
                            std::lock_guard lock(captureMutex);
                            if (queued == captureQueue.size()) {
                                // Do not send stale PCM after a local stall.
                                head = (head + 1) % captureQueue.size();
                                --queued;
                            }
                            captureQueue[(head + queued++) % captureQueue.size()] = frame;
                        }
                        endpoint.wake();
                    });
                } else {
                    devices.render(token, [&](Frame& frame) {
                        if (token.stop_requested()) return false;
                        playout->take(frame);
                        return true;
                    });
                }
                if (!token.stop_requested()) fail(LinkState::deviceError);
            } catch (const std::exception&) {
                fail(LinkState::deviceError);
            }
        });
    }

    void send(PacketHeader header, std::span<const std::byte> bytes)
    {
        std::array<std::byte, packetOverheadBytes + packetBytes> datagram;
        header.flags = encryptedFlag;
        header.sendTsUs = timestampUs(TransportClock::now());
        const auto size = protection->seal(header, bytes, datagram);
        if (!size || endpoint.send(std::span(datagram).first(size)))
            throw std::runtime_error("Audio UDP send failed");
    }

    void signal(std::byte code)
    {
        send({.type = PacketType::Feedback}, {&code, 1});
    }

    void sendCaptured(Encoder& encoder)
    {
        for (unsigned n = 0; n < groupFrames && !stop.stop_requested(); ++n) {
            Frame frame;
            {
                std::lock_guard lock(captureMutex);
                if (!queued) return;
                frame = captureQueue[head];
                head = (head + 1) % captureQueue.size();
                --queued;
            }
            const auto packet = encoder.encode(frame);
            const auto index = (packet.firstSample / samplesPerChannel) % groupFrames;
            send({.fecK = groupFrames, .shardStride = packetBytes,
                  .frameId = static_cast<std::uint32_t>(packet.firstSample - index * samplesPerChannel),
                  .shardIndex = static_cast<std::uint16_t>(index), .dataShards = groupFrames}, packet.bytes);
        }
    }

    void run(bool sender, Devices devices)
    {
        std::optional<Encoder> encoder;
        std::array<std::byte, maxIpv4UdpBytes> datagram;
        std::array<std::byte, packetBytes> payload;
        auto expires = TransportClock::now() + timeout;
        auto nextSignal = TransportTime::min();
        bool answered = false;
        bool connected = false;
        while (!stop.stop_requested()) {
            const auto now = TransportClock::now();
            if (now >= expires) {
                fail(LinkState::timeout);
                return;
            }
            if (!sender && now >= nextSignal) {
                signal(connected ? confirm : hello);
                nextSignal = now + (connected ? 250ms : 50ms);
            }
            if (encoder) sendCaptured(*encoder);
            // A capture wake can coincide with resetting the socket event.
            // Bound the wait as well as the number of datagrams per iteration.
            const auto until = sender ? std::min(expires, now + 5ms) : std::min(expires, nextSignal);
            if (!endpoint.waitUntil(until)) continue;
            for (unsigned i = 0; i < 32 && !stop.stop_requested(); ++i) {
                TransportTime at;
                const auto size = endpoint.read(datagram, at);
                if (size < 0) break;
                if (size != packetOverheadBytes + 1 && size != packetOverheadBytes + packetBytes) continue;
                const auto packet = protection->open(std::span(datagram).first(size), payload);
                if (!packet || packet->header.flags != encryptedFlag) continue;
                if (sender && !connected && isSignal(*packet, hello)) {
                    signal(ready);
                    answered = true;
                } else if (sender && answered && isSignal(*packet, confirm)) {
                    if (!connected) {
                        encoder.emplace();
                        connected = true;
                        state = LinkState::active;
                        openDevice(true, std::move(devices));
                    }
                    expires = at + timeout;
                } else if (!sender && !connected && isSignal(*packet, ready)) {
                    connected = true;
                    signal(confirm);
                    nextSignal = at + 100ms;
                    openDevice(false, std::move(devices));
                } else if (!sender && connected && playout->insert(*packet)) {
                    auto opening = LinkState::opening;
                    state.compare_exchange_strong(opening, LinkState::active);
                    expires = at + timeout;
                }
            }
        }
    }
};

Channel::Channel(std::string address) : impl_(std::make_unique<Impl>(std::move(address))) {}
Channel::~Channel() = default;
std::uint16_t Channel::port() const { return impl_->endpoint.localPort(); }
bool Channel::ipv6() const { return impl_->endpoint.ipv6(); }
LinkState Channel::state() const { return impl_->state.load(); }

void Channel::start(bool sender, const UdpPeer& peer, std::span<const std::byte> secret, Devices devices)
{
    auto& s = *impl_;
    if (s.protection || secret.size() != 64 || !s.endpoint.setPeer(peer))
        throw std::runtime_error("Cannot start audio channel");
    const auto keys = deriveSessionKeys(secret);
    s.protection.emplace(sender ? keys.audioH2C : keys.audioC2H, sender ? keys.audioC2H : keys.audioH2C);
    s.network = std::jthread([&s, sender, devices = std::move(devices)]() mutable {
        try {
            s.run(sender, std::move(devices));
        } catch (const std::exception&) {
            s.fail(LinkState::networkError);
        }
    });
}
}
