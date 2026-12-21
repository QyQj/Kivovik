module kivovik.tests;

import std;
import kivovik.session;
import kivovik.rate_guidance;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkRateGuidance()
{
    RateGuidance advice;
    SessionStatus sample;
    const auto now = std::chrono::steady_clock::now();
    auto observe = [&](int sec) {
        sample.hostSampleReceived = now + std::chrono::seconds(sec);
        return advice.observe(sample);
    };
    advice.start(now, true);
    require(!advice.choose(now + 4s) && advice.choose(now + 5s) == 14 && !advice.choose(now + 7s), "Choose once without samples");
    sample.videoRoundTrip = 5ms;
    for (const auto loss : {0.1, 1.0, 2.5}) {
        advice.start(now, true);
        sample.videoPacketLossPercent = loss;
        observe(1);
        observe(3);
        require(advice.choose(now + 5s) == (loss < 1 ? 30 : loss == 1 ? 14 : 8), "Choose by valid network samples");
    }
    sample.videoPacketLossPercent = 0.0;
    sample.videoRoundTrip = 101ms;
    advice.start(now, true);
    observe(1);
    observe(2);
    require(advice.choose(now + 5s) == 8, "High RTT alone can select the lower cap");
    advice.start(now, false);
    observe(1);
    observe(2);
    require(!advice.choose(now + 5s), "Keep configured limits across restarts");
    advice.start(now, true);
    advice.cancelSelection();
    require(!advice.choose(now + 5s), "A manual choice preempts first-stream sampling");
    sample.hostTargetBps = 5'000'000;
    sample.hostLimitBps = sample.videoSettings.bitrate;
    for (int i = 1; i <= 20; ++i) require(!observe(i), "Suppress idle samples");
    sample.hostActive = true;
    for (int i = 21; i < 29; ++i) require(!observe(i), "Ignore short dips");
    require(observe(29) && !observe(30) && !observe(45), "Notify once per prolonged drop");
    sample.hostTargetBps = sample.hostLimitBps;
    for (int i = 46; i <= 50; ++i) require(!observe(i), "Rearm silently on recovery");
    sample.hostTargetBps = 5'000'000;
    for (int i = 51; i < 59; ++i) require(!observe(i), "Wait for sustained congestion again");
    require(observe(59), "A second independent episode can notify");
    advice.start(now, false);
    for (int i = 1; i <= 19; ++i) require(!observe(i), "Startup is excluded from the low-rate interval");
    require(!observe(19) && !observe(25), "Duplicate and missing samples cannot extend a drop");
    sample.videoSettingsPending = true;
    for (int i = 26; i <= 36; ++i) require(!observe(i), "Do not warn while applying settings");
    sample.videoSettingsPending = false;
    for (int i = 37; i < 45; ++i) {
        sample.hostAudioReservedBps = i % 2 ? 200'000 : 240'000;
        sample.hostLimitBps = sample.videoSettings.bitrate - sample.hostAudioReservedBps;
        require(!observe(i), "Changing audio parity keeps the same user cap");
    }
    require(observe(45), "Warn when the effective video budget stays low with audio");
    advice.start(now, false);
    sample.hostLimitBps /= 2;
    sample.hostTargetBps = 1'000'000;
    for (int i = 37; i <= 47; ++i) require(!observe(i), "Ignore samples for an old cap");
}
}
