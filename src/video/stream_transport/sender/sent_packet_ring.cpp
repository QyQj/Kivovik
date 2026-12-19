module kivovik.stream_transport:sent_ring;

import kivovik.transport;
import kivovik.stream_transport;
import std;

namespace kivovik::stream {
struct MediaShard {
    PacketHeader header;
    std::vector<std::byte> payload;
};

class SentPacketRing {
public:
    void add(const MediaShard& shard)
    {
        const auto slot = next++ % entries.size();
        const auto previous = key(entries[slot].header.frameId, entries[slot].header.shardIndex);
        if (const auto old = index.find(previous); old != index.end() && old->second == slot)
            index.erase(old);
        entries[slot] = shard;
        index[key(shard.header.frameId, shard.header.shardIndex)] = slot;
    }

    const MediaShard* find(std::uint32_t frame, std::uint16_t shard) const
    {
        const auto it = index.find(key(frame, shard));
        return it == index.end() ? nullptr : &entries[it->second];
    }

private:
    static std::uint64_t key(std::uint32_t frame, std::uint16_t shard)
    {
        return (std::uint64_t{frame} << 16) | shard;
    }

    std::array<MediaShard, 8192> entries{};
    std::unordered_map<std::uint64_t, std::size_t> index;
    std::size_t next = 0;
};
}
