module kivovik.video:region_quality;
import std;
import kivovik.video;
import kivovik.tile_rectangles;
import :refinement_budget;
import :paired_weights;

namespace kivovik {
// The encoder thread owns the selected desktop tiles and their history. Only
// the wake deadline is read by the thread supplying fresh send budgets.
class RegionQuality {
    using Time = std::chrono::steady_clock::time_point;
    using Ms = std::chrono::milliseconds;
    using Words = std::span<const std::uint32_t>;
    static constexpr Ms settle{120}, lifetime{500};

    struct Tile {
        Time changed = Time::min();
        Time ready{};
    };
    std::vector<Tile> tiles_;
    std::vector<std::uint32_t> selected_, main_, aux_;
    std::atomic<Time> due_{Time::max()}, idleAfter_{};
    Time lastIdleEnd_{};
    Ms idleCost_{}, extraQuiet_{};
    Time earliest_{}, expires_{};
    RefinementBudget budget_;
    std::vector<TileRectangle> ranges_;
    PairedWeights weights_;
    unsigned columns_ = 0, blockSize_ = 0, maxRectangles_ = 0;
    bool initial_ = false, secondPass_ = false;

public:
    Time deadline() const { return due_.load(std::memory_order_relaxed); }
    Time idleDeadline() const { return std::max(deadline(), idleAfter_.load(std::memory_order_relaxed)); }
    bool pending() const { return deadline() != Time::max(); }
    void reset()
    {
        clearTiles();
        idleAfter_ = Time{};
        lastIdleEnd_ = {};
        extraQuiet_ = {};
    }

    void configure(unsigned columns, const EncoderBackendCaps& caps)
    {
        columns_ = columns;
        blockSize_ = caps.roiBlockSize;
        maxRectangles_ = caps.maxRoiRectangles;
    }

    void observe(const EncodeFrameResult& result) { budget_.observe(result); }
    std::size_t cost(const EncodeFrameResult& result, bool main, bool color) const
    {
        return budget_.cost(result, main, color);
    }

    void changed(std::size_t count, Words changes, Time now, Time acquired = {}, bool secondPass = false)
    {
        // Preserve contention history when the first delta replaces the initial full-screen selection.
        if (initial_ && !changes.empty()) clearTiles();
        initial_ = changes.empty();
        secondPass_ = secondPass;
        if (tiles_.size() != count) tiles_.assign(count, {});
        if (changes.empty()) {
            std::ranges::fill(tiles_, Tile{now, now + settle});
            due_ = Time::max();
        } else {
            const auto words = changes.size() / 2;
            for (std::size_t i = 0; i < words; ++i) {
                for (auto bits = changes[i] | changes[words + i]; bits; bits &= bits - 1)
                    tiles_[32 * i + std::countr_zero(bits)] = {now, now + settle};
            }
        }
        // A new source that waited behind a standalone pass can repeat this cadence.
        // Reserve its encode time on the next pause, without delaying mixed updates.
        if (now >= expires_) extraQuiet_ = {};
        else if (lastIdleEnd_ != Time{}) {
            const bool overlapped = acquired != Time{} && acquired < lastIdleEnd_;
            extraQuiet_ = overlapped ? std::min(settle, extraQuiet_ + idleCost_) : Ms{};
        }
        lastIdleEnd_ = {};
        idleAfter_ = extraQuiet_ > Ms{} ? now + settle + extraQuiet_ : Time{};
        expires_ = now + lifetime;
        due_ = std::min(deadline(), std::max(now + settle, earliest_));
    }

    // A saturated queue can leave the same ticket outstanding for a long time.
    // Never spend it on an idle pass after the source or the budget has changed.
    void defer(Time now)
    {
        if (now >= expires_) reset();
        else due_ = std::min(expires_, std::min(now + Ms(25), deadline() > now ? deadline() : Time::max()));
    }

    bool select(Time now, Words changedMain, Words pendingColor, const VideoCaptureRate* rate, unsigned bps)
    {
        if (now < (changedMain.empty() ? idleDeadline() : deadline())) return false;
        if (now >= expires_) {
            reset();
            return false;
        }
        const auto overhead = columns_ ? 8 + 8 * ((tiles_.size() + 31) / 32) : 0;
        const auto allowed = budget_.next(now, bps, overhead);
        if (allowed > now) {
            due_ = std::min(allowed, expires_);
            return false;
        }
        if (rate && (rate->budget.state == congestion::State::Drain
            || rate->budget.signal != congestion::CongestionSignal::None || rate->recovery)) {
            defer(now);
            return false;
        }
        selected_.assign((tiles_.size() + 31) / 32, 0);
        Time next = Time::max();
        bool any = false;
        for (std::size_t block = 0; block < tiles_.size(); ++block) {
            auto& tile = tiles_[block];
            if (tile.changed == Time::min()) continue;
            const auto word = block / 32;
            const auto mask = 1u << (block % 32);
            if (now - tile.changed >= lifetime || (!changedMain.empty() && (changedMain[word] & mask))) {
                tile = {};
                continue;
            }
            const auto ready = tile.ready;
            if (now < ready) {
                next = std::min(next, ready);
            } else if (!pendingColor.empty() && (pendingColor[word] & mask)) {
                next = std::min(next, now + Ms(16));
            } else {
                selected_[word] |= mask;
                any = true;
            }
        }
        if (any && blockSize_ && prepareWeights()) next = std::min(next, now + Ms(30));
        due_ = next;
        return any;
    }

    // With an auxiliary payload the whole auxiliary mask denotes valid color.
    // Flush all deferred color, never reinterpret invalidation bits as new pixels.
    void combine(EncodeFrameParams& params, Words pendingColor)
    {
        main_ = aux_ = selected_;
        for (std::size_t i = 0; i < selected_.size(); ++i) {
            if (!params.mainTiles.empty()) main_[i] |= params.mainTiles[i];
            if (!pendingColor.empty()) aux_[i] |= pendingColor[i];
        }
        params.mainTiles = main_;
        params.auxTiles = aux_;
        if (blockSize_) {
            params.roiBlocks = weights_.main();
            params.auxRoiBlocks = weights_.auxiliary();
        }
        params.sendAux = true;
    }

    void delivered(Time now, EncodeFrameResult& result, std::size_t cost, Time idleStarted = {})
    {
        if (idleStarted != Time{}) {
            lastIdleEnd_ = now;
            idleCost_ = std::chrono::ceil<Ms>(now - idleStarted);
        }
        budget_.record(now, cost);
        earliest_ = now + Ms(30);
        Time next = deadline();
        for (std::size_t i = 0; i < selected_.size(); ++i) {
            for (auto bits = selected_[i]; bits; bits &= bits - 1) {
                ++result.refinedBlocks;
                auto& tile = tiles_[32 * i + std::countr_zero(bits)];
                if (secondPass_ && now + settle < tile.changed + lifetime) {
                    tile.ready = now + settle;
                    next = std::min(next, tile.ready);
                } else tile = {};
            }
        }
        secondPass_ = false;
        due_ = std::max(next, earliest_);
    }

private:
    void clearTiles()
    {
        tiles_.clear();
        due_ = Time::max();
    }

    // Return true when other stable tiles must wait for a later pass.
    bool prepareWeights()
    {
        const auto rows = static_cast<unsigned>(tiles_.size() / columns_);
        const auto fits = [&] {
            return weights_.build(selected_, columns_ * 16, rows * 16, blockSize_, maxRectangles_);
        };
        if (fits()) return false;
        collectTileRectangles(columns_, rows, [&](unsigned block) {
            return selected_[block / 32] & (1u << (block % 32));
        }, tiles_.size(), ranges_);
        // Retain exact desktop rectangles, preferring older and larger runs.
        const auto priority = [&](TileRectangle r) {
            return std::pair{tiles_[r.top * columns_ + r.left].changed, -(r.right - r.left) * (r.bottom - r.top)};
        };
        auto count = std::min<std::size_t>(ranges_.size(), std::max(1u, maxRectangles_ / 2));
        std::ranges::partial_sort(ranges_, ranges_.begin() + count, {}, priority);
        for (;;) {
            std::ranges::fill(selected_, 0u);
            for (const auto& r : std::span(ranges_).first(count)) {
                for (unsigned y = r.top; y < r.bottom; ++y)
                    for (unsigned x = r.left; x < r.right; ++x) {
                        const unsigned bit = y * columns_ + x;
                        selected_[bit / 32] |= 1u << (bit % 32);
                    }
            }
            // A single desktop rectangle projects onto at most two color spans.
            if (fits()) break;
            if (count <= 1) throw std::logic_error("Insufficient paired ROI capacity");
            count /= 2;
        }
        return true;
    }
};
}
