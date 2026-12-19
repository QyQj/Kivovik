module;
#include <winsock2.h>

module kivovik.stream_transport:batch_writer;

import kivovik.transport;
import kivovik.stream_transport;
import std;

namespace kivovik::stream {
class GsoBatchWriter {
public:
    static constexpr std::size_t maxPackets = 10;

    explicit GsoBatchWriter(UdpEndpoint& endpoint)
        : udp(endpoint), enabled(udp.supportsSegmentation()) {}

    void begin(std::size_t segment)
    {
        segmentBytes = segment;
        count = used = 0;
    }

    std::span<std::byte> nextBuffer() { return std::span(slab).subspan(used, maxProbeMtu); }

    // The caller flushes immediately when the last segment is short.
    bool append(std::size_t bytes)
    {
        lengths[count++] = bytes;
        used += bytes;
        return bytes != segmentBytes || count == maxPackets;
    }

    int flush()
    {
        if (count == 0) return 0;
        if (enabled && count > 1) {
            const auto error = sendSegments.load()(udp, std::span(slab).first(used), segmentBytes);
            if (!error) {
                ++batches;
                segments += count;
                if (lengths[count - 1] < segmentBytes) ++shortTailBatches;
                return 0;
            }
            if (error != WSAEINVAL && error != WSAENOPROTOOPT && error != WSAEOPNOTSUPP)
                return error;
            enabled = false;
            ++fallbacks;
        }
        std::size_t offset = 0;
        for (auto size : std::span(lengths).first(count)) {
            const auto error = udp.send(std::span(slab).subspan(offset, size));
            if (error) return error;
            offset += size;
        }
        return 0;
    }

private:
    UdpEndpoint& udp;

public:
    std::atomic<bool> enabled;
    std::atomic<std::uint64_t> batches{}, segments{}, shortTailBatches{}, fallbacks{};

private:
    friend struct TransportTestAccess;
    using SendSegments = int (*)(const UdpEndpoint&, std::span<const std::byte>, std::size_t);
    std::atomic<SendSegments> sendSegments{[](const UdpEndpoint& endpoint, std::span<const std::byte> bytes,
                                             std::size_t segment) {
        return endpoint.sendSegments(bytes, segment);
    }};
    std::array<std::byte, maxProbeMtu * maxPackets> slab{};
    std::array<std::size_t, maxPackets> lengths{};
    std::size_t count = 0, used = 0, segmentBytes = 0;
};
}
