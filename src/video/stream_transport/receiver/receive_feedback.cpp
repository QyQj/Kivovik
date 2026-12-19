module kivovik.stream_transport:receive_feedback;

import kivovik.stream_transport;
import kivovik.transport;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

class ReceiveFeedback {
public:
    void record(const OpenedPacket& packet, TransportTime at, unsigned bytes)
    {
        observe(packet.fullSeq);
        if (!hasMedia || packet.fullSeq > mediaSeq) {
            mediaSeq = packet.fullSeq;
            echo = packet.header.sendTsUs;
            ackAt = at;
            hasMedia = true;
        }
        if (!count++) firstAt = at;
        bytesReceived += bytes;
        const auto gap = std::chrono::duration_cast<std::chrono::microseconds>(at - lastAt).count();
        if (!groups.empty() && gap >= 0 && gap < 4) {
            groups.back().seq = std::max(groups.back().seq, packet.fullSeq);
            groups.back().bytes += bytes;
        } else {
            groups.push_back({packet.fullSeq, gap, bytes});
        }
        lastAt = at;
    }

    void control(std::uint32_t seq)
    {
        if (!hasPacket) {
            observe(seq);
            return;
        }
        const auto delta = wrappedDifference(seq, static_cast<std::uint32_t>(highSeq));
        if (delta >= 0 || std::uint64_t(-std::int64_t(delta)) <= highSeq)
            observe(highSeq + delta);
    }

    std::uint64_t settledPackets() const { return nextUnsettled - firstSeq; }
    std::uint32_t losses() const { return gaps; }

    TransportTime deadline() const
    {
        return count ? std::max(lastFeedback, firstAt) + 20ms : TransportTime::max();
    }

    bool due(TransportTime now) const { return count >= 48 || now >= deadline(); }

    FeedbackPayload take(TransportTime now, std::uint32_t repaired, std::uint32_t completed)
    {
        const auto hold = std::chrono::duration_cast<std::chrono::microseconds>(now - ackAt);
        const auto span = std::chrono::duration_cast<std::chrono::microseconds>(lastAt - firstAt);
        const auto relative = (bitmap >> (highSeq - mediaSeq)) & std::bitset<128>{~std::uint64_t{}};
        FeedbackPayload report{static_cast<std::uint32_t>(mediaSeq), relative.to_ullong(), echo, clamped(hold.count()),
                               bytesReceived, clamped(span.count()), gaps, repaired, completed};
        for (const auto& group : groups) {
            const auto delta = mediaSeq - group.seq;
            if (delta > 65535) continue;
            report.groups.push_back({static_cast<std::uint16_t>(delta),
                static_cast<std::uint16_t>(std::clamp(group.gap / 4, std::int64_t{}, std::int64_t{65535})),
                static_cast<std::uint16_t>(std::min(group.bytes / 16, 65535u))});
        }
        count = bytesReceived = 0;
        groups.clear();
        lastFeedback = now;
        return report;
    }

private:
    void observe(std::uint64_t seq)
    {
        if (!hasPacket) {
            firstSeq = highSeq = nextUnsettled = seq;
            hasPacket = true;
        }
        if (seq > highSeq) {
            // Settle the oldest bits only as they exit the 64-packet reorder window.
            const auto settleUntil = seq >= 63 ? std::max(nextUnsettled, seq - 63) : nextUnsettled;
            gaps += static_cast<std::uint32_t>(settleUntil - nextUnsettled);
            for (auto id = nextUnsettled; id < settleUntil && id <= highSeq; ++id)
                if (bitmap[highSeq - id]) --gaps;
            nextUnsettled = settleUntil;
            bitmap <<= std::min<std::uint64_t>(seq - highSeq, bitmap.size());
            highSeq = seq;
        }
        if (highSeq - seq < bitmap.size()) bitmap[highSeq - seq] = true;
    }

    static std::uint32_t clamped(std::int64_t n) { return std::clamp(n, std::int64_t{}, std::int64_t{0xffffffff}); }
    struct Group { std::uint64_t seq; std::int64_t gap; unsigned bytes; };
    std::vector<Group> groups;
    std::bitset<128> bitmap;
    std::uint64_t highSeq = 0, mediaSeq = 0, firstSeq = 0, nextUnsettled = 0;
    std::uint32_t echo = 0, gaps = 0, count = 0, bytesReceived = 0;
    TransportTime firstAt{}, lastAt{}, lastFeedback{}, ackAt{};
    bool hasPacket = false, hasMedia = false;
};
}
