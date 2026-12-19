module kivovik.audio_transport:packetizer;

import std;
import kivovik.audio;
import kivovik.transport;

namespace kivovik::audio {
class Packetizer {
    Profile format_;
    Encoder encoder_;
    stream::RsFecCodec rs_;
    std::optional<Frame> first_;
    std::array<Packet, 4> data_;
    std::uint64_t next_{};
    std::uint8_t parity_{};

public:
    explicit Packetizer(Quality quality) : format_(profile(quality)), encoder_(quality) {}

    unsigned delaySamples() const { return encoder_.delaySamples(); }

    // The device always supplies 5 ms slices. A local gap invalidates both the
    // unfinished codec input and the FEC group, so the caller opens a new epoch.
    bool push(const Frame& frame, unsigned requested, auto&& send)
    {
        if (frame.firstSample != next_ || requested > format_.maxParity) return false;
        next_ += samplesPerChannel;
        const auto offset = unsigned(frame.firstSample % groupSamples);
        if (!offset) parity_ = static_cast<std::uint8_t>(requested);
        if (format_.samples == 2 * samplesPerChannel && !first_) {
            first_ = frame;
            return true;
        }
        const auto i = offset / format_.samples;
        data_[i] = first_ ? encoder_.encode(*first_, &frame) : encoder_.encode(frame);
        first_.reset();
        stream::PacketHeader header{.flags = stream::encryptedFlag, .fecK = std::uint8_t(format_.data),
            .fecM = parity_, .shardStride = std::uint16_t(format_.bytes),
            .frameId = std::uint32_t(frame.firstSample - offset), .shardIndex = std::uint16_t(i),
            .dataShards = std::uint16_t(format_.data)};
        send(header, data_[i].payload());
        if (!parity_ || i + 1 < format_.data) return true;

        std::array<std::span<const std::byte>, 4> originals;
        std::array<Packet, 2> checks;
        std::array<std::span<std::byte>, 2> outputs;
        for (unsigned j = 0; j < format_.data; ++j) originals[j] = data_[j].payload();
        for (unsigned j = 0; j < parity_; ++j) outputs[j] = std::span(checks[j].bytes).first(format_.bytes);
        if (!rs_.encode(std::span(originals).first(format_.data), std::span(outputs).first(parity_)))
            throw std::runtime_error("Audio RS encoding failed");
        header.type = stream::PacketType::Fec;
        for (unsigned j = 0; j < parity_; ++j) {
            header.shardIndex = std::uint16_t(format_.data + j);
            send(header, outputs[j]);
        }
        return true;
    }
};
}
