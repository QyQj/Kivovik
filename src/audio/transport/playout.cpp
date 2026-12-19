module kivovik.audio_transport:playout;

import std;
import kivovik.audio;
import kivovik.transport;

namespace kivovik::audio {
inline constexpr unsigned groupFrames = 4;
inline constexpr unsigned groupSamples = samplesPerChannel * groupFrames;

// Network inserts by sample position. The render worker advances the
// cursor and touches the decoder. Never lock the queue while decoding.
class Playout {
    static constexpr unsigned window = 32;
    static constexpr unsigned prefill = 6; // 20 ms device buffer plus 10 ms reorder margin
    std::mutex mutex_;
    std::array<std::optional<Packet>, window> slots_;
    std::uint64_t next_{};
    std::uint64_t end_{};
    bool buffering_ = true;
    unsigned consecutiveLosses_{};
    Decoder decoder_;

public:
    bool insert(const stream::OpenedPacket& input)
    {
        const auto& h = input.header;
        if (h.type != stream::PacketType::Data || h.flags != stream::encryptedFlag
            || h.fecK != groupFrames || h.fecM || h.dataShards != groupFrames
            || h.shardIndex >= groupFrames || h.shardStride != packetBytes
            || input.payload.size() != packetBytes) return false;

        std::lock_guard lock(mutex_);
        const auto delta = stream::wrappedDifference(h.frameId + h.shardIndex * samplesPerChannel,
                                                      static_cast<std::uint32_t>(next_));
        if (delta < 0) return false;
        const auto position = next_ + delta;
        if (position % groupSamples != h.shardIndex * samplesPerChannel) return false;
        if (delta > standardFormat.sampleRate * 2) return false;
        if (buffering_ && next_ && end_ <= next_) {
            // The render worker exhausted PLC and is outputting silence. Seed
            // the new prebuffer from live data, skipping the rest of the gap.
            next_ = end_ = position;
        }
        if (position - next_ >= window * samplesPerChannel) return false;
        auto& slot = slots_[position / samplesPerChannel % window];
        if (slot) return false;
        auto& packet = slot.emplace();
        packet.firstSample = position;
        std::ranges::copy(input.payload, packet.bytes.begin());
        end_ = std::max(end_, position + samplesPerChannel);
        return true;
    }

    enum class Result { waiting, decoded, concealed };

    Result take(Frame& frame)
    {
        std::optional<Packet> current;
        std::uint64_t position;
        {
            std::lock_guard lock(mutex_);
            if (buffering_ && end_ < next_ + prefill * samplesPerChannel) {
                frame = {};
                return Result::waiting;
            }
            buffering_ = false;
            position = next_;
            auto& slot = slots_[position / samplesPerChannel % window];
            current = std::exchange(slot, std::nullopt);
            next_ += samplesPerChannel;
        }
        if (current && decoder_.tryDecode(*current, frame)) {
            consecutiveLosses_ = 0;
            return Result::decoded;
        }
        frame = decoder_.conceal(position);
        if (++consecutiveLosses_ == 12) {
            consecutiveLosses_ = 0;
            std::lock_guard lock(mutex_);
            buffering_ = true;
            while (next_ < end_ && !slots_[next_ / samplesPerChannel % window])
                next_ += samplesPerChannel;
        }
        return Result::concealed;
    }
};
}
