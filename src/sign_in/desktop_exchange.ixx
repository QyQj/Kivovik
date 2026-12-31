export module kivovik.desktop_exchange;
export import kivovik.pointer_publication;

import std;
import kivovik.host_ipc;
import kivovik.input;
import kivovik.video;
import kivovik.audio;

export namespace kivovik::host {
enum class Operation : std::uint32_t { capabilities, capture, output, suspend, pause, checkDesktop, screens, selectScreen };
enum class Signal : std::uint32_t { capture, reply, output, input, applied, audio, count };

// Only fixed-size value types cross processes. GPU objects and encoder
// references never leave the worker that created them.
struct Request {
    Operation operation{};
    DisplayResolution display{};
    std::uint32_t bitrate{}, targetBitrate{};
    int frameRate{}, captureRate{}, minQp{};
    std::uint32_t codec{}, preference{}, captureBackend{};
    std::uint32_t chroma{}, native444{}, roi{}, refresh{}, retryHardware{};
    // Split existing 32-bit flags so legacy workers keep the same shared-memory offsets.
    std::uint16_t regional{}, preserveEncodeFrames{};
    std::uint32_t localCursor{};
    VideoRecovery recovery{};
    double pendingMs{};
    congestion::RateDecision budget{};
};

struct Reply {
    std::uint32_t accepted{}, payloadSize{}, slot{};
    DisplayResolution size{};
    std::uint32_t hardware{}, software{}, paired{}, dxgi{}, wgc{}, h264Roi{}, hevcRoi{}, native444Codecs{}, virtualDisplay{};
    std::uint32_t codec{}, keyFrame{}, streamStart{}, chroma{}, encodeTimeUs{}, localCursor{};
    int frameRate{};
    DisplayResolution source{};
    std::uint32_t lowestTier{}, usedMainReference{}, ltrRecovery{};
    std::uint16_t hasBudget{}, canSelectEncodeSkipping{};
    int markedLtrSlot{-1};
    std::uint64_t ltrToken{};
    congestion::RateDecision budget{};
    bool picked{}, hasStats{}, newImage{}, hasTiming{};
    CapturePickup pickup{};
    CapturePipelineStats stats{};
    PipelineFrameTiming timing{};
    std::array<char, 256> error{};

    void writePipelineTiming(const EncodedVideoFrame& frame)
    {
        if (!frame.pipelineTiming) return;
        hasTiming = true;
        timing = *frame.pipelineTiming;
        // Pipeline output has no pickup event. Use its existing interval slot without changing the shared layout.
        if (!picked && frame.timing.host) pickup.sourceGapMs = frame.timing.host->sourceGapMs;
    }

    void readPipelineTiming(EncodedVideoFrame& frame) const
    {
        if (!hasTiming) return;
        frame.pipelineTiming = timing;
        if (!picked) frame.timing.host.emplace().sourceGapMs = std::max(0, pickup.sourceGapMs);
    }
};

inline constexpr std::uint32_t maxModes = 128;
// Each queue has exactly one producer and one consumer. Release a slot only
// after copying it, so a slow reader cannot see a partially overwritten record.
template<class T, unsigned Count>
struct Ring {
    static_assert(std::has_single_bit(Count) && std::is_trivially_copyable_v<T>);
    std::atomic_uint32_t write{}, read{};
    std::array<T, Count> slots;

    unsigned pending() const { return write.load() - read.load(); }
    bool push(const T& value)
    {
        const auto i = write.load(std::memory_order_relaxed);
        if (i - read.load(std::memory_order_acquire) >= Count) return false;
        slots[i % Count] = value;
        write.store(i + 1, std::memory_order_release);
        return true;
    }
    bool pop(T& value)
    {
        const auto i = read.load(std::memory_order_relaxed);
        if (i == write.load(std::memory_order_acquire)) return false;
        value = slots[i % Count];
        read.store(i + 1, std::memory_order_release);
        return true;
    }
};

struct CursorReport {
    int width{}, height{}, hotX{}, hotY{};
    bool systemArrow{};
    std::array<std::uint32_t, maxCursorDimension * maxCursorDimension> pixels;
};

enum class DesktopTarget : std::uint32_t { none, user, wallpaper, winlogon };
constexpr bool signInInputReady(DesktopTarget active, DesktopTarget requested, DesktopTarget checked, DesktopTarget visible)
{
    return (active == DesktopTarget::wallpaper || active == DesktopTarget::winlogon)
        && active == requested && active == checked && active == visible;
}

// The sign-in worker uses DXGI (or a fresh GDI copy). A cursor-only DXGI
// update can have a pickup and a new texture without any new desktop pixels.
constexpr bool newDesktopImage(const Reply& reply)
{
    if (reply.hasTiming) return !reply.timing.reused && reply.timing.accumulatedFrames != 0;
    return reply.newImage && (!reply.picked || reply.pickup.accumulatedFrames != 0);
}

constexpr bool currentUserFrame(const Reply& reply, std::chrono::steady_clock::time_point userSince, bool first)
{
    if (reply.hasTiming && reply.timing.acquired < userSince) return false;
    if (!reply.hasTiming && reply.picked && reply.pickup.pickedAt < userSince) return false;
    return !first || (reply.keyFrame && newDesktopImage(reply));
}

constexpr bool canResumeUserDesktop(Desktop role, DesktopTarget target, bool sameSession, bool closing)
{
    return role == Desktop::user && target == DesktopTarget::user && sameSession && !closing;
}

struct DesktopNotice {
    std::chrono::steady_clock::time_point changed;
    DesktopTarget target;
    unsigned error{};
};

struct DesktopData {
    std::atomic<ProcessId> worker{};
    ProcessId stream{};
    std::uint32_t session{};
    // Only the stream can promote a verified sign-in worker, never the reverse.
    std::atomic_bool user{};
    std::atomic_bool closing{}, ready{}, presented{};
    Reply trayOffer{};
    Ring<DxgiObservation, 256> dxgi;
    std::atomic_uint32_t skippedDxgi{};
    // The dispatch thread publishes a desktop only after validating the active session.
    std::atomic<DesktopTarget> target{};
    std::atomic<DesktopTarget> visibleTarget{};
    Ring<DesktopNotice, 16> desktops;
    std::atomic_uint64_t tick{};
    std::atomic_uint32_t requestId{}, responseId{};
    SessionEncoders encoders{};
    Request request;
    Reply reply;
    // The request/reply sequence gives modes, the screen list and a selection exclusive use of this buffer.
    std::array<DisplayResolution, maxModes> modes;
    std::atomic_uint32_t produced{}, consumed{};
    std::array<std::array<std::byte, maxDesktopFrameBytes>, 2> video;
    std::atomic_uint32_t inputId{}, appliedId{};
    DesktopTarget inputTarget{};
    InputEvent input{};
    std::uint32_t pointerFormat{}; // Previously reserved. All subsequent offsets stay unchanged.
    bool accepted{};
    bool supportsScreens{}; // Zero-filled padding in older workers.
    std::atomic_uint32_t playbackError{};
    std::atomic_bool survey{}, cursorEnabled{}, systemArrow{};
    std::atomic_uint32_t cursorId{};
    std::atomic_bool pointerVisible{};
    std::atomic_int32_t pointerX{}, pointerY{};
    CursorReport cursor;
    std::atomic_bool recording{}, audioFailed{};
    Ring<audio::Frame, 32> audio;
    MouseInjection injection;
};

static_assert(std::is_trivially_copyable_v<ScreenInfo> && std::is_trivially_copyable_v<ScreenId>
    && sizeof(ScreenInfo) * maxPhysicalScreens <= sizeof(DesktopData::modes));
static_assert(std::is_trivially_copyable_v<Request> && std::is_trivially_copyable_v<Reply>);

class DesktopExchange {
public:
    DesktopExchange(std::wstring_view name, bool create, bool tray = false);
    ~DesktopExchange();
    DesktopData& state() const { return *static_cast<DesktopData*>(region_.data()); }
    PointerPublication* pointers() const
    {
        return pointers_ ? static_cast<PointerPublication*>(pointers_->data()) : nullptr;
    }
    void* event(Signal signal) const;
    void signal(Signal signal) const;
    bool wait(Signal signal, unsigned timeoutMs) const;
    void close();
    static std::shared_ptr<DesktopExchange> join(std::wstring_view name, bool user);
private:
    SharedRegion region_;
    std::optional<SharedRegion> pointers_;
    struct Events;
    std::unique_ptr<Events> events_;
};
}
