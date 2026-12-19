#include <winsock2.h>
#include <ws2tcpip.h>

import std;
import kivovik.transport;
import kivovik.stream_transport;
import kivovik.tests;

namespace kivovik::tests {
namespace {
using namespace kivovik::stream;
using Bytes = std::vector<std::byte>;
using Buffers = std::vector<std::span<std::byte>>;
using Packet = std::array<std::byte, maxProbeMtu>;
constexpr auto backends = std::array{FecBackend::Scalar, FecBackend::Ssse3, FecBackend::Avx2};

void checkFecGroup(std::size_t k, std::size_t m, std::size_t stride)
{
    // Start one byte into each allocation to exercise unaligned loads and stores.
    const auto count = k + m;
    std::vector<Bytes> originals(count, Bytes(stride + 1));
    Buffers shards;
    for (auto& buffer : originals) shards.emplace_back(std::span(buffer).subspan(1));
    std::mt19937 random(123);
    for (auto shard : std::span(shards).first(k)) {
        for (auto& value : shard) value = static_cast<std::byte>(random() & 255);
    }
    std::ranges::fill(shards[k - 1].last(stride / 3), std::byte{});
    std::vector<std::span<const std::byte>> data(shards.begin(), shards.begin() + k);
    const RsFecCodec scalar(FecBackend::Scalar);
    require(scalar.encode(data, std::span(shards).subspan(k)), "Scalar FEC encode");

    for (auto backend : backends) {
        if (!RsFecCodec::supports(backend)) continue;
        const RsFecCodec codec(backend);
        std::vector<Bytes> outputs(m, Bytes(stride + 1));
        Buffers parity;
        for (auto& output : outputs) parity.emplace_back(std::span(output).subspan(1));
        require(codec.encode(data, parity), "FEC encode on selected backend");
        require(std::equal(outputs.begin(), outputs.end(), originals.begin() + k), "FEC parity bit-for-bit");

        const auto recover = [&](std::uint32_t missing) {
            auto restored = originals;
            Buffers views;
            std::array<bool, 31> present{};
            for (std::size_t i = 0; i < count; ++i) {
                const auto view = std::span(restored[i]).subspan(1);
                views.push_back(view);
                present[i] = (missing & (1u << i)) == 0;
                if (!present[i]) std::ranges::fill(view, std::byte{0x5a});
            }
            require(codec.reconstruct(k, m, views, std::span(present).first(count)), "FEC reconstruct");
            require(std::equal(restored.begin(), restored.begin() + k, originals.begin()), "FEC source bytes");
        };
        if (count <= 16) {
            for (std::uint32_t missing = 1; missing < (1u << count); ++missing) {
                if (static_cast<std::size_t>(std::popcount(missing)) <= m) recover(missing);
            }
        } else {
            // K=16/M=15 with only one data row and every parity row available.
            for (std::size_t i = 0; i < k; ++i) recover(0xffffu ^ (1u << i));
        }
    }
}

void benchmarkFec()
{
    constexpr std::size_t stride = 1376;
    std::array<std::array<std::byte, stride>, 12> storage{};
    std::array<std::span<const std::byte>, 10> data{};
    std::array<std::span<std::byte>, 2> parity{storage[10], storage[11]};
    for (std::size_t i = 0; i < data.size(); ++i) {
        std::ranges::fill(storage[i], static_cast<std::byte>(i * 19));
        data[i] = storage[i];
    }
    const RsFecCodec codec;
    for (std::size_t m : {1u, 2u}) {
        auto out = std::span(parity).first(m);
        for (int i = 0; i < 1000; ++i) require(codec.encode(data, out), "Warm up FEC encoder");
        std::array<double, 300> samples{};
        for (auto& sample : samples) {
            constexpr int repetitions = 64;
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < repetitions; ++i) require(codec.encode(data, out), "Measure FEC encoder");
            const auto elapsed = std::chrono::steady_clock::now() - start;
            sample = std::chrono::duration<double, std::micro>(elapsed).count() / (repetitions * m);
        }
        std::ranges::sort(samples);
        std::cout << std::format("RS-FEC K=10 M={} stride=1376 per parity shard: P50={:.3f} us, P95={:.3f} us\n",
                                 m, samples[149], samples[284]);
    }
}

constexpr auto keys = [] {
    std::array<ChannelKeyMaterial, 2> material{};
    material[1].key[0] = std::byte{1};
    material[1].salt[0] = std::byte{2};
    return material;
}();

std::size_t exchangeProbe(PmtuProber& controller, PmtuProber& host, PmtuProber::TimePoint now, bool ipv6)
{
    Packet probe, ack;
    const auto sent = controller.poll(now, 10ms, probe);
    require(sent > 0, "Generate PMTU probe");
    const auto returned = host.onDatagram(now, std::span(probe).first(sent), ack);
    require(returned == packetOverheadBytes + 6, "Host sends authenticated PMTU ACK");
    controller.onDatagram(now, std::span(ack).first(returned), {});
    return sent + (ipv6 ? 48 : 28);
}

void checkPmtu(bool ipv6, bool tunnel, bool silentDrop)
{
    PacketProtection c(keys[0], keys[1]), h(keys[1], keys[0]);
    PmtuProber controller(PmtuRole::Controller, ipv6, c), host(PmtuRole::Host, ipv6, h);
    PmtuProber::TimePoint now{};
    Packet probe, ack;
    const auto ipUdpOverhead = ipv6 ? 48u : 28u;
    require(host.poll(now, 10ms, probe) == 0 && !host.videoReady(), "Host waits for initial probe");
    const auto sent = controller.poll(now, 10ms, probe);
    require(sent + ipUdpOverhead == 1200 && !controller.videoReady(), "1200 B initial path probe");
    probe[sent - 1] ^= std::byte{0x40};
    require(host.onDatagram(now, std::span(probe).first(sent), ack) == 0 && !host.videoReady(),
            "Forged probe must not open video");
    std::array<std::byte, 6> wrongAck{};
    require(writePmtu(PacketType::PmtuAck, {0, 1200}, wrongAck) == wrongAck.size(), "Encode mismatched ACK");
    const auto wrongSize = h.seal({.type = PacketType::PmtuAck}, wrongAck, ack);
    require(wrongSize == 42, "Authenticate mismatched ACK");
    controller.onDatagram(now, std::span(ack).first(wrongSize), {});
    require(!controller.videoReady(), "Ignore an authenticated ACK with a different probe ID");
    require(controller.poll(now + 99ms, 10ms, probe) == 0, "No early retransmission");
    now += 100ms;
    require(exchangeProbe(controller, host, now, ipv6) == 1200, "100 ms handshake retry");
    require(controller.videoReady() && host.videoReady() && controller.state() == PmtuState::Probing,
            "Handshake enables video at both endpoints");
    require(controller.shardStride() == (ipv6 ? 1116 : 1136), "Initial safe shard stride");
    require(exchangeProbe(controller, host, now, ipv6) == 1280 && controller.currentMtu() == 1280,
            "Raise MTU to 1280 B");
    require(exchangeProbe(controller, host, now, ipv6) == 1360 && controller.currentMtu() == 1360,
            "Raise MTU to 1360 B");

    if (tunnel) {
        require(controller.poll(now, 100ms, probe) + ipUdpOverhead == 1440, "Attempt 1440 B on tunnel");
        if (silentDrop) {
            for (int retry = 0; retry < 2; ++retry) {
                require(controller.poll(now + 299ms, 100ms, probe) == 0, "Wait three RTTs for probe ACK");
                now += 300ms;
                require(controller.poll(now, 100ms, probe) + ipUdpOverhead == 1440, "Retry silent 1440 B probe");
            }
            now += 300ms;
            require(controller.poll(now, 100ms, probe) == 0, "Stop after three attempts");
        } else {
            controller.onProbeTooBig(now);
        }
        require(controller.currentMtu() == 1360 && controller.shardStride() == 1296, "Keep confirmed tunnel MTU");
        require(controller.state() == PmtuState::Locked, "Lock after failed 1440 B probe");
        require(controller.poll(now + 59s, 10ms, probe) == 0, "Suppress probes after tunnel lock");
        now += 60s;
        require(controller.poll(now, 10ms, probe) + ipUdpOverhead == 1440, "Periodically recheck tunnel MTU");
    } else {
        require(exchangeProbe(controller, host, now, ipv6) == 1440 && controller.currentMtu() == 1440,
                "Raise LAN MTU to 1440 B");
        require(controller.shardStride() == (ipv6 ? 1356 : 1376), "LAN stride");
        require(controller.state() == PmtuState::Locked, "Lock at maximum MTU");
    }
    controller.onSendTooBig(now);
    require(controller.currentMtu() == 1200 && controller.shardStride() == (ipv6 ? 1116 : 1136)
            && controller.videoReady(), "Active session falls back to safe stride");
    require(controller.takeRecoveryNeeded() && !controller.takeRecoveryNeeded(), "Consume recovery request once");
    require(controller.poll(now + 59s, 10ms, probe) == 0, "Delay probe after media send failure");
    require(exchangeProbe(controller, host, now + 60s, ipv6) == 1280, "Restart discovery from safe MTU");
}

void checkEndpoint(const std::string& address)
{
    UdpEndpoint receiver({address, UdpReceiveMode::EventDriven});
    UdpEndpoint sender({address});
    UdpEndpoint other({address});
    const UdpPeer destination{address, receiver.localPort()};
    require(receiver.setPeer({address, sender.localPort()}) && sender.setPeer(destination) && other.setPeer(destination),
            "Connect independent UDP endpoints on loopback");
    require(!receiver.waitUntil(TransportClock::now() + 1ms), "Idle event-driven receive reaches its deadline");
    receiver.wake();
    require(receiver.waitUntil(TransportClock::now() + 1s), "Wake a reader without sending a datagram");

    std::array<std::byte, 80> payload{std::byte{42}}, received{};
    TransportTime at;
    require(!other.send(payload) && receiver.waitUntil(TransportClock::now() + 1s)
            && receiver.read(received, at) == 0, "Reject packets from another source port");
    const auto start = TransportClock::now();
    require(!sender.send(payload) && receiver.waitUntil(start + 1s) && receiver.hasPendingDatagram()
            && receiver.read(received, at) == static_cast<int>(payload.size())
            && received == payload && at >= start, "Receive a small datagram from the configured peer");
}

struct LoopbackSockets {
    SOCKET controller = INVALID_SOCKET;
    SOCKET host = INVALID_SOCKET;
    ~LoopbackSockets()
    {
        if (controller != INVALID_SOCKET) closesocket(controller);
        if (host != INVALID_SOCKET) closesocket(host);
        WSACleanup();
    }
};

sockaddr_in bindLoopback(SOCKET& socket)
{
    socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    require(socket != INVALID_SOCKET, "Create UDP test socket");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    require(bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0, "Bind 127.0.0.1");
    int length = sizeof(address);
    require(getsockname(socket, reinterpret_cast<sockaddr*>(&address), &length) == 0, "Read loopback port");
    const DWORD timeoutMs = 1000;
    require(setsockopt(socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs),
                       sizeof(timeoutMs)) == 0, "Bound UDP test receive time");
    return address;
}

void sendLoopback(SOCKET socket, const sockaddr_in& destination, const Packet& packet, std::size_t size)
{
    require(sendto(socket, reinterpret_cast<const char*>(packet.data()), static_cast<int>(size), 0,
                   reinterpret_cast<const sockaddr*>(&destination), sizeof(destination)) == static_cast<int>(size),
            "Send authenticated PMTU datagram over loopback");
}

void checkLoopback()
{
    WSADATA data{};
    require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Initialize Winsock");
    LoopbackSockets sockets;
    const auto source = bindLoopback(sockets.controller);
    const auto destination = bindLoopback(sockets.host);
    for (const auto socket : {sockets.controller, sockets.host}) {
        const auto options = configureUdpSocket(socket, false);
        require(options.connResetDisabled && options.dontFragment, "Set SIO_UDP_CONNRESET and IPv4 DF");
        DWORD df = 0, segmentSize = 0;
        int length = sizeof(df);
        require(getsockopt(socket, IPPROTO_IP, IP_DONTFRAGMENT, reinterpret_cast<char*>(&df), &length) == 0
                && df == 1, "Read back IPv4 dont-fragment");
        length = sizeof(segmentSize);
        const bool gsoReadable = getsockopt(socket, IPPROTO_UDP, UDP_SEND_MSG_SIZE,
                                           reinterpret_cast<char*>(&segmentSize), &length) == 0;
        require(gsoReadable == options.gsoAvailable, "Read back UDP GSO support");
    }
    const auto options = configureUdpSocket(sockets.controller, false);
    std::cout << "Winsock loopback: SIO_UDP_CONNRESET=FALSE, IP_DONTFRAGMENT=1, UDP_SEND_MSG_SIZE="
              << (options.gsoAvailable ? "supported" : "unavailable") << '\n';

    PacketProtection c(keys[0], keys[1]), h(keys[1], keys[0]);
    PmtuProber controller(PmtuRole::Controller, false, c), host(PmtuRole::Host, false, h);
    const auto now = std::chrono::steady_clock::now();
    Packet outgoing, incoming;
    const auto sent = controller.poll(now, 10ms, outgoing);
    require(sent == 1172, "Initial datagram is 1200 B including IPv4 and UDP");
    sendLoopback(sockets.controller, destination, outgoing, sent);
    const auto received = recv(sockets.host, reinterpret_cast<char*>(incoming.data()), incoming.size(), 0);
    require(received == static_cast<int>(sent), "Receive the full probe on loopback");
    const auto reply = host.onDatagram(now, std::span(incoming).first(received), outgoing);
    require(reply == 42 && host.videoReady(), "Authenticate loopback probe and reply");
    sendLoopback(sockets.host, source, outgoing, reply);
    const auto returned = recv(sockets.controller, reinterpret_cast<char*>(incoming.data()), incoming.size(), 0);
    require(returned == static_cast<int>(reply), "Receive loopback PMTU ACK");
    controller.onDatagram(now, std::span(incoming).first(returned), {});
    require(controller.videoReady() && controller.currentMtu() == minSafeMtu, "Loopback UDP handshake completes");
}
}

void checkV2FecPmtu()
{
    std::cout << "RS-FEC available backends: scalar"
              << (RsFecCodec::supports(FecBackend::Ssse3) ? ", SSSE3" : "")
              << (RsFecCodec::supports(FecBackend::Avx2) ? ", AVX2" : "") << '\n';
    for (std::size_t stride : {80u, 160u}) {
        checkFecGroup(2, 1, stride);
        checkFecGroup(4, 1, stride);
        checkFecGroup(4, 2, stride);
    }
    checkFecGroup(10, 1, 1376);
    checkFecGroup(10, 2, 1376);
    checkFecGroup(16, 15, 37);
    for (std::uint16_t k : {1, 3, 7}) {
        require(groupDataShards(10, 20 + k, 2) == k, "Nominal K yields actual tail data count");
        for (std::size_t m : {1u, 2u, 4u}) {
            for (std::size_t stride : {1376u, 1296u, 1136u, 37u}) checkFecGroup(k, m, stride);
        }
    }
    benchmarkFec();
    checkPmtu(false, false, false);
    checkPmtu(false, true, false);
    checkPmtu(false, true, true);
    checkPmtu(true, false, false);
    checkEndpoint("127.0.0.1");
    checkEndpoint("::1");
    checkLoopback();
    std::cout << "EjyStream v2 FEC and PLPMTUD checks passed.\n";
}
}
