module kivovik.audio_transport:wire_stats;

import std;
import kivovik.transport;
import :feedback;
import :report_codec;

namespace kivovik::audio {
using namespace std::chrono_literals;

// Written by the network worker and sampled by the session thread. Only forward
// traffic contributes to the same 200/500 ms send windows as video.
class WireStats {
    struct Bucket {
        std::int64_t period{};
        unsigned bytes{};
    };
    mutable std::mutex mutex_;
    std::array<Bucket, 51> history_{};
    Metrics metrics_{};

public:
    void sent(stream::PacketType type, unsigned bytes, unsigned parity, stream::TransportTime at)
    {
        std::lock_guard lock(mutex_);
        if (type == stream::PacketType::Feedback) {
            metrics_.feedbackBytes += bytes;
            return;
        }
        metrics_.parity = parity;
        (type == stream::PacketType::Data ? metrics_.sentData : metrics_.sentParity) += bytes;
        const auto period = at.time_since_epoch() / 10ms;
        auto& bucket = history_[period % history_.size()];
        if (bucket.period != period) bucket = {period};
        bucket.bytes += bytes;
    }

    void observe(stream::TransportTime at, std::uint64_t sample, stream::TransportTime raw)
    {
        std::lock_guard lock(mutex_);
        metrics_.deviceTime = at;
        metrics_.deviceSample = sample;
        metrics_.rawDeviceTime = raw;
    }

    void playback(stream::TransportTime at, std::uint64_t sample, int bufferMs, int ppm, bool audible, const Report& report)
    {
        std::lock_guard lock(mutex_);
        metrics_.deviceTime = at;
        metrics_.deviceSample = sample;
        if (audible) metrics_.lastAudible = at;
        metrics_.bufferMs = bufferMs;
        metrics_.correctionPpm = ppm;
        metrics_.received = report;
    }

    void receivedParity(unsigned parity)
    {
        std::lock_guard lock(mutex_);
        metrics_.parity = parity;
    }

    bool acknowledge(std::span<const std::byte> bytes, stream::TransportTime now, unsigned wireBytes)
    {
        std::lock_guard lock(mutex_);
        const auto& last = metrics_.received;
        const auto report = decodeReport(bytes, last);
        if (!report || report->dataBytes > metrics_.sentData || report->parityBytes > metrics_.sentParity) return false;
        const auto delivered = report->dataBytes - last.dataBytes + report->parityBytes - last.parityBytes;
        const auto duration = report->elapsedMs - last.elapsedMs;
        metrics_.deliveredBps = delivered * 8000.0 / duration;
        metrics_.feedbackBytes += wireBytes;
        metrics_.received = *report;
        metrics_.receivedAt = now;
        return true;
    }

    Metrics snapshot(stream::TransportTime now) const
    {
        std::lock_guard lock(mutex_);
        auto result = metrics_;
        const auto period = now.time_since_epoch() / 10ms;
        for (const auto& bucket : history_) {
            const auto age = period - bucket.period;
            if (age < 20) result.sentBps += bucket.bytes * 40.;
            if (age < 50) result.sustainedBps += bucket.bytes * 16.;
        }
        if (now - result.receivedAt > 1s) result.deliveredBps = 0;
        return result;
    }
};
}
