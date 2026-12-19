module kivovik.audio;

import std;

namespace kivovik::audio {
void FrameAssembler::append(std::span<const float> stereo, const std::function<void(const Frame&)>& consume)
{
    if (stereo.size() % standardFormat.channels) throw std::invalid_argument("Incomplete stereo sample");
    while (!stereo.empty()) {
        const auto count = std::min(stereo.size(), frame_.samples.size() - used_);
        std::ranges::copy(stereo.first(count), frame_.samples.begin() + used_);
        used_ += count;
        stereo = stereo.subspan(count);
        if (used_ == frame_.samples.size()) {
            consume(frame_);
            frame_.firstSample += samplesPerChannel;
            used_ = 0;
        }
    }
}
}
