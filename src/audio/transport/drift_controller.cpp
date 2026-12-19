module kivovik.audio_transport:drift_controller;

import std;

namespace kivovik::audio {
// Called once per 5 ms device block. Positive compensation produces more
// output samples and moves the read cursor away from the network frontier.
class DriftController {
    double sum_{}, bias_{};
    unsigned count_{};
    int ppm_{};
    unsigned settlingBlocks_{};

public:
    void rebuffer()
    {
        *this = {};
        settlingBlocks_ = 30 * 200;
    }

    int update(double bufferedMs, int targetMs)
    {
        sum_ += std::clamp(bufferedMs, 0., 80.);
        if (settlingBlocks_) {
            --settlingBlocks_;
            targetMs = std::max(40, targetMs);
        }
        if (++count_ != 200) return ppm_;
        const auto error = targetMs - sum_ / count_;
        count_ = 0;
        sum_ = 0;
        // Limit the effect of short stalls and bound the integral during loss.
        bias_ = std::clamp(bias_ + 9. * std::clamp(error, -4., 4.), -1500., 1500.);
        const auto desired = std::clamp(int(std::lround(160. * error + bias_)), -2000, 2000);
        ppm_ += std::clamp(desired - ppm_, -300, 300);
        return ppm_;
    }
};
}
