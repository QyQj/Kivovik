export module kivovik.session;

import std;
import kivovik.session_display;
import kivovik.host_ipc;
import kivovik.sign_in;
export import kivovik.discovery;
export import kivovik.input;
export import kivovik.files;
export import kivovik.video;
export import kivovik.audio;
export import :runtime;
export import :audio_sync;

namespace kivovik::session_detail { struct Context; }

export namespace kivovik {
enum class SessionState { idle, connecting, pairing, authorizing, negotiating, hosting, controlling };
enum class VideoReceiveState { inactive, connecting, ready };
enum class RecoveryStage { none, grace, waiting, reconnecting, restoring, expired };
enum class CaptureState { released, acquiring, captured, releasing };
enum class AuthorizationPolicy { automatic, explicitApproval, listener, stream, desktop };
enum class ListenScope { lan, loopback };
int runHostSettings(int argc, char** argv);

// May enumerate a large directory. Call from a file worker, never from the session loop.
FileListing listLocalFiles(const std::wstring& directory, bool openDesktop = false, bool includeLocations = false);

struct TrustedDevice {
    std::string id;
    std::wstring name;
    bool allowsControl;
};

inline constexpr int streamStallMs = 100;

inline int streamElapsedMs(std::chrono::steady_clock::time_point from, std::chrono::steady_clock::time_point to)
{
    if (from == std::chrono::steady_clock::time_point{}) return 0;
    return static_cast<int>(std::clamp<std::int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count(), 0, std::numeric_limits<int>::max()));
}

struct PresentationTiming {
    FrameTiming frame;
    int bytes = 0;
    int width = 0;
    int height = 0;
    bool keyFrame = false;
    bool hardwareEncode = false;
    bool hardwareDecode = false;
    int encodeMs = 0;
    int receiverQueueMs = 0;
    int guiPickupMs = 0;
    int decoderQueueMs = 0;
    int decodeWorkMs = 0;
    int uiWaitMs = 0;
    int outputGapMs = 0;
    int swapWaitMs = 0;
    std::int64_t skippedOutputFrames = 0;
    int pacingSkipped = 0;
    int pacingBacklogMs = 0;
    int presentationWaitMs = 0;
    int compressedWaitMs = 0;
    int readyWaitMs = 0;
    int queuedFrames = 0;
    std::uint32_t encodeUs = 0;
    std::uint32_t decodeUs = 0;
    std::string error;

    int confirmedSourceGapMs() const;
    std::string_view longestStage() const;
    std::string_view gapEvent() const;
};

std::wstring streamLogDirectory();

struct VideoDeviceInfo {
    int index;
    std::uint64_t luid;
    std::string vendor;
    std::wstring name;
    std::wstring backend;
    VideoSettings settings;

    void record(const std::string& traceId, bool encoder, std::string_view stage, std::string_view error = {}) const;
};

enum class ClipboardFormat : std::uint8_t { text = 1, png = 2, files = 3 };

struct ClipboardContent {
    ClipboardFormat format;
    std::string bytes;
    std::uint64_t revision = 0;
    // The host offers absolute local sources. Only their leaf names cross the wire.
    std::vector<std::wstring> files;
};

inline constexpr std::size_t maxClipboardTextBytes = 1024 * 1024;
inline constexpr std::size_t maxClipboardPngBytes = 32 * 1024 * 1024;

struct SessionStatus {
    SessionState state = SessionState::idle;
    RecoveryStage recovery = RecoveryStage::none;
    int reconnectAttempts = 0;
    int recoverySeconds = 0;
    bool waitingForUpgrade = false;
    CaptureState capture = CaptureState::released;
    bool listenEnabled = false;
    bool audioSharing = false;
    bool audioSupported = false;
    bool audioAllowed = false;
    bool audioRequested = false;
    bool audioActive = false;
    bool audioPlaying = false;
    bool mouseActive = false;
    bool keyboardActive = false;
    unsigned audioReservedBps = 0;
    bool adaptiveAudio = false;
    audio::Quality audioPreference = audio::Quality::standard;
    audio::Quality audioQuality = audio::Quality::standard;
    unsigned audioParity = 0;
    std::wstring audioMessage;
    std::shared_ptr<AudioSync> audioSync;
    std::optional<int> audioOffsetMs;
    int audioBufferMs{}, audioCorrectionPpm{};
    unsigned audioWireKbps{};
    std::uint64_t audioSettled{}, audioMissing{}, audioRecovered{}, audioPlcMs{}, audioLate{}, audioUnderruns{};
    bool directFiles = false;
    bool fileDragAvailable = false;
    FileDrag fileDrag;
    std::uint64_t clipboardSession = 0;
    std::uint64_t clipboardRevision = 0;
    std::wstring peerName;
    std::string peerId;
    std::string pairingCode;
    std::wstring message;
    std::wstring inputMessage;
    MouseMode mode = MouseMode::desktop;
    InputBackend mouseBackend = InputBackend::unknown;
    bool cursorTurnAvailable = true;
    bool rawTurnAvailable = true;
    std::uint32_t keyboardRevision = 0; // Invalidate queued keys on desktop resume even without LED feedback.
    bool syncLockKeys = false;
    VideoReceiveState videoReceiveState = VideoReceiveState::inactive;
    // Before the first settings result both peers use the original wire defaults.
    VideoSettings videoSettings{.capture = CaptureBackend::wgc};
    std::optional<VideoCapabilities> videoCapabilities;
    bool signInDesktop = false;
    std::wstring trayChannel;
    std::wstring signInError;
    bool videoEncrypted = true;
    bool initialVideoNegotiated = false;
    bool videoSettingsPending = false;
    std::uint32_t screenFirstFrame{};
    std::wstring videoSettingsMessage;
    std::optional<std::uint64_t> receivedVideoBitsPerSecond;
    std::optional<double> videoPacketLossPercent;
    std::optional<std::chrono::microseconds> videoRoundTrip;
    std::shared_ptr<const CursorAppearance> cursor;
    std::string traceId;
    std::string hostPhase;
    std::chrono::steady_clock::time_point hostSampleReceived{};
    std::uint32_t hostTargetBps = 0;
    std::uint32_t hostLimitBps = 0;
    std::uint32_t hostAudioReservedBps = 0;
    bool hostActive = false;
    int partialFrameBytes = 0;
    int expectedFrameBytes = 0;

    bool operator==(const SessionStatus&) const = default;
};

class Session {
public:
    explicit Session(std::wstring profile = L"default", Playback::Submit submit = {},
                     AuthorizationPolicy policy = AuthorizationPolicy::automatic,
                     std::optional<audio::Devices> devices = audio::Devices{},
                     std::function<std::wstring(int, int)> uploadDirectory = {});
    ~Session();

    const SessionStatus& status() const;
    const std::wstring& computerName() const;
    const std::string& deviceId() const;
    std::vector<TrustedDevice> trustedDevices() const;
    bool setUnattended(bool enabled);
    bool unattendedEnabled() const;
    const std::wstring& hostSettingMessage() const;
    bool usesHostService() const;

    bool setListening(bool enabled, std::uint16_t port = sessionPort, ListenScope scope = ListenScope::lan);
    void setAudioSharing(bool allow);
    void requestAudio(bool enabled);
    void selectAudioQuality(audio::Quality quality);
    void connect(Endpoint endpoint, std::string expectedDevice = {});
    void connect(Endpoint endpoint, std::string expectedDevice, VideoSettings initialSettings, bool automaticCodec = false);
    void confirmPairing(bool matches);
    void authorize(bool allow);
    void revoke(std::string_view deviceId);
    void forget(std::string_view deviceId);
    void disconnect();
    bool prepareUpgrade();
    void retryConnection();
    void confirmRecoveryFrame(std::string_view traceId, std::chrono::steady_clock::time_point receivedAt);

    bool sendClipboard(std::uint64_t session, ClipboardContent content);
    std::optional<ClipboardContent> takeClipboard();
    void previewFileDrag(std::uint64_t session, FileDrag preview);
    std::string pullFileDrag(std::uint64_t session, int x, int y);
    void offerFileDrag(std::string id, std::vector<std::wstring> paths);
    void endFileDrag(const std::string& id);
    bool startFiles(FileRequest request);
    void pauseFiles(bool paused);
    void cancelFiles();
    FileProgress fileProgress() const;

    void setSignInInput(Playback::Route route, std::function<bool()> required);
    void reportSignInError(std::string_view error);
    void acquireInput(GameTurnMode turnMode = defaultGameTurnMode);
    void releaseInput();
    void chooseMode(MouseMode mode);
    void sendInput(InputEvent event, RawMouseSample raw = {});
    void awaitDisplayDevice();
    void setDecoderCapabilities(std::uint32_t formats, HardwareDecoderCapabilities hardware = {});
    bool needsInitialCapabilities() const;
    void publishVideoCapabilities(VideoCapabilities capabilities);
    void requestVideoSettings(VideoSettings settings, bool retryHardware = false);
    void requestVideoEncryption(bool enabled);
    std::optional<VideoSettings> requestedVideoSettings() const;
    void resolveVideoSettings(bool applied, std::string error = {});
    void confirmVideoChroma(VideoCodec codec, bool chroma444, bool native444 = false, std::wstring error = {});
    void onDesktopFrame(std::function<void()> ready);
    void setVideoPaused(bool paused);
    bool takeVideoRefresh();
    unsigned captureBitrate(const VideoSettings& settings) const;
    VideoCaptureRate prepareCaptureRate(VideoSettings settings);
    bool invalidateVideoDecoder(std::string_view reason = "decoder_reset");
    bool readyForDesktopCapture(std::chrono::milliseconds captureTime) const;
    bool needsDesktopFrame() const;
    void sendDesktopFrame(const EncodedVideoFrame& frame);
    std::optional<EncodedVideoFrame> takeDesktopFrame();

    void reportPresentation(const PresentationTiming& timing, std::string_view event);
    void recordSignInSwap(std::string_view traceId, std::uint32_t frame, std::chrono::steady_clock::time_point at);
    void recordCapturePickup(const CapturePickup& pickup, CaptureBackend backend);
    void sampleStream(std::string_view hostState, int captureAgeMs, int emptyCaptures, int sessionLoopGapMs,
                      int mouseMessageAgeMs, std::optional<CapturePipelineStats> pipelineStats = {});
    void update();

private:
    friend class SessionLoop;
    std::shared_ptr<sign_in::SessionDisplay> sessionDisplay() const;
    void attachStream(sign_in::DesktopClient& client);
    void attachDesktop();
    std::uint32_t desktopGeneration() const;
    std::unique_ptr<session_detail::Context> impl;
};

struct SessionSnapshot {
    SessionStatus status;
    std::optional<EncodedVideoFrame> frame;
    std::string captureError;
    std::optional<VideoEncoder> videoEncoder;
    std::optional<ClipboardContent> clipboard;
};

struct CursorDisplay {
    std::string traceId;
    std::uintptr_t monitor = 0;
    double refreshHz = 0;
    bool inputCaptured = false;
    bool localCursor = false;
    bool fullscreen = false;
    std::string surfaceCursor;
    bool foreground = false;
    bool boostHeld = false;

    bool operator==(const CursorDisplay&) const = default;
};

class ControllerCursorMonitor {
public:
    ControllerCursorMonitor();
    ~ControllerCursorMonitor();
    void observe(CursorDisplay display);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

struct ControllerProgress {
    std::atomic<std::chrono::steady_clock::time_point> guiTick{};
    std::atomic<int> mouseMessageAgeMs{-1};
    std::atomic<std::int64_t> dispatchedFrame = 0;
    std::atomic<std::int64_t> decodingFrame = 0;
    std::atomic<std::int64_t> decodedFrame = 0;
    std::atomic<std::int64_t> submittedFrame = 0;
    std::atomic<std::int64_t> swappedFrame = 0;
};

class SessionService {
public:
    using Command = std::function<void(Session&)>;
    using FrameSource = std::function<std::optional<EncodedVideoFrame>(VideoSettings, VideoCaptureRate)>;

    explicit SessionService(std::wstring profile = L"default", Playback::Submit submit = {}, FrameSource source = {},
                            VideoCapabilities sourceCapabilities = {});
    SessionService(AuthorizationPolicy policy, std::wstring ticket);
    ~SessionService();

    const std::wstring& computerName() const;
    const std::string& deviceId() const;
    void sendInput(InputEvent event, RawMouseSample raw = {});
    void post(Command command);
    SessionStatus call(Command command);
    SessionSnapshot snapshot(bool receiveFrame = false);
    void onUpdate(std::function<void()> notify);
    SessionSnapshot takeUpdate();
    void requestDesktopFrame(bool receive);
    ControllerProgress& controllerProgress();

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
