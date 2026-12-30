module kivovik.video:refinement_budget;
import std;
import kivovik.video;

namespace kivovik {
// A rolling limit applies to the whole encoder, not to individual regions.
// Both mixed and standalone passes still go through normal network accounting.
class RefinementBudget {
    using Time = std::chrono::steady_clock::time_point;
    using Ms = std::chrono::milliseconds;
    struct Charge {
        Time until{};
        std::size_t bytes = 0;
    };
    std::array<Charge, 2> recent_{};
    std::size_t main_ = 0, aux_ = 0;

public:
    void observe(const EncodeFrameResult& result)
    {
        if (!result.isKeyFrame) {
            if (result.payloadBytes > result.auxiliaryBytes) main_ = result.payloadBytes - result.auxiliaryBytes;
            if (result.auxiliaryBytes) aux_ = result.auxiliaryBytes;
        } else main_ = aux_ = 0;
    }

    Time next(Time now, unsigned bps, std::size_t overhead) const
    {
        const std::size_t allowance = bps / 200; // 40 ms of the current video target.
        // A still pass usually costs less than the last ordinary picture.
        // Avoid even the first attempt when a quarter of that cost cannot fit.
        if (allowance <= overhead || overhead + (main_ + aux_) / 4 > allowance) return now + Ms(100);
        if (recent_[0].until > now) return recent_[0].until;
        const auto& last = recent_[1];
        if (last.until > now) {
            const auto expected = std::max(last.bytes, overhead + (main_ + aux_) / 2);
            if (last.bytes + expected > allowance) return last.until;
        }
        return now;
    }

    void record(Time now, std::size_t bytes)
    {
        recent_[0] = recent_[1];
        recent_[1] = {now + Ms(500), bytes};
    }

    std::size_t cost(const EncodeFrameResult& result, bool includedMain, bool includedColor) const
    {
        // Charge all added views. For views already due, credit no more than
        // half the smaller of the actual and previous ordinary sizes.
        const auto main = result.payloadBytes - result.auxiliaryBytes;
        const auto normalMain = includedMain ? std::min(main, main_) / 2 : 0;
        const auto normalAux = includedColor ? std::min(result.auxiliaryBytes, aux_) / 2 : 0;
        return result.payloadBytes - normalMain - normalAux;
    }
};
}
