export module kivovik.input;

import std;

export namespace kivovik {
enum class InputKind : std::uint32_t {
    acquire = 1, acquired, release, released,
    chooseMode, modeChanged,
    absoluteMove, relativeMove, keyDown, keyUp, buttonDown, buttonUp, wheel,
    cursorDelta, rawTurn // Local playback only. The wire accepts input events through wheel.
};

inline constexpr std::int32_t maxRelativeMoveCounts = 65535;

enum class MouseMode : std::int32_t { automatic, desktop, game };
enum class GameTurnMode : std::int32_t { controllerCurve = 2, raw = 3 };
inline constexpr auto defaultGameTurnMode = GameTurnMode::raw;
enum class MouseButton : std::int32_t { left = 1, right, middle, back, forward };

enum class InputReleaseReason : std::int32_t { requested, playbackRejected, transportFailed };

struct InputEvent {
    InputKind kind;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t modeGeneration = 0;
};

struct ReceivedInput : InputEvent {
    std::chrono::steady_clock::time_point queuedAt;
    std::uint32_t rxSeq{};
};

struct RawMouseSample {
    std::chrono::steady_clock::time_point captured{};
    std::int32_t dx{}, dy{};
    std::uint32_t messageMs{};
};

struct MousePacket {
    enum class Stage { raw, tx, repeat, rx, fence };
    Stage stage;
    std::chrono::steady_clock::time_point at;
    std::uint32_t generation{}, seq{};
    std::int32_t dx{}, dy{};
    RawMouseSample raw{};
    int error{};
};

using MousePacketHandler = std::function<void(const MousePacket&)>;

using InputMasterKey = std::array<std::uint8_t, 60>;

class InputLink {
public:
    InputLink();
    ~InputLink();

    std::uint16_t open(std::string_view localIpv4, std::string_view peerIpv4, const InputMasterKey& keys, bool host,
                       MousePacketHandler trace = {});
    void setPeerPort(std::uint16_t port, bool desktopPositions = false, bool cursorTurnFences = false);
    // On the host, one playback thread delivers all events in receive order.
    void setReceiveHandler(std::function<void(ReceivedInput)> receive);
    void discardDesktopInput(std::uint32_t firstGeneration);
    bool isFlushTimerActive() const;
    int takeMaxQueueWaitUs();
    bool hasFailed() const;
    void close();
    bool send(InputEvent event, RawMouseSample raw = {});
    bool service(const std::function<void(InputEvent)>& receive);

private:
    struct Impl;
    std::atomic<std::shared_ptr<Impl>> impl;
};

// Aim at the center of a physical pixel. Rounding to its left edge can lose a
// one-pixel move on every report when the next origin is read from Windows.
constexpr std::optional<std::int32_t> cursorTurnCoordinate(int origin, int delta, int extent)
{
    if (extent <= 0) return {};
    const auto pixel = std::clamp<std::int64_t>(std::int64_t{origin} + delta, 0, extent - 1);
    return static_cast<std::int32_t>(((2 * pixel + 1) * 32768) / extent);
}

struct MouseInjection {
    std::chrono::steady_clock::time_point started{};
    std::int64_t costUs{};
    std::int32_t dx{}, dy{};
    InputKind kind{};
    std::uint32_t count{}, sent{};
};

class Playback {
public:
    using Submit = std::function<bool(InputEvent)>;
    using Route = std::function<std::optional<bool>(InputEvent, MouseInjection&)>;

    explicit Playback(Submit submit = {});
    ~Playback();
    Playback(const Playback&) = delete;
    Playback& operator=(const Playback&) = delete;

    void setSignInRoute(Route route) { signIn = std::move(route); }
    bool apply(InputEvent event, std::optional<GameTurnMode> turnMode = {});
    const MouseInjection& lastInjection() const { return injection; }
    bool releaseAll();
    bool leftDown() const { return buttons.contains(std::to_underlying(MouseButton::left)); }

private:
    MouseInjection injection;
    Submit submit;
    Route signIn;
    std::set<std::int32_t> keys;
    std::set<std::int32_t> buttons;
};

struct PointerState {
    bool visible;
    std::int32_t horizontalPosition;
    std::int32_t verticalPosition;
};

constexpr MouseMode mouseModeForPointer(MouseMode requested, const std::optional<PointerState>& pointer, MouseMode current)
{
    if (requested != MouseMode::automatic) return requested;
    if (!pointer) return current;
    return pointer->visible ? MouseMode::desktop : MouseMode::game;
}

inline constexpr int maxCursorDimension = 256;

struct CursorAppearance {
    int width = 0;
    int height = 0;
    int hotX = 0;
    int hotY = 0;
    std::vector<std::uint32_t> premultipliedArgb;
    bool systemArrow = false;
};

constexpr bool validCursorGeometry(int width, int height, int hotX, int hotY)
{
    return width > 0 && width <= maxCursorDimension && height > 0 && height <= maxCursorDimension
        && hotX >= 0 && hotX < width && hotY >= 0 && hotY < height;
}

std::optional<PointerState> observePointer();
std::optional<CursorAppearance> cursorChange(std::uintptr_t& lastHandle, bool useSystemArrow);
bool foregroundRequiresHigherIntegrity();
}
