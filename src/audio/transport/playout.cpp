module kivovik.audio_transport:playout;

import std;
import kivovik.audio;
import kivovik.transport;
import :feedback;
import :recovery_group;

namespace kivovik::audio {
class Playout {
public:
    enum class Result { waiting, decoded, recovered, concealed };

    explicit Playout(Quality quality = Quality::standard, bool adaptive = false, bool ipv6 = false,
                     std::uint64_t first = 0)
        : format_(profile(quality)), adaptive_(adaptive), overhead_((ipv6 ? 48 : 28) + stream::packetOverheadBytes),
          next_(first), end_(first), decoder_(quality) {}

    bool insert(const stream::OpenedPacket& packet)
    {
        const auto& h = packet.header;
        const bool parity = h.type == stream::PacketType::Fec;
        if ((!parity && h.type != stream::PacketType::Data) || h.flags != stream::encryptedFlag
            || h.fecK != format_.data || h.dataShards != format_.data
            || h.fecM > (adaptive_ ? format_.maxParity : 0) || h.shardStride != format_.bytes
            || h.shardIndex >= format_.data + h.fecM || parity != (h.shardIndex >= format_.data)
            || packet.payload.size() != format_.bytes) return false;

        std::lock_guard lock(mutex_);
        const auto delta = stream::wrappedDifference(h.frameId, std::uint32_t(next_));
        if (delta < -int(groupSamples * groups_.size()) || delta > int(standardFormat.sampleRate * 2)
            || (delta < 0 && std::uint64_t(-delta) > next_)) return false;
        const auto base = next_ + delta;
        if (base % groupSamples) return false;
        const auto position = base + (parity ? format_.data - 1 : h.shardIndex) * format_.samples;
        // Repeatedly waking just before a 10 ms batch leaves every other
        // packet late. The intervening good packets reset the usual PLC run.
        if (adaptive_ && !parity && !buffering_ && end_ <= next_ && position + format_.samples == next_) {
            if (lastLateEdge_ && position > *lastLateEdge_ && position - *lastLateEdge_ <= 4800) {
                refillBlocks_ = 2;
                lastLateEdge_.reset();
            } else if (!lastLateEdge_ || position > *lastLateEdge_) {
                lastLateEdge_ = position;
            }
        }
        if (base + groupSamples <= next_) {
            account(parity, true);
            return false;
        }
        if (buffering_ && end_ <= next_ && base > next_
            && (started_ || base - next_ >= groupSamples * groups_.size())) {
            next_ = end_ = base;
            missingInGroup_ = 0;
        }
        if (base >= (next_ / groupSamples + groups_.size()) * groupSamples) return false;
        auto& group = groupAt(base);
        if (!group.add(base, packet)) return false;
        account(parity, parity ? next_ > base && missingInGroup_ : position < next_);
        end_ = std::max(end_, position + format_.samples);
        if (position < next_) return false;
        parity_ = h.fecM;
        return true;
    }

    Result take(Frame& frame)
    {
        if (tail_) {
            frame = *tail_;
            tail_.reset();
            return last_;
        }
        std::optional<Packet> packet;
        std::uint64_t position;
        bool original{};
        {
            std::lock_guard lock(mutex_);
            const auto prefill = (parity_ ? 8 : 6) * samplesPerChannel;
            if (refillBlocks_ || (buffering_ && end_ < next_ + prefill)) {
                if (refillBlocks_) --refillBlocks_;
                if (started_) ++counts_.underruns;
                frame = {};
                return Result::waiting;
            }
            buffering_ = false;
            started_ = true;
            position = next_;
            auto& group = groupAt(position);
            const auto i = unsigned(position % groupSamples / format_.samples);
            if (group.first == position - i * format_.samples) {
                original = group.received[i];
                packet = group.read(i, format_, rs_);
            }
            if (!original && ++missingInGroup_ == 2) ++counts_.doubleLoss;
            next_ += format_.samples;
            if (next_ % groupSamples == 0) missingInGroup_ = 0;
        }

        // Only the playback worker calls the decoder. A 10 ms packet advances
        // it once, then the next device request consumes the held second half.
        Frame* second = format_.samples == 2 * samplesPerChannel ? &tail_.emplace() : nullptr;
        if (packet && decoder_.tryDecode(*packet, frame, second)) {
            last_ = original ? Result::decoded : Result::recovered;
            consecutiveLosses_ = 0;
        } else {
            frame = decoder_.conceal(position, second);
            last_ = Result::concealed;
            consecutiveLosses_ += format_.samples;
        }

        std::lock_guard lock(mutex_);
        ++counts_.settled;
        if (original) run_ = 0;
        else {
            ++counts_.missing;
            counts_.longestRun = std::max(counts_.longestRun, ++run_);
        }
        if (last_ == Result::recovered) {
            ++counts_.recovered;
            ++counts_.parityUseful;
        } else if (last_ == Result::concealed) {
            counts_.plcMs += format_.samples / 48;
        }
        if (consecutiveLosses_ >= 60 * 48) {
            consecutiveLosses_ = 0;
            buffering_ = true;
            missingInGroup_ = 0;
            lastLateEdge_.reset();
            while (next_ < end_) {
                const auto& group = groupAt(next_);
                const auto index = next_ % groupSamples / format_.samples;
                if (group.first == next_ - index * format_.samples && group.received[index]) break;
                next_ += format_.samples;
            }
        }
        return last_;
    }

    unsigned queuedSamples(std::uint64_t position) const
    {
        std::lock_guard lock(mutex_);
        return end_ > position ? unsigned(end_ - position) : 0;
    }

    Report report() const { std::lock_guard lock(mutex_); return counts_; }
    unsigned parity() const { std::lock_guard lock(mutex_); return parity_; }

private:
    RecoveryGroup& groupAt(std::uint64_t position) { return groups_[position / groupSamples % groups_.size()]; }

    void account(bool parity, bool late)
    {
        if (parity) {
            counts_.parityBytes += format_.bytes + overhead_;
            ++counts_.parityPackets;
            if (late) ++counts_.lateParity;
        } else {
            counts_.dataBytes += format_.bytes + overhead_;
            if (late) ++counts_.late;
        }
    }

    Profile format_;
    bool adaptive_;
    unsigned overhead_;
    mutable std::mutex mutex_;
    std::array<RecoveryGroup, 9> groups_;
    std::uint64_t next_, end_;
    bool buffering_ = true, started_{};
    std::optional<std::uint64_t> lastLateEdge_;
    unsigned refillBlocks_{};
    unsigned parity_{}, consecutiveLosses_{}, missingInGroup_{};
    std::uint64_t run_{};
    Report counts_;
    stream::RsFecCodec rs_;
    Decoder decoder_;
    Result last_{};
    std::optional<Frame> tail_;
};
}
