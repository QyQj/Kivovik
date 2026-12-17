module kivovik.congestion:sampler;

import kivovik.congestion;
import std;

namespace kivovik::congestion {
using namespace std::chrono_literals;

class BandwidthSampler {
public:
    bool updateRtt(Time now, Time rtt, bool inBurstDrainWindow, bool appLimited)
    {
        const auto sample = std::max(100us, rtt);
        const bool newBatch = !lastRttBatchAt_ || now - *lastRttBatchAt_ >= 5ms;
        const bool afterFeedbackGap = newBatch && lastRttBatchAt_ && now - *lastRttBatchAt_ >= 60ms;
        if (newBatch || sample < batchMinRtt_) {
            if (newBatch) {
                if (lastRttBatchAt_) onBatchClosed(*lastRttBatchAt_, batchMinRtt_, batchInBurst_, batchAppLimited_);
                lastRttBatchAt_ = now;
                srttBeforeBatch_ = srtt_;
                batchInBurst_ = inBurstDrainWindow;
                batchAppLimited_ = appLimited;
            } else {
                batchInBurst_ |= inBurstDrainWindow;
                batchAppLimited_ &= appLimited;
            }
            // A lower RTT replaces the batch's one EWMA step from the pre-batch value.
            batchMinRtt_ = sample;
            srtt_ = srttBeforeBatch_ == 0us ? batchMinRtt_
                : srttBeforeBatch_ + (batchMinRtt_ - srttBeforeBatch_) / 8;
        }

        // A 10 s window intersects at most three 5 s buckets, including partial buckets.
        const auto slot = now / 5s;
        auto& bucket = rttBuckets_[static_cast<std::size_t>(slot) % rttBuckets_.size()];
        if (bucket.slot != slot) {
            bucket.slot = slot;
            bucket.candidates.clear();
        }
        while (!bucket.candidates.empty() && bucket.candidates.back().second >= sample)
            bucket.candidates.pop_back();
        bucket.candidates.emplace_back(now, sample);
        minRtt_ = sample;
        for (auto& entry : rttBuckets_) {
            auto& candidates = entry.candidates;
            while (!candidates.empty() && now - candidates.front().first >= 10s) candidates.pop_front();
            if (!candidates.empty()) minRtt_ = std::min(minRtt_, candidates.front().second);
        }
        const auto jitter = jitterMargin();
        const auto limit = std::max(15'000us, minRtt_ / 2) + jitter;
        if (inBurstDrainWindow || appLimited || queueDelay() <= limit || sample <= minRtt_ + limit)
            resetQueueTimer();
        else if (newBatch) {
            if (afterFeedbackGap || !overloadSince_) {
                overloadSince_ = now;
                overloadBatches_ = 1;
            } else ++overloadBatches_;
        }
        const std::uint64_t requiredBatches = jitter >= 5ms ? 6 : 3;
        const auto requiredHold = std::max(2 * minRtt_, 80'000us) + std::min(160'000us, 4 * jitter);
        return overloadSince_ && overloadBatches_ >= requiredBatches
            && now - *overloadSince_ >= requiredHold;
    }

    void resetQueueTimer()
    {
        overloadSince_.reset();
        overloadBatches_ = 0;
    }

    double updateDelivery(Time now, const DeliverySample& delivery, bool appLimited)
    {
        const auto elapsed = std::max(delivery.ackElapsed, delivery.sendElapsed);
        if (elapsed < std::max(minRtt_ / 4, 2'000us) || delivery.bytes == 0) return 0;
        const auto bps = delivery.bytes * 8'000'000.0 / elapsed.count();
        if (appLimited && delivery.bytes < 8 * 1024 && bps > deliveredBps_) return 0;
        if (appLimited && bps <= deliveredBps_) return bps;
        while (!rates_.empty() && rates_.back().second <= bps) rates_.pop_back();
        rates_.emplace_back(now, bps);
        expireDelivery(now);
        return bps;
    }

    void expireDelivery(Time now)
    {
        const auto window = std::max(10 * minRtt_, 1'000'000us);
        while (!rates_.empty() && now - rates_.front().first >= window) rates_.pop_front();
        deliveredBps_ = rates_.empty() ? 0 : rates_.front().second;
    }

    void beginProbe(Time start, double sentBps)
    {
        probeStart_ = start;
        sentBeforeProbe_ = sentBps;
        probeSumBps_ = 0;
        probeMaxBps_ = 0;
        probeSamples_ = 0;
    }

    void sampleProbe(Time now, double measuredBps, double targetBps, Time warmup)
    {
        // Ignore ACKs from packets sent before the probe rate took effect.
        if (now - probeStart_ < warmup) return;
        if (!probeSamples_) firstProbeSample_ = now;
        lastProbeSample_ = now;
        // Limit each observation and drop the single highest peak so one compressed ACK cannot fund a ramp.
        const double capped = std::min(measuredBps, targetBps);
        probeSumBps_ += capped;
        probeMaxBps_ = std::max(probeMaxBps_, capped);
        ++probeSamples_;
    }

    double probeDelivery() const
    {
        if (probeSamples_ <= 1) return probeSumBps_;
        return (probeSumBps_ - probeMaxBps_) / (probeSamples_ - 1);
    }

    bool sustainedProbe(Time now, Time measureWindow) const
    {
        return probeSamples_ >= 3 && lastProbeSample_ - firstProbeSample_ >= measureWindow / 2
            && now - lastProbeSample_ <= measureWindow / 2;
    }

    bool supplyFollowedProbe(double current, double target) const
    {
        const double scale = target / current;
        if (scale <= 1.001) return false;
        const double mean = probeDelivery();
        const double minGrowth = 1.0 + std::min(0.06, 0.5 * (scale - 1.0));
        return sentBeforeProbe_ >= 0.60 * current && mean >= 0.75 * target
            && mean >= minGrowth * sentBeforeProbe_
            && mean >= 0.95 * sentBeforeProbe_ * scale;
    }

    Time minRtt() const { return minRtt_; }
    Time srtt() const { return srtt_; }
    Time queueDelay() const { return std::max(0us, srtt_ - minRtt_); }
    Time jitterMargin() const
    {
        const auto idle = idleJitterHits_ >= 2 ? idleJitter_ : 0us;
        const auto osc = oscHits_ >= 2 ? oscJitter_ : 0us;
        return std::min(35'000us, std::max(idle, osc));
    }
    double deliveredBps() const { return deliveredBps_; }

private:
    void onBatchClosed(Time batchAt, Time batchRtt, bool inBurst, bool wasAppLimited)
    {
        const auto excess = batchRtt > minRtt_ ? batchRtt - minRtt_ : 0us;
        const auto baseLimit = std::max(15'000us, minRtt_ / 2);
        if (!inBurst && wasAppLimited) {
            const auto clamped = std::min(excess, 50'000us);
            if (excess >= 10ms) {
                idleJitterHits_ = lastIdleJitterAt_ && batchAt - *lastIdleJitterAt_ <= 10s
                    ? std::min(idleJitterHits_ + 1, 8) : 1;
                lastIdleJitterAt_ = batchAt;
            } else if (lastIdleJitterAt_ && batchAt - *lastIdleJitterAt_ > 10s) {
                idleJitterHits_ = 0;
            }
            if (clamped > idleJitter_) idleJitter_ += (clamped - idleJitter_) / 8;
            else idleJitter_ -= (idleJitter_ - clamped) / 16;
        } else if (!inBurst && !wasAppLimited && excess < idleJitter_) {
            idleJitter_ -= (idleJitter_ - excess) / 64;
            if (lastIdleJitterAt_ && batchAt - *lastIdleJitterAt_ > 10s && idleJitter_ < 5ms)
                idleJitterHits_ = 0;
        }

        if (prevClosedRtt_ > 0us && !inBurst) {
            const bool snappedToBaseline = batchRtt <= minRtt_ + baseLimit;
            const auto drop = prevClosedRtt_ > batchRtt ? std::min(prevClosedRtt_ - batchRtt, 50'000us) : 0us;
            if (snappedToBaseline && drop >= 10ms) {
                oscHits_ = lastOscAt_ && batchAt - *lastOscAt_ <= 5s
                    ? std::min(oscHits_ + 1, 8) : 1;
                lastOscAt_ = batchAt;
                if (oscHits_ >= 2) {
                    if (oscJitter_ == 0us) oscJitter_ = drop / 2;
                    else if (drop > oscJitter_) oscJitter_ += (drop - oscJitter_) / 4;
                    else oscJitter_ -= (oscJitter_ - drop) / 16;
                }
            } else if (lastOscAt_ && batchAt - *lastOscAt_ > 5s) {
                oscHits_ = 0;
                oscJitter_ -= oscJitter_ / 32;
            } else if (oscJitter_ > 0us && snappedToBaseline) {
                oscJitter_ -= oscJitter_ / 64;
            }
        }
        prevClosedRtt_ = batchRtt;
    }

    struct RttBucket {
        Time::rep slot{-1};
        std::deque<std::pair<Time, Time>> candidates;
    };

    std::array<RttBucket, 3> rttBuckets_;
    std::deque<std::pair<Time, double>> rates_;
    std::optional<Time> overloadSince_;
    std::optional<Time> lastRttBatchAt_;
    std::optional<Time> lastIdleJitterAt_;
    std::optional<Time> lastOscAt_;
    std::uint64_t overloadBatches_{};
    int idleJitterHits_{}, oscHits_{};
    bool batchInBurst_{}, batchAppLimited_{};
    Time srttBeforeBatch_{};
    Time batchMinRtt_{};
    Time prevClosedRtt_{};
    Time idleJitter_{};
    Time oscJitter_{};
    Time minRtt_{};
    Time srtt_{};
    double deliveredBps_{};
    double sentBeforeProbe_{}, probeSumBps_{}, probeMaxBps_{};
    unsigned probeSamples_{};
    Time probeStart_{}, firstProbeSample_{}, lastProbeSample_{};
};
}
