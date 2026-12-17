module kivovik.video:ltr_tracker;

import kivovik.video;
import std;

namespace kivovik {
class LtrTracker {
public:
    void reset() { *this = {}; }

    bool due() const
    {
        using namespace std::chrono_literals;
        return Clock::now() - markedAt_ >= 750ms;
    }

    void mark(EncodeFrameParams& params)
    {
        if (params.refMode == ReferenceMode::NormalP && due()) {
            params.refMode = ReferenceMode::MarkLtr;
            params.ltrSlot = nextSlot_;
            markedAt_ = Clock::now();
        }
    }

    void recover(EncodeFrameParams& params, const VideoRecovery& recovery, bool enabled) const
    {
        params.refMode = ReferenceMode::ForceKeyFrame;
        if (!enabled) return;
        std::uint64_t newest = 0;
        for (std::uint8_t slot = 0; slot < slots_.size(); ++slot) {
            if (slots_[slot] > newest && slots_[slot] == recovery.confirmedLtr[slot]) {
                newest = slots_[slot];
                params.refMode = ReferenceMode::RecoverFromLtr;
                params.ltrSlot = slot;
            }
        }
    }

    std::uint64_t record(const EncodeFrameResult& result, bool recovered, std::uint8_t referenceSlot)
    {
        if (result.isKeyFrame) {
            slots_ = {};
            nextSlot_ = 1;
            markedAt_ = Clock::now();
        }
        if (recovered) nextSlot_ = referenceSlot ^ 1;
        if (result.markedLtrSlot < 0 || result.markedLtrSlot >= static_cast<int>(slots_.size())) return 0;
        const auto slot = result.markedLtrSlot;
        static std::atomic<std::uint64_t> nextToken{};
        nextSlot_ = slot ^ 1;
        markedAt_ = Clock::now();
        return slots_[slot] = ++nextToken;
    }

private:
    using Clock = std::chrono::steady_clock;
    std::array<std::uint64_t, 2> slots_{};
    Clock::time_point markedAt_ = Clock::now();
    std::uint8_t nextSlot_ = 1;
};
}
