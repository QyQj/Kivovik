import std;
import kivovik.game_mouse_motion;
import kivovik.game_mouse_turn;
import kivovik.input;
import kivovik.tests;

namespace kivovik::tests {
namespace {
void checkCursorTurn()
{
    const auto target = [](int x, int dx, int width) {
        const auto absolute = cursorTurnCoordinate(x, dx, width);
        require(absolute && *absolute >= 0 && *absolute <= 65535, "Normalize a valid cursor target");
        return static_cast<int>(std::int64_t{*absolute} * width / 65536);
    };
    for (const int width : {1366, 1920, 2560, 3840}) {
        for (int x = 0; x < width; ++x) {
            for (const int dx : {-65535, -37, -1, 0, 1, 37, 65535})
                require(target(x, dx, width) == std::clamp(x + dx, 0, width - 1),
                        "Hit the requested physical pixel, including one-pixel steps and screen edges");
        }
    }
    require(!cursorTurnCoordinate(0, 1, 0), "Reject missing display geometry");
    int slow = 1280;
    for (int i = 0; i < 400; ++i) slow = target(slow, 1, 2560);
    require(slow == 1680 && target(1280, 400, 2560) == slow && target(1280, -400, 2560) == 880,
            "Use the latest cursor origin after recentering and keep fast and slow travel equal");

    std::vector<InputEvent> applied;
    Playback playback([&](InputEvent event) { applied.push_back(event); return true; });
    constexpr auto right = std::to_underlying(MouseButton::right);
    constexpr InputEvent delta{InputKind::relativeMove, 173, -29, 7};
    require(playback.apply(delta, GameTurnMode::controllerCurve) && applied.back().kind == InputKind::relativeMove
            && playback.apply({InputKind::buttonDown, right})
            && playback.apply(delta, GameTurnMode::controllerCurve) && applied.back().kind == InputKind::cursorDelta
            && applied.back().x == delta.x && applied.back().y == delta.y && applied.back().modeGeneration == 7,
            "Only route held right-button movement through cursor playback, without rescaling");
    require(playback.apply(delta, GameTurnMode::raw) && applied.back().kind == InputKind::rawTurn
            && applied.back().x == delta.x && applied.back().y == delta.y,
            "Keep right-drag counts intact for a single plain relative movement");
    require(playback.apply(delta) && applied.back().kind == InputKind::relativeMove
            && playback.apply({InputKind::absoluteMove, 100, 200}, GameTurnMode::controllerCurve) && applied.back().kind == InputKind::absoluteMove
            && playback.apply({InputKind::buttonUp, right}) && playback.apply(delta, GameTurnMode::controllerCurve)
            && applied.back().kind == InputKind::relativeMove, "Keep legacy, desktop and released movement intact");
    require(playback.apply(delta, GameTurnMode::raw) && applied.back().kind == InputKind::relativeMove,
            "Leave normal relative motion unchanged after release");
    require(!playback.apply({InputKind::cursorDelta, 12, 8}) && !playback.apply({InputKind::rawTurn, 12, 8}),
            "Disallow external playback-only events");
    Playback routed;
    routed.setSignInRoute([](InputEvent event, MouseInjection& result) -> std::optional<bool> {
        if (event.kind == InputKind::rawTurn)
            result = {std::chrono::steady_clock::now(), 17, event.x, event.y, event.kind, 1, 1};
        return true;
    });
    require(routed.apply({InputKind::buttonDown, right}) && routed.apply(delta, GameTurnMode::raw)
            && routed.lastInjection().dx == delta.x && routed.lastInjection().dy == delta.y
            && routed.lastInjection().costUs == 17 && routed.lastInjection().sent == 1,
            "Report the actual worker injection with the matching movement");
    require(routed.apply({InputKind::buttonUp, right}) && !routed.lastInjection().count,
            "Never reuse a movement timestamp on a skipped or non-movement event");
    std::cout << "Cursor turn: 400 single-pixel steps and one 400-pixel step both land at 1680.\n";
}

void checkRawMouseOrder()
{
    using namespace std::chrono_literals;
    constexpr InputEvent origin{InputKind::absoluteMove, 1234, 5678};
    const auto now = GameMouseTurn::Clock::now();
    GameMouseTurn gui;
    GameMouseTurn capture = gui;
    using Step = std::pair<InputKind, int>;
    std::vector<Step> steps;
    const auto report = [&](std::uint32_t ms, int dx, bool down, bool up) {
        capture.rawReport(down, up, {now + std::chrono::milliseconds(ms), dx, 0, ms},
            [&](InputKind kind) { steps.emplace_back(kind, 0); },
            [&](const RawMouseSample& raw) {
                steps.emplace_back(capture.pressed() ? InputKind::rawTurn : InputKind::relativeMove, raw.dx);
            });
    };

    report(10, 0, true, false);
    report(11, 18, false, false);
    report(12, -18, false, false);
    report(13, 0, false, true);
    report(14, 4, false, false);
    require(steps == std::vector<Step>{{InputKind::buttonDown, 0}, {InputKind::rawTurn, 18},
            {InputKind::rawTurn, -18}, {InputKind::buttonUp, 0}, {InputKind::relativeMove, 4}},
            "Finish a right turn and resume free motion before the GUI catches up");

    gui = capture;
    require(!gui.guiButton(MouseMode::desktop, true, origin, 10, now + 52ms)
            && !gui.guiButton(MouseMode::desktop, false, origin, 13, now + 53ms)
            && gui.guiButton(MouseMode::desktop, true, origin, 54, now + 54ms),
            "Reject queued game clicks after handoff but accept a fresh desktop press");
    gui.update(MouseMode::game);
    capture = gui;
    steps.clear();
    report(55, 3, true, false);
    report(56, 5, false, true);
    report(57, 9, false, false);
    report(58, -7, true, false);
    report(59, 0, false, true);
    require(steps == std::vector<Step>{{InputKind::rawTurn, 3}, {InputKind::rawTurn, 5},
            {InputKind::buttonUp, 0}, {InputKind::buttonDown, 0}, {InputKind::rawTurn, -7}, {InputKind::buttonUp, 0}},
            "Keep motion inside each drag and accept a new press during cursor restoration");
    gui = capture;
    const auto restored = gui.update(MouseMode::desktop);
    require(restored && restored->x == origin.x && restored->y == origin.y
            && !gui.update(MouseMode::desktop) && !gui.guiButton(MouseMode::desktop, false, origin, 59, now + 80ms),
            "A raw release restores the desktop press point exactly once");

    steps.clear();
    capture.reset();
    constexpr auto tick = std::numeric_limits<std::uint32_t>::max();
    report(tick, 8, true, true);
    report(tick, 0, false, true);
    require(steps == std::vector<Step>{{InputKind::buttonDown, 0}, {InputKind::rawTurn, 8}, {InputKind::buttonUp, 0}}
            && !capture.pressed(), "Dispatch a combined report once even if the release is repeated");
    gui = capture;
    require(!gui.guiButton(MouseMode::desktop, true, origin, tick - 1, now)
            && gui.guiButton(MouseMode::desktop, true, origin, 1, now),
            "Accept a new desktop press across the Windows message clock wrap");
    std::cout << "Raw mouse: delayed GUI, combined reports, handoff and cursor restoration passed.\n";
}

void checkGameMouseTurn()
{
    using namespace std::chrono_literals;
    GameMouseTurn turn;
    const auto now = GameMouseTurn::Clock::now();
    constexpr InputEvent press{InputKind::absoluteMove, 12456, 43210};
    const auto atPress = [&](const auto& position) {
        return position && position->kind == InputKind::absoluteMove && position->x == press.x && position->y == press.y;
    };
    turn.press(MouseMode::desktop, press);
    require(!turn.update(MouseMode::desktop) && !turn.anchor(), "Allow ordinary right drags to move freely");
    turn.release(now);
    require(!turn.update(MouseMode::desktop) && !turn.update(MouseMode::game) && !turn.anchor(),
            "Never warp a desktop drag or a subsequent unrelated game session");

    turn.press(MouseMode::desktop, press);
    require(!turn.update(MouseMode::game) && atPress(turn.anchor()), "Pin only a confirmed game turn");
    turn.release(now);
    require(!turn.update(MouseMode::game) && atPress(turn.anchor()) && turn.ignoreRelativeMove(now + 40ms),
            "Hold the press point while the host confirms the visible cursor");
    require(atPress(turn.update(MouseMode::desktop)) && !turn.anchor() && !turn.ignoreRelativeMove(now + 50ms)
            && !turn.update(MouseMode::desktop), "Restore the exact desktop press point once");

    turn.press(MouseMode::desktop, press);
    turn.update(MouseMode::game);
    require(!turn.update(MouseMode::desktop) && atPress(turn.anchor()), "Wait for release if visibility changes first");
    turn.release(now);
    require(atPress(turn.update(MouseMode::desktop)), "Restore after the release edge in desktop mode");

    turn.press(MouseMode::desktop, press);
    turn.update(MouseMode::game);
    turn.release(now);
    require(!turn.ignoreRelativeMove(now + 150ms), "Do not freeze a game that keeps the cursor hidden");
    turn.reset();
    require(!turn.anchor() && !turn.update(MouseMode::desktop), "Cancel a pending restore on capture loss");
    turn.press(MouseMode::game, press);
    turn.update(MouseMode::game);
    require(turn.pressed(), "Track the right button during a game turn");
    require(!turn.curveDelta({300, 80}) && turn.curveDelta({297, 91}) == std::pair{-3, 11},
            "Measure the physical pointer movement from the first sample");
    turn.resetCurve(GameMouseTurn::Position{1280, 720});
    require(!turn.curveDelta({1280, 720})
            && turn.curveDelta({1281, 719}) == std::pair{1, -1}, "Ignore local recentering");
    turn.release(now);
    require(!turn.pressed() && !turn.curveDelta({12, 15}), "Drop the pointer origin on release");
    require(!turn.ignoreRelativeMove(now) && !turn.update(MouseMode::desktop),
            "No stale desktop position when the press starts in game mode");
}
}

void checkGameMouseMotion()
{
    checkCursorTurn();
    checkGameMouseTurn();
    checkRawMouseOrder();
    GameMouseMotion motion;
    const auto expect = [&](std::int32_t x, std::int32_t y, std::int32_t expectedX, std::int32_t expectedY) {
        require(motion.scale(x, y) == std::pair{expectedX, expectedY}, "Scale signed game mouse counts");
    };
    constexpr auto minimum = std::numeric_limits<std::int32_t>::min();
    constexpr auto maximum = std::numeric_limits<std::int32_t>::max();
    require(motion.speedPercent() == 100, "Default to original mouse speed");
    expect(-maxRelativeMoveCounts, maxRelativeMoveCounts, -maxRelativeMoveCounts, maxRelativeMoveCounts);
    expect(minimum, maximum, -maxRelativeMoveCounts, maxRelativeMoveCounts);
    motion.setSpeedPercent(200);
    expect(7, -9, 14, -18);
    expect(maximum, minimum, maxRelativeMoveCounts, -maxRelativeMoveCounts);
    expect(40'000, -40'000, maxRelativeMoveCounts, -maxRelativeMoveCounts);
    expect(0, 0, 0, 0);

    motion.setSpeedPercent(25);
    expect(1, -1, 0, 0);
    expect(1, -1, 0, 0);
    expect(1, -1, 0, 0);
    expect(1, -1, 1, -1);
    expect(1, -2, 0, 0);
    expect(-1, 2, 0, 0);
    expect(4, -4, 1, -1);

    motion.setSpeedPercent(150);
    expect(1, -1, 1, -1);
    expect(1, -1, 2, -2);
    motion.setSpeedPercent(50);
    expect(1, -1, 0, 0);
    motion.setSpeedPercent(50);
    expect(1, -1, 1, -1);
    expect(1, -1, 0, 0);
    motion.reset();
    expect(1, -1, 0, 0);
    motion.setSpeedPercent(25);
    expect(2, -2, 0, 0);

    motion.setSpeedPercent(0);
    require(motion.speedPercent() == 10, "Clamp the minimum speed");
    for (int report = 0; report < 9; ++report) expect(1, -1, 0, 0);
    expect(1, -1, 1, -1);
    motion.setSpeedPercent(1000);
    require(motion.speedPercent() == 300, "Clamp the maximum speed");
    expect(-11, 7, -33, 21);

    motion.setSpeedPercent(100);
    const auto t0 = GameMouseMotion::Clock::now();
    const auto first = motion.push(5, -3, t0);
    require(first && *first == std::pair<std::int32_t, std::int32_t>{5, -3} && !motion.hasPending(),
            "Emit the first relative move after idle immediately");
    const auto queued = motion.push(4, -2, t0 + std::chrono::milliseconds(1));
    require(!queued && motion.hasPending(), "Coalesce rapid 1000 Hz moves inside the 2 ms window");
    require(motion.delayUntilDue(t0 + std::chrono::milliseconds(1)) == std::chrono::milliseconds(1),
            "Report exact remaining coalesce delay");
    const auto batched = motion.push(3, -1, t0 + relativeMoveCoalesceInterval);
    require(batched && *batched == std::pair<std::int32_t, std::int32_t>{7, -3} && !motion.hasPending(),
            "Flush exact accumulated relative counts at the coalesce deadline");
    require(!motion.push(7, 2, t0 + relativeMoveCoalesceInterval + std::chrono::milliseconds(1)),
            "Accumulate subsequent move before discrete flush");
    const auto early = motion.flush(t0 + relativeMoveCoalesceInterval + std::chrono::milliseconds(1));
    require(early && *early == std::pair<std::int32_t, std::int32_t>{7, 2} && !motion.hasPending(),
            "Flush pending relative counts immediately before a button or wheel event");
    motion.setSpeedPercent(150);
    for (const auto [x, scaled] : {std::pair{41, 61}, {41, 62}, {-41, -61}, {-41, -62}}) {
        const auto step = motion.push(x, -x, t0, true);
        require(step && *step == std::pair{scaled, -scaled} && !motion.hasPending(),
                "Keep each scaled right drag report across a reversal");
    }
    require(!motion.push(2, 0, t0) && motion.hasPending(), "Resume coalescing after right release");
    std::cout << "Game mouse speed: scaling, coalescing, fractional counts, reset and bounds passed.\n";
}
}
