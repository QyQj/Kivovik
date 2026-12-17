module kivovik.congestion:trendline;

import kivovik.congestion;
import std;

namespace kivovik::congestion {
class TrendlineDetector {
public:
    void reset()
    {
        if (!lastArrival_) return;
        samples_.clear();
        lastArrival_.reset();
        overuseTime_ = {};
        count_ = overuseCount_ = 0;
        accumulatedDelay_ = smoothedDelay_ = previousSlope_ = 0;
        threshold_ = 12.5;
        overuse_ = false;
    }

    bool update(const PacketGroup& group)
    {
        using namespace std::chrono_literals;
        if (group.isBurst || group.sendDelta <= 0us || group.recvDelta < 0us
            || group.sendDelta >= 120ms || group.recvDelta >= 120ms) {
            reset();
            return false;
        }
        if (lastArrival_ && group.arrivalTime <= *lastArrival_) return overuse_;

        // The sender omits both edges of a burst. The missing send delta cannot be reconstructed.
        if (lastArrival_ && group.arrivalTime - *lastArrival_ != group.recvDelta) reset();
        const auto dt = lastArrival_ ? std::min(group.recvDelta, 100'000us) : Time{};
        lastArrival_ = group.arrivalTime;
        accumulatedDelay_ += milliseconds(group.recvDelta - group.sendDelta);
        smoothedDelay_ = 0.9 * smoothedDelay_ + 0.1 * accumulatedDelay_;
        if (samples_.size() == 20) samples_.pop_front();
        samples_.emplace_back(group.arrivalTime, smoothedDelay_);
        count_ = std::min(count_ + 1, 60);
        if (samples_.size() < 20) return false;

        const auto slope = regressionSlope();
        const auto trend = count_ * slope * 4.0;
        if (trend > threshold_) {
            if (overuseCount_ == 0) overuseTime_ = 0us;
            else overuseTime_ += group.recvDelta;
            overuseCount_ = std::min(2, overuseCount_ + 1);
            if (overuseTime_ >= 60ms && overuseCount_ >= 2 && slope >= previousSlope_)
                overuse_ = true;
        } else {
            overuseCount_ = 0;
            overuse_ = false;
        }
        previousSlope_ = slope;

        const auto magnitude = std::abs(trend);
        if (magnitude - threshold_ <= 15.0) {
            const auto gain = magnitude < threshold_ ? 0.039 : 0.0087;
            threshold_ = std::clamp(threshold_ + gain * (magnitude - threshold_) * milliseconds(dt),
                                    6.0, 600.0);
        }
        return overuse_;
    }

private:
    static double milliseconds(Time time)
    {
        return std::chrono::duration<double, std::milli>(time).count();
    }

    double regressionSlope() const
    {
        const auto origin = samples_.front().first;
        double sumX = 0, sumY = 0;
        for (const auto& [arrival, delay] : samples_) {
            sumX += milliseconds(arrival - origin);
            sumY += delay;
        }
        const double meanX = sumX / samples_.size(), meanY = sumY / samples_.size();
        double covariance = 0, variance = 0;
        for (const auto& [arrival, delay] : samples_) {
            const auto x = milliseconds(arrival - origin) - meanX;
            covariance += x * (delay - meanY);
            variance += x * x;
        }
        return covariance / variance;
    }

    std::deque<std::pair<Time, double>> samples_;
    std::optional<Time> lastArrival_;
    Time overuseTime_{};
    int count_{};
    int overuseCount_{};
    double accumulatedDelay_{};
    double smoothedDelay_{};
    double previousSlope_{};
    double threshold_{12.5};
    bool overuse_{};
};
}
