export module kivovik.session_display;

import std;
import kivovik.host_ipc;
import kivovik.video;

export namespace kivovik::sign_in {
// The stream requests a mode. Only the session broker starts the independent
// display owner. Replacing a capture worker does not release this request.
class SessionDisplay {
public:
    explicit SessionDisplay(std::shared_ptr<host::ConnectionLink> link);
    bool attached() const;
    bool active() const;
    bool matches(const VideoSettings& settings) const;
    void activate(const VideoSettings& settings);
    void cancel();
    void restore();

private:
    std::shared_ptr<host::ConnectionLink> link_;
    std::atomic_bool cancelled_{};
};

int holdSessionDisplay(std::wstring ticket);
}
