export module kivovik.sign_in;

import std;
import kivovik.input;
import kivovik.video;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
import kivovik.audio;

export namespace kivovik::sign_in {
enum class SessionState { unavailable, unlocked, locked, disconnected, welcome };

bool bootOwner();
std::expected<bool, std::uint32_t> bootStatus();
bool bootEnabled();
bool localConnectionsOnly();
std::optional<std::uint32_t> bootTarget();
bool displayConsole(std::uint32_t session);
SessionState stateOf(std::uint32_t session);
std::uint32_t currentSession();

class DesktopClient {
public:
    DesktopClient();
    ~DesktopClient();
    void bind(std::shared_ptr<host::ConnectionLink> link);
    void switchTo(std::shared_ptr<host::DesktopExchange> next, std::uint32_t generation);
    void setTray(std::shared_ptr<host::DesktopExchange> tray);
    bool required();
    bool active() const;
    bool managed() const;
    std::uint32_t generation() const;
    void reset();
    void suspend();
    bool supportsLockKeys() const;
    std::optional<bool> input(InputEvent event, MouseInjection& injection);
    VideoCapabilities capabilities(std::string& diagnostics);
    std::optional<EncodedVideoFrame> capture(VideoSettings settings, const VideoCaptureRate& rate,
                                             std::optional<CapturePickup>& pickup);
    bool capturedNewImage() const;
    std::optional<CapturePipelineStats> pipelineStats() const;
    std::optional<PointerState> pointer(bool refreshDevices = false) const;
    void stopPointer() const;
    std::optional<CursorAppearance> cursor(std::uintptr_t& last, bool systemArrow) const;
    audio::Devices devices() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
