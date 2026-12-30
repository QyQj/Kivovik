module kivovik.video:chroma_updates;

import std;
import kivovik.video;

namespace kivovik {
// Only the encode thread updates these maps. A skipped capture is already ORed into the next GPU readback.
class ChromaUpdates {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Words = std::span<const std::uint32_t>;
    std::vector<std::uint32_t> pending_;
    Time deadline_ = Time::max();
    Time firstDeferred_{};

public:
    Words pending() const { return pending_; }
    bool due(Time now) const { return now >= deadline_; }
    std::chrono::milliseconds delay(Time now) const
    {
        if (deadline_ == Time::max()) return std::chrono::milliseconds::max();
        return std::chrono::ceil<std::chrono::milliseconds>(deadline_ - now);
    }

    void plan(EncodeFrameParams& params, Words changes, Time now)
    {
        if (params.refMode == ReferenceMode::ForceKeyFrame) {
            reset();
            return;
        }
        const auto half = changes.size() / 2;
        const auto main = changes.first(half);
        const auto aux = changes.last(half);
        const auto any = [](Words words) { return std::ranges::any_of(words, [](auto w) { return w != 0; }); };
        const bool mainChanged = any(main);
        const bool auxChanged = any(aux);
        if (auxChanged) {
            if (pending_.empty()) firstDeferred_ = now;
            pending_.resize(half);
            bool settled = false;
            for (std::size_t i = 0; i < half; ++i) {
                settled |= (pending_[i] & ~aux[i]) != 0;
                pending_[i] |= aux[i];
            }
            // A blinking cursor elsewhere must not keep previously changed text at 4:2:0 forever.
            deadline_ = settled && now - firstDeferred_ >= std::chrono::milliseconds(400)
                ? now : now + std::chrono::milliseconds(80);
        }
        // Keep consecutive main pictures together during motion. A pure chroma change needs no new main.
        params.sendAux = !pending_.empty() && (!mainChanged || due(now));
        params.mainTiles = main;
        params.auxTiles = params.sendAux ? Words(pending_) : aux;
    }

    void reset()
    {
        pending_.clear();
        deadline_ = Time::max();
    }
};
}
