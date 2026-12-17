module kivovik.stream_transport:replay;

import kivovik.stream_transport;

import std;

namespace kivovik::stream {
class ReplayWindow {
public:
    std::optional<std::uint64_t> preview(std::uint32_t seq32) const;
    void accept(std::uint64_t fullSeq);

private:
    std::optional<std::uint64_t> highest_;
    std::bitset<1024> received_;
};

std::optional<std::uint64_t> ReplayWindow::preview(std::uint32_t seq32) const
{
    if (!highest_) return seq32;
    const auto delta = wrappedDifference(seq32, static_cast<std::uint32_t>(*highest_));
    if (delta > 0) {
        if (std::numeric_limits<std::uint64_t>::max() - *highest_ < static_cast<std::uint32_t>(delta))
            return std::nullopt;
        return *highest_ + static_cast<std::uint32_t>(delta);
    }
    const auto age = static_cast<std::uint64_t>(-std::int64_t{delta});
    if (age > *highest_ || age >= received_.size() || received_[age]) return std::nullopt;
    return *highest_ - age;
}

void ReplayWindow::accept(std::uint64_t fullSeq)
{
    if (!highest_) {
        highest_ = fullSeq;
    } else if (fullSeq > *highest_) {
        const auto advance = fullSeq - *highest_;
        received_ <<= static_cast<std::size_t>(std::min<std::uint64_t>(advance, received_.size()));
        highest_ = fullSeq;
    }
    const auto age = *highest_ - fullSeq;
    if (age < received_.size()) received_.set(static_cast<std::size_t>(age));
}
}
