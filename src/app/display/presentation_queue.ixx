export module kivovik.presentation_queue;

import kivovik.video;
import std;

namespace kivovik {

// Called on the decoder thread, after the GUI has transferred the complete batch.
export std::optional<DecodedVideoFrame> decodeForPresentation(VideoDecoder& decoder,
    const EncodedVideoFrame& target, const std::optional<EncodedVideoFrame>& reference)
{
    if (reference) {
        if (usesVideoPipeline(reference->codec) && !reference->pairedChroma())
            decoder.decodePacket(*reference);
        else
            decoder.decode(*reference);
    }
    return decoder.decode(target);
}

// The GUI owns compressed frames until it transfers each decode batch to the worker.
export class PresentationQueue {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Duration = Clock::duration;

    static constexpr auto catchUp = std::chrono::milliseconds(33);
    static constexpr auto thin = std::chrono::milliseconds(67);
    static constexpr auto urgent = std::chrono::milliseconds(120);
    std::deque<EncodedVideoFrame> frames;
    Time target{};
    Time submitted{};
    bool skippedLast = false;
    bool wasBehind = false;

    static Duration interval(int fps, int sourceGapMs)
    {
        const auto nominal = std::chrono::duration_cast<Duration>(std::chrono::seconds(1)) / fps;
        if (sourceGapMs <= 0 || sourceGapMs >= 90) return nominal;
        const auto measured = std::chrono::milliseconds(sourceGapMs);
        // A 60 Hz source reports 17 ms. Do not accumulate that rounding error as display lag.
        if (std::chrono::abs(measured - nominal) <= std::chrono::milliseconds(1)) return nominal;
        return std::clamp<Duration>(measured, nominal * 3 / 4, nominal * 5 / 4);
    }

    static Duration spacing(const EncodedVideoFrame& frame)
    {
        return interval(frame.frameRate, frame.timing.host ? frame.timing.host->sourceGapMs : 0);
    }

public:
    bool allowDecodeSkipping = true;

    int size() const { return static_cast<int>(frames.size()); }
    bool empty() const { return frames.empty(); }
    // Even at 144 fps this covers a 120 ms burst. Keep GPU surfaces out of the queue.
    bool full() const { return frames.size() >= 20; }
    const EncodedVideoFrame& front() const { return frames.front(); }

    void clear()
    {
        frames.clear();
        target = submitted = {};
        skippedLast = false;
        wasBehind = false;
    }

    void push(EncodedVideoFrame frame) { frames.push_back(std::move(frame)); }

    EncodedVideoFrame pop()
    {
        auto frame = std::move(frames.front());
        frames.pop_front();
        return frame;
    }

    Duration backlog(Time now) const
    {
        if (frames.empty()) return {};
        Duration span{};
        for (std::size_t i = 1; i < frames.size(); ++i) span += spacing(frames[i]);
        const auto received = front().timing.receivedAt;
        return received == Time{} ? span : std::max(span, now - received);
    }

    std::optional<EncodedVideoFrame> takeReference(Duration delay)
    {
        // Keep the last pair intact and always show a normal step after an omission.
        const bool mustPresent = std::exchange(skippedLast, false);
        if (!allowDecodeSkipping || mustPresent || frames.size() < 3 || delay <= thin) {
            wasBehind = false;
            return {};
        }

        const auto& a = frames[0];
        const auto& b = frames[1];
        if (a.streamStart || a.keyFrame || a.ltrRecovery || a.bytes.empty() || b.bytes.empty()
            || b.streamStart || a.codec != b.codec || a.chroma444 != b.chroma444 || a.native444 != b.native444
            || a.width != b.width || a.height != b.height || a.frameRate != b.frameRate) {
            wasBehind = false;
            return {};
        }

        // A single late frame often clears at the next refresh. A long burst can start
        // recovering immediately, but it must still advance by at most two pictures.
        if (delay <= urgent && !wasBehind) {
            wasBehind = true;
            return {};
        }
        wasBehind = false;
        skippedLast = true;
        return pop();
    }

    Time deadline(Time now, int fps, int sourceGapMs, Time received) const
    {
        if (submitted == Time{}) return now;
        const auto period = interval(fps, sourceGapMs);
        const auto age = received == Time{} ? Duration{} : now - received;
        const auto delay = frames.empty() ? age : std::max(age, backlog(now) + spacing(front()));
        // Keep a small lead for the scene graph. When behind, use spare display refreshes.
        const auto lead = std::min<Duration>(period / 5, std::chrono::milliseconds(2));
        auto due = std::min(target + period - lead, submitted + period);
        // A long GUI pause can leave several complete frames waiting behind this one.
        if (frames.size() >= 2 && delay > thin) due = submitted + period / 4;
        else if (delay > catchUp) due = submitted + period / 2;
        else if (!frames.empty()) due = std::min(due, submitted + period * 3 / 4);
        return due;
    }

    void committed(Time now, int fps, int sourceGapMs)
    {
        const auto period = interval(fps, sourceGapMs);
        // Carry timer rounding across frames but never repay an idle gap as a burst.
        target = submitted == Time{} ? now : std::clamp(target + period, now - period / 4, now + period / 4);
        submitted = now;
    }
};
}
