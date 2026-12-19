module kivovik.stream_transport:loss_recovery;

import kivovik.stream_transport;
import kivovik.transport;
import :assembly;
import std;

namespace kivovik::stream {
using namespace std::chrono_literals;

class LossRecovery {
public:
    static bool shouldAbandon(const FrameAssembly& frame, TransportTime now, TransportTime nextFrameAt,
                              bool nextFrameComplete, std::chrono::microseconds rtt)
    {
        const auto overlap = std::max(rtt * 5 / 2, std::chrono::microseconds(55ms));
        const auto quiet = std::max(rtt * 3 / 2, std::chrono::microseconds(30ms));
        const bool nackRecoverable = rtt < 150ms && frame.missing <= 16;
        if (nextFrameAt != TransportTime::max())
            return (!nackRecoverable && nextFrameComplete)
                || (now - nextFrameAt >= overlap && now - frame.last >= quiet);
        return now - frame.last >= std::max(4 * rtt, std::chrono::microseconds(250ms))
            || now - frame.first >= std::max(10 * rtt, std::chrono::microseconds(1500ms));
    }

    static std::optional<NackPayload> takeNack(std::uint32_t frameId, FrameAssembly& frame,
        TransportTime now, bool laterFrameArrived, std::chrono::microseconds rtt)
    {
        if (rtt >= 150ms || frame.nackRounds >= 2 || now - frame.lastNack < std::max(rtt + 4ms, std::chrono::microseconds(12ms)))
            return std::nullopt;
        const auto tailQuiet = std::max(rtt, std::chrono::microseconds(25ms));
        const bool includeTail = laterFrameArrived || now - frame.last >= tailQuiet;
        if (!includeTail && now - frame.last < 1500us) return std::nullopt;
        auto indices = frame.missingIndices(includeTail);
        if (indices.empty() || indices.size() > 16) return std::nullopt;
        frame.lastNack = now;
        ++frame.nackRounds;
        return NackPayload{frameId, std::move(indices)};
    }

    void request(std::uint32_t completed, std::uint32_t lost, TransportTime now)
    {
        payload = {completed, lost};
        next = now;
        copies = 2;
    }

    bool hasPendingCopy() const { return copies != 0; }

    TransportTime deadline(bool waitingKeyframe) const
    {
        return waitingKeyframe || copies ? next : TransportTime::max();
    }

    std::optional<LossRecoverPayload> takeDue(TransportTime now, std::chrono::microseconds rtt, bool waitingKeyframe)
    {
        if (now < deadline(waitingKeyframe)) return std::nullopt;
        if (!copies) copies = 2;
        --copies;
        next = now + (copies ? 2ms : std::max(4 * rtt, std::chrono::microseconds(250ms)));
        return payload;
    }

private:
    LossRecoverPayload payload{};
    TransportTime next{};
    int copies = 0;
};
}
