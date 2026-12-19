export module kivovik.audio_transport:adaptation;

import std;
import kivovik.audio;
import :feedback;

export namespace kivovik::audio {
struct Allocation {
    Quality quality = Quality::standard;
    unsigned parity = 0;
    bool operator==(const Allocation&) const = default;
};

// Session thread only. One update per fresh cumulative receiver report.
class Adaptation {
public:
    Allocation update(const Report& report, Allocation current, Quality preference,
                      bool congested, bool canIncrease);
    void reset();
private:
    Report start_{}, previous_{};
    unsigned lossWindows_{}, burstWindows_{}, cleanWindows_{}, pressureWindows_{}, lateWindows_{};
};
}
