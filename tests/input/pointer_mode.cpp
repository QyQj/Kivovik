module kivovik.tests;
import std;
import kivovik.input;
import kivovik.pointer_mode;
import kivovik.pointer_publication;

namespace kivovik::tests {
void checkAutomaticPointerMode()
{
    using enum MouseMode;
    using namespace std::chrono_literals;
    using Time = std::chrono::steady_clock::time_point;
    PointerModeDetector detector;
    PointerActivity activity;
    PointerState p;
    auto mode = desktop;
    const Time start{5s};
    const auto reset = [&] {
        mode = desktop;
        detector.reset(start);
        activity = {};
        p = {.sampled = start, .layout = {{0, 0, 1920, 1080}, {-1920, 0, 1920, 1080}},
            .position = {960, 540}, .clip = {-1920, 0, 1920, 1080}, .handle = 2,
            .mouse = MouseEvidence::local, .visible = true};
    };
    const auto step = [&](int ms, bool visible = false) {
        p.sampled = start + std::chrono::milliseconds(ms);
        ++p.sequence;
        p.visible = visible;
        mode = detector.sample(mode, p, activity, p.sampled);
        return mode;
    };
    const auto press = [&](int ms, bool down = true) {
        activity.rightChanged = start + std::chrono::milliseconds(ms);
        activity.rightDown = down;
    };
    reset();
    press(4);
    require(!detector.pollAfterPress(activity, start, start + 3ms, false)
        && detector.pollAfterPress(activity, start, start + 8ms, false)
        && !detector.pollAfterPress(activity, start + 8ms, start + 16ms, false),
        "Advance just the first direct observation after a confirmed press");
    require(detector.pollAfterPress(activity, start + 56ms, start + 67ms, true)
        && !detector.pollAfterPress(activity, start + 56ms, start + 68ms, true),
        "Look for fresh worker publications only during the initial right turn");
    detector.reset(start + 5ms);
    require(!detector.pollAfterPress(activity, start, start + 8ms, true),
        "Ignore presses from the previous capture");
    press(7, false);
    require(!detector.pollAfterPress(activity, start, start + 8ms, false)
        && !detector.pollAfterPress(activity, start, start + 8ms, true),
        "Stop early polling immediately on release");
    reset();
    host::PointerPublication channel;
    require(!channel.read(), "An uninitialized worker pointer is not hidden");
    channel.reportsInput = true;
    require(!channel.supportsLockKeys, "Legacy injection reports do not imply worker lock synchronization");
    channel.supportsLockKeys = true;
    ++channel.inputEpoch;
    require(channel.supportsLockKeys && channel.inputEpoch == 1, "The worker capability survives a new input grant");
    channel.publish(p);
    const auto first = channel.read();
    require(first && first->sampled == start && first->visible && first->layout == p.layout && first->sequence,
        "Read a complete pointer and virtual layout from a worker");
    channel.publish({});
    require(!channel.read(), "A failed cursor read must not leave a stale sample");
    step(0, true);
    press(5);
    require(step(16) == desktop, "Do not commit a single hide");
    require(detector.sample(mode, p, activity, start + 24ms) == desktop
        && detector.sample(mode, {}, activity, start + 30ms) == desktop, "Repeated or failed reads add no evidence");
    require(step(32) == game, "Confirm a right turn on two distinct hidden samples");
    press(34, false);
    require(step(48) == game, "Right release does not exit a captured game");
    for (int i = 1; i <= 4; ++i)
        require(step(48 + i * 16, true) == (i < 4 ? game : desktop), "Require four visible samples to exit");
    reset();
    step(0, true);
    press(5);
    step(16);
    press(22, false);
    require(step(32) == desktop, "Cancel a fast turn if the button was released");
    reset();
    step(0, true);
    press(36);
    p.sampled = start + 32ms;
    p.visible = false;
    ++p.sequence;
    require(detector.sample(mode, p, activity, start + 40ms) == desktop,
        "A delayed worker sample predating a press cannot arm the fast path");
    for (int i = 48; i <= 480; i += 16)
        require(step(i) == desktop, "A previously hidden cursor or idle player is not a new right turn");
    for (int i = 496; i <= 640; i += 16)
        require(step(i, true) == desktop, "Keep normal right dragging in desktop mode");
    for (const auto evidence : {MouseEvidence::unknown, MouseEvidence::absent}) {
        reset();
        step(0, true);
        press(1);
        require(step(16) == desktop, "A single hidden sample is insufficient");
        p.mouse = evidence;
        require(step(32) == game, "Device changes do not cancel a remote right turn");

        reset();
        p.mouse = evidence;
        step(0, true);
        press(1);
        require(step(16) == desktop && step(32) == game,
            "Right press followed by hiding needs neither a physical mouse nor a cursor lock");

        reset();
        p.mouse = evidence;
        step(0, true);
        require(step(16) == desktop, "Hiding alone is not a right turn");
        press(20);
        for (int i = 32; i <= 336; i += 16)
            require(step(i) == desktop, "An already hidden cursor is not a new right turn");
        p.clip = {960, 540, 961, 541};
        require(step(352) == desktop && step(368) == game, "Explicit lock allows a turn without a physical mouse");
        p.suppressed = true;
        require(step(384) == desktop, "Pen and touch suppression cancel game input");
        p.suppressed = false;
        p.position.x = -30;
        require(step(400) == desktop && step(416) == desktop, "Ignore off-screen samples");
    }

    reset();
    p.clip = {928, 508, 992, 572};
    for (int i = 0; i < 200; i += 16) require(step(i) == desktop, "Wait for a sustained lock");
    require(step(208) == game, "Ordinary lock enters after 200 ms");
    reset();
    p.clip = {960, 540, 961, 541};
    p.shell = true;
    for (int i = 0; i < 320; i += 16) require(step(i) == desktop, "Do not infer a game from the shell");
    p.shell = false;
    step(320);
    step(336);
    require(step(560) == desktop, "Clear the lock timer across a sample outage");

    for (int scenario = 0; scenario < 4; ++scenario) {
        reset();
        p.mouse = MouseEvidence::unknown;
        if (scenario == 1) activity.lastKey = start;
        if (scenario == 2) p.position.x = 0;
        step(0);
        for (int i = 16; i <= 304; i += 16) {
            activity.distance += 5;
            activity.lastMove = start + std::chrono::milliseconds(i);
            if (scenario == 3) p.position.x = i == 80 ? 992 : 960;
            require(step(i) == (!scenario && i >= 272 ? game : desktop),
                "Recenter needs repeated motion, no typing, no edge and bounded maximum offset");
        }
    }
    reset();
    step(0);
    for (int i = 16; i <= 320; i += 16) {
        if (i <= 176) {
            activity.distance += 8;
            activity.lastMove = start + std::chrono::milliseconds(i);
        }
        require(step(i) == desktop, "Idle samples cannot extend a short movement into a sustained recenter");
    }

    // A game can hide the pointer at the clicked position before warping it to its own center.
    reset();
    p.mouse = MouseEvidence::absent;
    p.position = {350, 300};
    step(0);
    for (int i = 16; i <= 448; i += 16) {
        activity.distance += 4;
        activity.lastMove = start + std::chrono::milliseconds(i);
        if (i == 176) p.position = {960, 540};
        require(step(i) == (i < 448 ? desktop : game),
            "Require a fresh full movement interval at the new center after a hidden warp");
    }

    reset();
    step(0, true);
    press(1);
    step(16);
    ++p.sequence;
    p.sampled = start + 32ms;
    require(detector.sample(mode, p, activity, start + 200ms) == desktop, "Ignore stale cross-process samples");

    bool skip = true;
    Playback routed;
    routed.setSignInRoute([&](InputEvent, MouseInjection& result) -> std::optional<bool> {
        result.skipped = skip;
        return true;
    });
    const InputEvent down{InputKind::buttonDown, std::to_underlying(MouseButton::right)};
    require(routed.apply(down) && !routed.activity().rightDown, "Skipped worker input grants no button evidence");
    skip = false;
    require(routed.apply(down) && routed.activity().rightDown, "A later acknowledged press still counts");
    skip = true;
    require(routed.apply({InputKind::buttonUp, down.x}) && !routed.activity().rightDown,
        "A discarded release must invalidate old button evidence");

    bool accept = false;
    Playback playback([&](InputEvent) { return accept; });
    require(!playback.apply(down) && !playback.activity().rightDown, "Rejected right input is not evidence");
    accept = true;
    require(playback.apply(down) && playback.activity().rightDown, "Record applied remote button state");
    require(playback.apply({InputKind::keyDown, 30}) && playback.activity().lastKey != Time{}, "Record typing time");
    require(playback.releaseAll() && !playback.activity().rightDown && playback.activity().lastKey == Time{},
        "Release clears input evidence and old targets");
    if (const auto observed = observePointer(true)) {
        const auto evidence = observed->mouse == MouseEvidence::local ? "local"
            : observed->mouse == MouseEvidence::absent ? "absent" : "unknown";
        require(observed->layout.valid() && observed->sequence, "Read a valid desktop sample");
        std::cout << "Windows pointer evidence=" << evidence << ", suppressed=" << observed->suppressed
                  << ", inside=" << observed->inside() << '\n';
    }
    std::cout << "Automatic mouse: worker samples, 2/4 transitions, 200 ms lock, recenter and suppression passed.\n";
}
}
