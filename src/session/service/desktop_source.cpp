module kivovik.session:desktop_source;

import kivovik.session;
import kivovik.sign_in;
import std;

namespace kivovik {
class DesktopSource {
public:
    sign_in::DesktopClient client;

    bool active() const { return active_; }
    bool usesWorker() const { return active_ || client.managed(); }

    bool update()
    {
        const bool now = client.active();
        const auto revision = client.generation();
        if (now == active_ && revision == revision_) return false;
        revision_ = revision;
        client.reset();
        active_ = now;
        return true;
    }

    void reset()
    {
        client.reset();
        active_ = false;
        revision_ = 0;
    }

    VideoCapabilities capabilities(std::string& error)
    {
        VideoCapabilities caps;
        try {
            caps = client.capabilities(error);
        } catch (const std::exception& failure) {
            error = failure.what();
            caps.canRenderLocalCursor = false;
            caps.canSelectVideoEncryption = false;
            caps.softwareCodecs = 0;
        }
        caps.signInOnly = active() || (!caps.softwareCodecs && !caps.hardwareCodecs);
        return caps;
    }

    std::optional<EncodedVideoFrame> capture(VideoSettings settings, const VideoCaptureRate& rate,
                                              bool encrypted, std::optional<CapturePickup>& pickup)
    {
        if (active()) {
            if (!encrypted) throw std::runtime_error("Windows 登录画面需要加密视频。");
            // The lock screen is verified on the primary monitor only. Resume the user's tab after unlock.
            settings.screen = {};
        }
        return client.capture(settings, rate, pickup);
    }

private:
    bool active_ = false;
    std::uint32_t revision_{};
};
}
