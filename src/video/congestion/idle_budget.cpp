module kivovik.congestion:idle_budget;

import kivovik.congestion;
import std;

namespace kivovik::congestion {
using namespace std::chrono_literals;

// Short traffic peaks can occupy the whole 200 ms send window even on a static desktop.
class IdleBudget {
public:
    void reset() { *this = {}; }

    double update(Time now, const Traffic& traffic, const Feedback* feedback, Time feedbackTimeout,
                  bool busy, double current, double userCapBps, double recoveryCeiling)
    {
        const bool ack = feedback && (feedback->delivery.bytes || feedback->rtt || feedback->rttEcho);
        const bool silent = !traffic.awaitingAck && traffic.sentBps == 0 && traffic.pending == 0us;
        const bool queued = traffic.pending >= 1ms;
        if ((queued || traffic.awaitingAck) && lastProgress_ && now - *lastProgress_ >= feedbackTimeout)
            reset();

        if (busy) {
            if (!busySince_) busySince_ = now;
            if (now - *busySince_ >= 300ms) {
                reset();
                return current;
            }
        } else busySince_.reset();
        if (queued) return current;
        if (ack || !traffic.awaitingAck) lastProgress_ = now;
        // Keep the original deadline and spare budget across a short, inconclusive probe.
        if (busy || (!ack && !silent)) return current;

        if (!nextIncrease_) nextIncrease_ = now + 3s;
        if (now >= *nextIncrease_ && targetBps_ < userCapBps) {
            targetBps_ = std::min(userCapBps, 1.5 * std::max(current, targetBps_));
            nextIncrease_ = now + 1s;
        }

        // A clock tick or a repeated loss report cannot validate a pacing increase.
        if (!ack || recoveryCeiling <= current) return current;
        if (!lastAck_ || now - *lastAck_ > 1s) nextRecovery_ = now + 3s;
        lastAck_ = now;
        if (now < nextRecovery_) return current;
        nextRecovery_ = now + 1s;
        return std::min(recoveryCeiling, 1.25 * current);
    }

    double targetBps() const { return targetBps_; }

private:
    std::optional<Time> nextIncrease_, lastProgress_, busySince_, lastAck_;
    Time nextRecovery_{};
    double targetBps_{};
};
}
