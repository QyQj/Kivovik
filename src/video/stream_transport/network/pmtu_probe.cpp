module kivovik.stream_transport;

import kivovik.transport;
import std;

namespace kivovik::stream {
namespace {
using namespace std::chrono_literals;
constexpr std::array<std::uint16_t, 4> sizes{minSafeMtu, 1280, 1360, maxProbeMtu};
constexpr int maxAttempts = 3;

std::size_t sealProbe(PacketProtection& protection, PmtuPayload probe, bool ipv6,
                      std::span<std::byte> packet)
{
    const auto stride = shardStrideForMtu(probe.probedMtu, ipv6);
    if (packet.size() < stride + packetOverheadBytes) return 0;
    auto payload = packet.subspan(packetHeaderBytes, stride);
    // The ACK codec writes the same six bytes without IPv4 probe padding.
    const auto type = ipv6 ? PacketType::PmtuAck : PacketType::PmtuProbe;
    const auto written = writePmtu(type, probe, payload);
    if (written == 0) return 0;
    std::ranges::fill(payload.subspan(written), std::byte{});
    return protection.seal({.type = PacketType::PmtuProbe}, payload, packet);
}

std::optional<PmtuPayload> readProbe(std::span<const std::byte> payload, bool ipv6)
{
    if (!ipv6) return readPmtu(PacketType::PmtuProbe, payload);
    constexpr std::size_t fieldsBytes = sizeof(std::uint32_t) + sizeof(std::uint16_t);
    if (payload.size() < fieldsBytes) return std::nullopt;
    const auto probe = readPmtu(PacketType::PmtuAck, payload.first(fieldsBytes));
    if (!probe || payload.size() != shardStrideForMtu(probe->probedMtu, true)
        || !std::ranges::all_of(payload.subspan(fieldsBytes), [](auto value) { return value == std::byte{}; }))
        return std::nullopt;
    return probe;
}

std::uint16_t nextMtu(std::uint16_t mtu)
{
    return *std::ranges::upper_bound(sizes, mtu);
}
}

PmtuProber::PmtuProber(PmtuRole role, bool ipv6, PacketProtection& protection)
    : role_(role), ipv6_(ipv6), protection_(protection)
{
}

void PmtuProber::lock(TimePoint now)
{
    state_ = PmtuState::Locked;
    awaitingAck_ = false;
    attempts_ = 0;
    nextAction_ = now + 60s;
}

std::size_t PmtuProber::poll(TimePoint now, std::chrono::milliseconds rtt, std::span<std::byte> packet)
{
    if (nextAction_ && now < *nextAction_) return 0;
    if (state_ == PmtuState::Handshaking && role_ == PmtuRole::Host) return 0;
    if (state_ == PmtuState::Locked) {
        if (currentMtu_ == maxProbeMtu) return 0;
        candidateMtu_ = nextMtu(currentMtu_);
        state_ = PmtuState::Probing;
    }
    if (state_ == PmtuState::Probing && attempts_ == maxAttempts) {
        lock(now);
        return 0;
    }

    const auto id = awaitingAck_ ? probeId_ : probeId_ + 1;
    const auto size = sealProbe(protection_, {id, candidateMtu_}, ipv6_, packet);
    if (size == 0) return 0;
    probeId_ = id;
    awaitingAck_ = true;
    if (state_ == PmtuState::Handshaking) {
        nextAction_ = now + 100ms;
    } else {
        ++attempts_;
        nextAction_ = now + std::max(250ms, 3 * std::clamp(rtt, 0ms, 20'000ms));
    }
    return size;
}

std::size_t PmtuProber::onDatagram(TimePoint now, std::span<const std::byte> packet, std::span<std::byte> reply)
{
    if (packet.size() > maxProbeMtu) return 0;
    std::array<std::byte, maxProbeMtu> payload;
    const auto opened = protection_.open(packet, payload);
    if (!opened) return 0;

    if (opened->header.type == PacketType::PmtuProbe) {
        const auto probe = readProbe(opened->payload, ipv6_);
        if (!probe || !std::ranges::binary_search(sizes, probe->probedMtu)) return 0;
        if (!videoReady() && (role_ != PmtuRole::Host || probe->probedMtu != minSafeMtu)) return 0;
        std::array<std::byte, 6> ackPayload;
        const auto written = writePmtu(PacketType::PmtuAck, *probe, ackPayload);
        const auto size = protection_.seal({.type = PacketType::PmtuAck},
                                          std::span(ackPayload).first(written), reply);
        if (size > 0 && !videoReady()) {
            state_ = PmtuState::Probing;
            candidateMtu_ = nextMtu(currentMtu_);
        }
        return size;
    }

    const auto ack = readPmtu(opened->header.type, opened->payload);
    if (opened->header.type != PacketType::PmtuAck || !ack || !awaitingAck_
        || ack->probeId != probeId_ || ack->probedMtu != candidateMtu_)
        return 0;

    currentMtu_ = candidateMtu_;
    if (currentMtu_ == maxProbeMtu) {
        lock(now);
    } else {
        awaitingAck_ = false;
        attempts_ = 0;
        candidateMtu_ = nextMtu(currentMtu_);
        state_ = PmtuState::Probing;
        nextAction_.reset();
    }
    return 0;
}

void PmtuProber::onProbeTooBig(TimePoint now)
{
    if (state_ == PmtuState::Probing && awaitingAck_) lock(now);
}

void PmtuProber::onSendTooBig(TimePoint now)
{
    currentMtu_ = minSafeMtu;
    candidateMtu_ = minSafeMtu;
    recoveryNeeded_ = true;
    if (videoReady()) lock(now);
}
}
