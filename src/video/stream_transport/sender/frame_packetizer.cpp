module kivovik.stream_transport:packetizer;

import kivovik.transport;
import kivovik.stream_transport;
import :sent_ring;
import std;

namespace kivovik::stream {
class FramePacketizer {
public:
    FramePacketizer(TransportFrame frame, std::uint16_t stride, int k, int m)
        : frame(std::move(frame)), shape{.flags = this->frame.isRecovery() ? keyframeFlag : std::uint8_t{},
              .fecK = static_cast<std::uint8_t>(k), .fecM = static_cast<std::uint8_t>(m),
              .shardStride = stride, .frameId = this->frame.frameId,
              .dataShards = static_cast<std::uint16_t>((size() + stride - 1) / stride)}
    {
        this->frame.header.payloadBytes = static_cast<std::uint32_t>(this->frame.bytes.size());
        writeFrameHeader(this->frame.header, header);
    }

    bool done() const { return nextData == shape.dataShards && nextParity == parity.size(); }
    std::size_t size() const { return frameHeaderBytes + frame.bytes.size(); }

    MediaShard take()
    {
        auto packet = shape;
        if (nextParity < parity.size()) {
            packet.type = PacketType::Fec;
            packet.shardIndex = *fecShardIndex(nextDataGroup - 1, static_cast<std::uint8_t>(nextParity));
            return {packet, std::move(parity[nextParity++])};
        }
        packet.shardIndex = nextData;
        const auto offset = std::size_t(nextData++) * shape.shardStride;
        const auto prefix = offset ? 0 : frameHeaderBytes;
        const auto length = std::min<std::size_t>(size() - offset, shape.shardStride);
        std::vector<std::byte> bytes(length);
        if (prefix) std::ranges::copy(header, bytes.begin());
        const auto start = offset ? offset - frameHeaderBytes : 0;
        std::ranges::copy(std::span(frame.bytes).subspan(start, length - prefix), bytes.begin() + prefix);
        if (shape.fecM) {
            group.push_back(bytes);
            group.back().resize(shape.shardStride);
            if (group.size() == groupDataShards(shape.fecK, shape.dataShards, nextDataGroup)) encodeGroup();
        }
        return {packet, std::move(bytes)};
    }

private:
    void encodeGroup()
    {
        parity.assign(shape.fecM, std::vector<std::byte>(shape.shardStride));
        std::array<std::span<const std::byte>, 16> input;
        std::array<std::span<std::byte>, 15> output;
        std::ranges::copy(group, input.begin());
        std::ranges::copy(parity, output.begin());
        if (!codec.encode(std::span(input).first(group.size()), std::span(output).first(parity.size())))
            throw std::runtime_error("Unable to encode video parity");
        group.clear();
        nextParity = 0;
        ++nextDataGroup;
    }

    TransportFrame frame;
    PacketHeader shape;
    RsFecCodec codec;
    std::array<std::byte, frameHeaderBytes> header{};
    std::vector<std::vector<std::byte>> group, parity;
    std::size_t nextParity = 0;
    std::uint16_t nextData = 0, nextDataGroup = 0;
};
}
