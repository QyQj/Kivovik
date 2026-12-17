module kivovik.video:roi_refiner;

import std;
import :encoder_backend;

namespace kivovik {
class RoiRefiner {
public:
    using Clock = std::chrono::steady_clock;

    void reset(std::size_t blocks, Clock::time_point now)
    {
        blocks_ = blocks;
        lastDirtyCount_ = 0;
        highMotionFrames_ = 0;
        bypassed_ = false;
        nextProbe_ = now;
    }

    bool bypassed() const { return bypassed_; }
    static bool pending() { return false; }
    static bool ready() { return false; }
    Clock::time_point nextProbe() const { return nextProbe_; }
    void observe(std::size_t dirtyCount, Clock::time_point now)
    {
        using namespace std::chrono_literals;
        lastDirtyCount_ = dirtyCount;
        if (bypassed_) {
            if (dirtyCount * 5 > blocks_) {
                nextProbe_ = now + 200ms;
                return;
            }
            bypassed_ = false;
        }
        highMotionFrames_ = dirtyCount * 10 > blocks_ * 3 ? highMotionFrames_ + 1 : 0;
        if (highMotionFrames_ == 5) {
            bypassed_ = true;
            nextProbe_ = now + 200ms;
            highMotionFrames_ = 0;
        }
    }

    std::size_t lastDirtyCount() const { return lastDirtyCount_; }

    // Expand only the current bitmap, after the encoder's ROI eligibility checks.
    std::span<const RoiBlockClass> select(std::span<const std::uint32_t> dirty)
    {
        if (bypassed_ || dirty.empty() || !lastDirtyCount_ || lastDirtyCount_ == blocks_) return {};
        map_.resize(blocks_);
        for (std::size_t index = 0; index < blocks_; ++index) {
            const bool changed = dirty[index / 32] & (1u << (index % 32));
            map_[index] = changed ? RoiBlockClass::MotionCompress : RoiBlockClass::StaticNeutral;
        }
        return map_;
    }

private:
    std::size_t blocks_ = 0;
    std::size_t lastDirtyCount_ = 0;
    std::vector<RoiBlockClass> map_;
    unsigned highMotionFrames_ = 0;
    bool bypassed_ = false;
    Clock::time_point nextProbe_{};
};
}
