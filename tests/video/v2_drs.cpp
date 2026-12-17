module kivovik.video;
import :drs_controller;
import kivovik.congestion;
import std;

namespace {
using namespace kivovik;
using namespace std::chrono_literals;
using Time = DrsController::Time;

void expect(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

bool motion(DrsController& drs, std::chrono::milliseconds at, std::uint32_t bps = 1'000'000,
    EncodeFrameResult result = {})
{
    return drs.observeFrame(Time{at}, 50, 100, true, false, bps, 60, result);
}

void checkTiers()
{
    DrsController drs;
    drs.reset({2560, 1440}, Time{});
    expect(drs.currentSize() == DisplayResolution{2560, 1440} && drs.maxTier() == 3 && !drs.atLowestTier(),
        "Start DRS at the exact native dimensions");
    constexpr std::array sizes{DisplayResolution{1920, 1080}, DisplayResolution{1600, 900}, DisplayResolution{1280, 720}};
    for (int i = 0; i < 3; ++i) {
        expect(!motion(drs, 4s * i) && motion(drs, 4s * i + 1s) && drs.currentSize() == sizes[i],
            "DRS follows exact even dimensions at the three lower ratios");
    }
    expect(drs.atLowestTier(), "Lowest DRS tier is exposed to congestion control");
    constexpr std::uint32_t ampleBps = 12'000'000;
    constexpr EncodeFrameResult lowQp{.avgQp = 23, .qpReported = true};
    for (int i = 3; i > 0; --i) {
        const auto start = 11s + 6s * (3 - i);
        expect(!motion(drs, start, ampleBps, lowQp) && !motion(drs, start + 4999ms, ampleBps, lowQp)
            && motion(drs, start + 5s, ampleBps, lowQp) && drs.tier() == unsigned(i - 1),
            "DRS requires five seconds of motion with bitrate headroom for each upward step");
    }

    drs.reset({1366, 768}, Time{});
    expect(!motion(drs, 0ms) && motion(drs, 1s) && drs.currentSize() == DisplayResolution{1024, 576},
        "Fractional DRS sizes align both dimensions down to 16 pixels");
    drs.reset({72, 72}, Time{});
    expect(drs.tier() == 0 && drs.maxTier() == 0 && drs.atLowestTier(), "Small source keeps only Tier 0");
}

void checkHysteresis()
{
    DrsController drs;
    drs.reset({2560, 1440}, Time{});
    const auto bypassed = [&](std::chrono::milliseconds at) {
        return drs.observeFrame(Time{at}, 0, 100, false, true, 20'000'000, 60, {.avgQp = 37, .qpReported = true});
    };
    expect(!bypassed(0ms) && !bypassed(999ms) && !drs.observeIdle(Time{1s}) && !bypassed(2100ms)
        && !bypassed(3099ms) && bypassed(3100ms) && drs.tier() == 1,
        "Unmeasured ROI bypass counts as motion; an interruption clears the one-second timer");
    expect(!drs.observeIdle(Time{4200ms}) && !drs.observeIdle(Time{4599ms})
        && drs.observeIdle(Time{4600ms}) && drs.tier() == 0, "400 ms still period restores native resolution");
    expect(!bypassed(4700ms) && bypassed(5700ms), "One second of high motion shortly after still upscale");
    expect(!drs.observeIdle(Time{6800ms}) && !drs.observeIdle(Time{7999ms})
        && drs.observeIdle(Time{8s}) && drs.tier() == 0, "Short stop backs off to 1200 ms");
    expect(!bypassed(23s) && bypassed(25s), "Sustained operation without a switch clears the backoff");
    expect(!drs.observeIdle(Time{25100ms}) && drs.observeIdle(Time{25500ms}) && drs.tier() == 0,
        "Default 400 ms still period returns after stable operation");

    // Partial motion under severe compression (very low BPP and high QP) still steps down DRS.
    DrsController compressed;
    compressed.reset({2560, 1440}, Time{});
    const auto severePartial = [&](std::chrono::milliseconds at) {
        return compressed.observeFrame(Time{at}, 15, 100, true, false, 400'000, 60, {.avgQp = 48, .qpReported = true});
    };
    expect(!severePartial(0ms) && !severePartial(999ms) && severePartial(1s) && compressed.tier() == 1,
        "Severe compression steps down DRS even with 15 percent partial motion");
    expect(!compressed.observeIdle(Time{1100ms}) && !compressed.observeIdle(Time{1499ms})
        && compressed.observeIdle(Time{1500ms}) && compressed.tier() == 0,
        "Severe-compression DRS still returns to native resolution after 400 ms idle");
}

void checkCongestionFloor()
{
    using namespace congestion;
    DrsController drs;
    drs.reset({72, 72}, Time{});
    EjyCc cc({.userCapBps = 1'400'000, .initialBps = 1'400'000});
    const auto normal = cc.decision().captureInterval;
    const Traffic tier0{.drsAtLowestTier = drs.atLowestTier()};
    cc.tick(100ms, tier0);
    cc.tick(2100ms, tier0);
    expect(cc.decision().encoderBps < 1'500'000 && cc.decision().captureInterval == normal,
        "DRS floor needs more than two seconds below 1.5 Mbps");
    cc.tick(2200ms, tier0);
    cc.tick(2700ms, tier0);
    expect(cc.decision().captureInterval > normal, "EjyCC extends the capture interval at the DRS floor");
    cc.tick(3300ms, {});
    expect(cc.decision().captureInterval == normal, "EjyCC restores capture interval after leaving the DRS floor");
}
}

extern "C" void checkV2Drs()
{
    checkTiers();
    checkHysteresis();
    checkCongestionFloor();
    std::cout << "v2 DRS: tier sizes, QP/BPP thresholds, ROI bypass, still backoff, motion upscale and EjyCC cadence passed.\n";
}
