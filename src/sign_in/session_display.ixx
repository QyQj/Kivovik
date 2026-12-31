export module kivovik.session_display;

import std;
import kivovik.host_ipc;
import kivovik.video;

export namespace kivovik::sign_in {
// The service Worker holds the device across desktop Worker replacements.
class SessionDisplay {
public:
    explicit SessionDisplay(std::shared_ptr<host::ConnectionLink> link);
    bool attached() const;
    bool active(bool allowUpdate = false) const;
    bool matches(const VideoSettings& settings) const;
    void activate(const VideoSettings& settings);
    void cancel();
    void restore();

private:
    std::shared_ptr<host::ConnectionLink> link_;
    std::atomic_bool cancelled_{};
};
}
