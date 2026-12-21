export module kivovik.input;

import std;

export namespace kivovik {
enum class InputKind : std::uint32_t {
    acquire = 1, acquired, release, released,
    chooseMode, modeChanged,
    absoluteMove, relativeMove, keyDown, keyUp, buttonDown, buttonUp, wheel
};

inline constexpr std::int32_t maxRelativeMoveCounts = 65535;

enum class MouseMode : std::int32_t { automatic, desktop, game };
enum class MouseButton : std::int32_t { left = 1, right, middle, back, forward };

enum class InputReleaseReason : std::int32_t { requested, playbackRejected, transportFailed };

struct InputEvent {
    InputKind kind;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::uint32_t modeGeneration = 0;
};

using InputMasterKey = std::array<std::uint8_t, 60>;

class InputLink {
public:
    InputLink();
    ~InputLink();

    std::uint16_t open(std::string_view localIpv4, std::string_view peerIpv4, const InputMasterKey& keys, bool host);
    void setPeerPort(std::uint16_t port);
    // After open, the input worker delivers buffered and subsequent events to this handler.
    void setReceiveHandler(std::function<void(InputEvent)> receive);
    bool isFlushTimerActive() const;
    bool hasFailed() const;
    void close();
    bool send(InputEvent event);
    bool service(const std::function<void(InputEvent)>& receive);

private:
    struct Impl;
    std::atomic<std::shared_ptr<Impl>> impl;
};

class Playback {
public:
    using Submit = std::function<bool(InputEvent)>;

    explicit Playback(Submit submit = {});
    ~Playback();
    Playback(const Playback&) = delete;
    Playback& operator=(const Playback&) = delete;

    bool apply(InputEvent event);
    bool releaseAll();

private:
    Submit submit;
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
};

constexpr bool validCursorGeometry(int width, int height, int hotX, int hotY)
{
    return width > 0 && width <= maxCursorDimension && height > 0 && height <= maxCursorDimension
        && hotX >= 0 && hotX < width && hotY >= 0 && hotY < height;
}

std::optional<PointerState> observePointer();
std::optional<CursorAppearance> cursorChange(std::uintptr_t& lastHandle);
bool foregroundRequiresHigherIntegrity();
}
