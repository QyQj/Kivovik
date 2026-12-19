module kivovik.audio_transport:recovery_group;

import std;
import kivovik.audio;
import kivovik.transport;

namespace kivovik::audio {
// Keep even a late data shard until the last deadline of this 20 ms group.
struct RecoveryGroup {
    std::uint64_t first = std::numeric_limits<std::uint64_t>::max();
    unsigned parity{};
    std::array<Packet, 6> shards{};
    std::array<bool, 6> received{};
    bool repaired{};

    bool add(std::uint64_t base, const stream::OpenedPacket& packet)
    {
        const auto& h = packet.header;
        if (base != first) {
            first = base;
            parity = h.fecM;
            received.fill(false);
            repaired = false;
        }
        const auto index = h.shardIndex;
        if (h.fecM != parity || received[index]) return false;
        received[index] = true;
        std::ranges::copy(packet.payload, shards[index].bytes.begin());
        return true;
    }

    std::optional<Packet> read(unsigned index, Profile format, const stream::RsFecCodec& rs)
    {
        if (!received[index] && !repaired) {
            if (!parity) return {};
            const auto n = format.data + parity;
            const auto present = std::span(received).first(n);
            if (std::ranges::count(present, true) < format.data) return {};
            std::array<std::span<std::byte>, 6> spans;
            for (unsigned i = 0; i < n; ++i) spans[i] = std::span(shards[i].bytes).first(format.bytes);
            repaired = rs.reconstruct(format.data, parity, std::span(spans).first(n), present);
            if (!repaired) return {};
        }
        auto packet = shards[index];
        packet.firstSample = first + index * format.samples;
        packet.size = format.bytes;
        return packet;
    }
};
}
