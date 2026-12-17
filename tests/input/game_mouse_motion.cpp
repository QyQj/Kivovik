import std;
import kivovik.game_mouse_motion;
import kivovik.input;
import kivovik.tests;

namespace kivovik::tests {
void checkGameMouseMotion()
{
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
    std::cout << "Game mouse speed: scaling, coalescing, fractional counts, reset and bounds passed.\n";
}
}
