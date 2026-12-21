export module kivovik.audio;

export import :pcm;
export import :resampler;
export import :encoder;
export import :decoder;
import std;

export namespace kivovik::audio {
struct DeviceChanged : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct DeviceStats {
    PcmFormat format;
    std::uint64_t deviceFrames{};
    std::uint64_t silentFrames{};
    std::uint64_t discontinuities{};
    bool firstPacketDiscontinuous{};
};

// Synchronous, on the calling worker. Capture lends a frame until the callback
// returns. Playback requests the next frame without blocking, false drains it.
DeviceStats captureLoopback(std::stop_token stop, const std::function<void(const Frame&)>& consume);
DeviceStats play(std::stop_token stop, const std::function<bool(Frame&)>& supply);

// Device callbacks can outlive the session during asynchronous shutdown.
// Own any captured state and stop using the frame callback before returning.
struct Devices {
    std::function<decltype(captureLoopback)> capture = captureLoopback;
    std::function<decltype(play)> render = play;
};
}
