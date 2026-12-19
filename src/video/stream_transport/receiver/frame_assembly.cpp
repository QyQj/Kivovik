module kivovik.stream_transport:assembly;

import kivovik.stream_transport;
import kivovik.transport;
import std;

namespace kivovik::stream {
class FrameAssembly {
public:
    explicit FrameAssembly(PacketHeader header, TransportTime now)
        : first(now), last(now), missing(header.dataShards), shape(header), data(header.dataShards) {}

    static bool valid(PacketHeader h, std::size_t size, std::uint32_t maxFrame, bool ipv6)
    {
        if (!h.frameId || !h.dataShards || h.shardStride < shardStrideForMtu(minSafeMtu, ipv6)
            || h.shardStride > shardStrideForMtu(maxProbeMtu, ipv6) || !size || size > h.shardStride
            || (h.dataShards - 1u) * h.shardStride >= maxFrame + frameHeaderBytes)
            return false;
        if (h.type == PacketType::Fec)
            return size == h.shardStride && fecParityOrdinal(h.shardIndex) < h.fecM
                && groupDataShards(h.fecK, h.dataShards, fecGroupIndex(h.shardIndex));
        return h.shardIndex < h.dataShards && (h.shardIndex + 1 == h.dataShards || size == h.shardStride);
    }

    unsigned insert(const OpenedPacket& packet, TransportTime now)
    {
        const auto h = packet.header;
        if (h.dataShards != shape.dataShards || h.shardStride != shape.shardStride
            || h.fecK != shape.fecK || h.fecM != shape.fecM || ((h.flags ^ shape.flags) & keyframeFlag))
            return 0;

        const bool fec = h.type == PacketType::Fec;
        const auto group = fec ? fecGroupIndex(h.shardIndex) : static_cast<std::uint16_t>(h.shardIndex / h.fecK);
        if (fec && std::ranges::all_of(std::span(data).subspan(group * shape.fecK,
                groupDataShards(shape.fecK, shape.dataShards, group)), [](const auto& shard) { return !shard.empty(); }))
            return 0;
        auto& slot = fec ? parity[h.shardIndex] : data[h.shardIndex];
        if (!slot.empty()) return 0;
        slot.assign(packet.payload.begin(), packet.payload.end());
        last = now;
        if (!fec) {
            --missing;
            receivedBytes += packet.payload.size();
            highestData = std::max(highestData, int(h.shardIndex));
        }
        const auto repaired = shape.fecM && missing ? reconstruct(group) : 0;
        if (!missing) completedAt = now;
        return repaired;
    }

    std::optional<TransportFrame> take(std::uint32_t maxFrame)
    {
        if (missing) return std::nullopt;
        const auto header = readFrameHeader(data.front());
        if (!header || header->payloadBytes > maxFrame) return std::nullopt;
        const auto total = frameHeaderBytes + header->payloadBytes;
        const auto tailBytes = total - std::size_t(shape.dataShards - 1) * shape.shardStride;
        if (total < frameHeaderBytes || (shape.dataShards == 1 && tailBytes < frameHeaderBytes)
            || !tailBytes || tailBytes > shape.shardStride || data.back().size() < tailBytes
            || (data.back().size() != tailBytes && !tailRepaired))
            return std::nullopt;
        TransportFrame frame{shape.frameId, *header, {}, first, completedAt};
        if ((frame.isIdr() && frame.isLtrRecovery()) || keyframe() != frame.isRecovery()
            || (frame.isRecovery() && !header->payloadBytes))
            return std::nullopt;
        if (shape.type == PacketType::Data) frame.firstSendUs = shape.sendTsUs;
        frame.bytes.reserve(header->payloadBytes);
        for (auto i = 0u; i < data.size(); ++i) {
            const auto prefix = i ? 0 : frameHeaderBytes;
            const auto size = i + 1 == data.size() ? tailBytes : shape.shardStride;
            const auto shard = std::span(data[i]).subspan(prefix, size - prefix);
            frame.bytes.insert(frame.bytes.end(), shard.begin(), shard.end());
        }
        return frame;
    }

    bool keyframe() const { return (shape.flags & keyframeFlag) != 0; }
    std::uint16_t dataShards() const { return shape.dataShards; }

    std::chrono::microseconds shardPace() const
    {
        const unsigned received = shape.dataShards > missing ? shape.dataShards - missing : 0;
        if (received < 2 || last <= first) return {};
        const auto avg = std::chrono::duration_cast<std::chrono::microseconds>(last - first) / (received - 1);
        return std::min(avg, std::chrono::microseconds(150'000));
    }

    std::uint64_t progress() const
    {
        const auto header = readFrameHeader(data.front());
        const auto total = header ? std::min<std::uint64_t>(header->payloadBytes + std::uint64_t(frameHeaderBytes),
                           std::uint64_t(shape.dataShards) * shape.shardStride) : std::uint64_t(shape.dataShards) * shape.shardStride;
        return (total << 32) | std::min(receivedBytes, total);
    }

    std::vector<std::uint16_t> missingIndices(bool includeTail) const
    {
        std::vector<std::uint16_t> result;
        const auto limit = includeTail ? int(shape.dataShards) : highestData;
        for (int i = 0; i < limit && result.size() < 17; ++i)
            if (data[i].empty()) result.push_back(static_cast<std::uint16_t>(i));
        return result;
    }

    TransportTime first, last;
    unsigned missing;
    unsigned nackRounds = 0;
    TransportTime lastNack{};

private:
    unsigned reconstruct(std::uint16_t group)
    {
        const auto k = groupDataShards(shape.fecK, shape.dataShards, group);
        const auto start = group * shape.fecK;
        unsigned available = 0;
        std::array<bool, 31> present{};
        std::array<std::span<std::byte>, 31> shards;
        for (auto i = 0u; i < k; ++i) {
            present[i] = !data[start + i].empty();
            available += present[i];
        }
        const auto repaired = k - available;
        if (!repaired) {
            clearParity(group);
            return 0;
        }
        for (std::uint8_t i = 0; i < shape.fecM; ++i) {
            present[k + i] = parity.contains(*fecShardIndex(group, i));
            available += present[k + i];
        }
        if (available < k) return 0;
        const auto tailSize = data.back().size();
        const bool padTail = start + k == shape.dataShards && tailSize && tailSize != shape.shardStride;
        std::array<std::vector<std::byte>, 15> absentParity;
        for (auto i = 0u; i < k; ++i) {
            auto& shard = data[start + i];
            if (!present[i] && start + i + 1 == shape.dataShards) tailRepaired = true;
            shard.resize(shape.shardStride);
            shards[i] = shard;
        }
        const auto count = recover(group, k, shards, present, absentParity, repaired);
        if (padTail) data.back().resize(tailSize);
        clearParity(group);
        return count;
    }

    void clearParity(std::uint16_t group)
    {
        for (std::uint8_t i = 0; i < shape.fecM; ++i)
            parity.erase(*fecShardIndex(group, i));
    }

    unsigned recover(std::uint16_t group, unsigned k, std::array<std::span<std::byte>, 31>& shards,
                     const std::array<bool, 31>& present,
                     std::array<std::vector<std::byte>, 15>& absentParity, unsigned repaired)
    {
        for (std::uint8_t i = 0; i < shape.fecM; ++i) {
            auto& shard = present[k + i] ? parity.at(*fecShardIndex(group, i)) : absentParity[i];
            shard.resize(shape.shardStride);
            shards[k + i] = shard;
        }
        if (!codec.reconstruct(k, shape.fecM, std::span(shards).first(k + shape.fecM),
                               std::span(present).first(k + shape.fecM)))
            throw std::runtime_error("Could not reconstruct video parity");
        missing -= repaired;
        receivedBytes += repaired * shape.shardStride;
        return repaired;
    }

    PacketHeader shape;
    RsFecCodec codec;
    std::vector<std::vector<std::byte>> data;
    std::unordered_map<std::uint16_t, std::vector<std::byte>> parity;
    std::uint64_t receivedBytes = 0;
    int highestData = -1;
    bool tailRepaired = false;
    TransportTime completedAt{};
};
}
