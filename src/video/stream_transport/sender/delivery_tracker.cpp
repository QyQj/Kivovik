module kivovik.stream_transport:delivery_tracker;

import kivovik.stream_transport;
import kivovik.transport;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

class DeliveryTracker {
public:
    struct Packet {
        std::uint32_t seq, frameId, sendTimeUs, wireBytes;
        bool isBurst;
    };

    void sent(TransportTime now, std::span<const Packet> packets, std::uint64_t wireBytes)
    {
        trim(now);
        if (pending.empty()) {
            deliveredSend = now;
            deliveredAt = {};
        }
        for (const auto& packet : packets) {
            pending.push_back({packet, now, deliveredBytes, deliveredAt, deliveredSend});
            bySeq.emplace(packet.seq, &pending.back());
            if (!highestSentSeq || wrappedDifference(packet.seq, *highestSentSeq) > 0)
                highestSentSeq = packet.seq;
            if (packet.isBurst) lastBurst = now;
        }
        sentBytes500 += wireBytes;
        if (!traffic.empty() && now - traffic.back().at < 5ms) traffic.back().bytes += wireBytes;
        else traffic.push_back({now, wireBytes});
    }

    std::optional<SenderFeedback> acknowledge(FeedbackPayload wire, TransportTime now)
    {
        if (lastAck && wrappedDifference(wire.ackSeq, *lastAck) < 0) return std::nullopt;
        const auto found = bySeq.find(wire.ackSeq);
        if (found == bySeq.end() || found->second->packet.sendTimeUs != wire.echoSendTsUs) return std::nullopt;
        const auto& anchor = *found->second;
        SenderFeedback result{.wire = std::move(wire), .receivedAt = now};
        const auto& report = result.wire;
        const bool advanced = !lastAck || *lastAck != report.ackSeq;
        lastAck = report.ackSeq;
        for (unsigned bit = 0; bit < 64; ++bit) {
            const auto it = bySeq.find(report.ackSeq - bit);
            if (it == bySeq.end()) continue;
            it->second->covered = true;
            if ((report.recvBitmap & (std::uint64_t{1} << bit)) && !std::exchange(it->second->received, true))
                deliveredBytes += it->second->packet.wireBytes;
        }
        if (advanced) sampleDelivery(result, anchor, now);

        trim(now);
        result.highestSentSeq = highestSentSeq;
        unsigned run = 0;
        for (const auto& outcome : settled) {
            if (outcome.received) {
                ++result.receivedPackets;
                run = 0;
            } else if (outcome.covered) {
                ++result.lostPackets;
                result.maxLossRun = std::max(result.maxLossRun, ++run);
                if (!result.latestLostSeq || wrappedDifference(outcome.seq, *result.latestLostSeq) > 0)
                    result.latestLostSeq = outcome.seq;
            } else run = 0;
        }
        for (const auto& entry : pending) {
            if (now - entry.sentAt < 200ms) result.receivedPackets += entry.received;
        }
        return result;
    }

    congestion::Traffic activity(TransportTime now, double pendingMs, double currentBps)
    {
        trim(now);
        std::uint64_t sentBytes200{};
        for (const auto& bucket : traffic | std::views::reverse) {
            if (now - bucket.at >= 200ms) break;
            sentBytes200 += bucket.bytes;
        }
        const double sentBps200 = sentBytes200 * 40.0;
        const double sentBps500 = sentBytes500 * 16.0;
        const double effectiveSent = sentBps200 >= 0.35 * currentBps ? std::max(sentBps200, sentBps500) : sentBps200;
        const bool hasUnacked = std::ranges::any_of(pending, [](const auto& entry) { return !entry.covered; });
        return {.sentBps = sentBps200, .sustainedSentBps = sentBps500,
            .pending = congestion::Time{static_cast<std::int64_t>(pendingMs * 1000)},
            .appLimited = pendingMs < 1 && effectiveSent < 0.60 * currentBps,
            .awaitingAck = pendingMs >= 1 || hasUnacked,
            .inBurstDrainWindow = lastBurst && now - *lastBurst < 40ms};
    }

private:
    struct InFlight {
        Packet packet;
        TransportTime sentAt;
        std::uint64_t deliveredAtSend;
        TransportTime deliveredAt, deliveredSend;
        bool received{}, covered{};
    };
    struct Outcome { TransportTime at; std::uint32_t seq; bool received, covered; };
    struct TrafficBucket { TransportTime at; std::uint64_t bytes; };
    struct Group { TransportTime receivedAt; std::uint32_t sendTimeUs; bool isBurst; };

    void sampleDelivery(SenderFeedback& result, const InFlight& anchor, TransportTime now)
    {
        const auto& report = result.wire;
        result.rtt = congestion::EjyCc::adjustedRtt({timestampUs(now), timestampUs(anchor.sentAt), report.holdTimeUs});
        const auto receiverAt = addGroups(result, now - *result.rtt - std::chrono::microseconds(report.holdTimeUs));
        const auto duration = [](auto delta) { return std::chrono::duration_cast<congestion::Time>(delta); };
        const auto sendElapsed = duration(anchor.sentAt - anchor.deliveredSend);
        const auto ackElapsed = anchor.deliveredAt == TransportTime{} ? congestion::Time{report.deliveredSpanUs}
            : duration(receiverAt - anchor.deliveredAt);
        if (sendElapsed > 0us || ackElapsed > 0us)
            result.delivery = {deliveredBytes - anchor.deliveredAtSend, ackElapsed, sendElapsed};
        deliveredAt = receiverAt;
        deliveredSend = anchor.sentAt;
    }

    TransportTime addGroups(SenderFeedback& result, TransportTime estimatedArrival)
    {
        const auto& report = result.wire;
        // Keep valid receiver deltas across reports. After a saturated gap or an
        // evicted packet, work back from the group containing the ACK anchor.
        auto offset = 0us;
        for (const auto& group : report.groups) {
            offset += std::chrono::microseconds(4 * group.recvGap4Us);
            if (!group.lastSeqDelta) break;
        }
        auto arrival = previousGroup ? previousGroup->receivedAt : estimatedArrival;
        std::uint32_t previousSeq = lastGroupSeq;
        for (const auto& group : report.groups) {
            const auto gap = std::chrono::microseconds(4 * group.recvGap4Us);
            offset -= gap;
            if (group.recvGap4Us == std::numeric_limits<std::uint16_t>::max()) previousGroup.reset();
            arrival = previousGroup ? arrival + gap : estimatedArrival - offset;
            const auto seq = report.ackSeq - group.lastSeqDelta;
            if (previousGroup && wrappedDifference(seq, previousSeq) <= 0) continue;
            const auto it = bySeq.find(seq);
            if (it == bySeq.end()) {
                previousGroup.reset();
                continue;
            }
            const auto& packet = it->second->packet;
            const auto sentAt = timestampUs(it->second->sentAt);
            bool burst = packet.isBurst;
            const auto span = previousGroup ? std::clamp(wrappedDifference(seq, previousSeq), 1, 64) : 1;
            for (int delta = 1; delta < span && !burst; ++delta) {
                const auto earlier = bySeq.find(seq - delta);
                burst = earlier != bySeq.end() && earlier->second->packet.isBurst;
            }
            if (previousGroup && burst == previousGroup->isBurst) {
                const auto sendGap = congestion::Time{wrappedDifference(sentAt, previousGroup->sendTimeUs)};
                if (sendGap > 0us)
                    result.groups.push_back({std::chrono::duration_cast<congestion::Time>(arrival.time_since_epoch()),
                        sendGap, std::chrono::duration_cast<congestion::Time>(arrival - previousGroup->receivedAt), burst});
            }
            previousGroup = Group{arrival, sentAt, burst};
            previousSeq = seq;
        }
        lastGroupSeq = previousSeq;
        return report.groups.empty() || !previousGroup ? estimatedArrival : previousGroup->receivedAt;
    }

    void trim(TransportTime now)
    {
        while (!pending.empty()) {
            const auto& front = pending.front();
            const auto age = now - front.sentAt;
            const auto distance = lastAck ? wrappedDifference(*lastAck, front.packet.seq) : -1;
            if (age >= 2s || distance >= 64 || (distance >= 0 && age >= 100ms)) {
                if (age < 200ms) settled.push_back({front.sentAt, front.packet.seq, front.received, front.covered});
                bySeq.erase(front.packet.seq);
                pending.pop_front();
            } else break;
        }
        while (!settled.empty() && now - settled.front().at >= 200ms) settled.pop_front();
        while (!traffic.empty() && now - traffic.front().at >= 500ms) {
            sentBytes500 -= traffic.front().bytes;
            traffic.pop_front();
        }
    }

    std::deque<InFlight> pending;
    std::unordered_map<std::uint32_t, InFlight*> bySeq;
    std::deque<Outcome> settled;
    std::deque<TrafficBucket> traffic;
    std::optional<std::uint32_t> lastAck, highestSentSeq;
    std::optional<Group> previousGroup;
    std::uint32_t lastGroupSeq{};
    std::uint64_t sentBytes500{}, deliveredBytes{};
    TransportTime deliveredAt{}, deliveredSend{};
    std::optional<TransportTime> lastBurst;
};
}
