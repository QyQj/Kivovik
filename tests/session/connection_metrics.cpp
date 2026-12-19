module kivovik.tests;

import std;
import kivovik.connection_metrics;
import kivovik.codec_load;
import kivovik.session;

namespace kivovik::tests {

void checkConnectionMetrics()
{
    using namespace std::chrono_literals;
    const auto now = std::chrono::steady_clock::now();
    ConnectionMetrics metrics;
    SessionStatus view;
    view.state = SessionState::controlling;
    metrics.update(view, now);
    require(metrics.seconds == 0 && metrics.rttMs < 0 && metrics.lossPercent < 0, "Await first samples");
    view.hostSampleReceived = now + 1s;
    view.videoRoundTrip = 500us;
    view.videoPacketLossPercent = 0;
    require(metrics.update(view, now + 1s) && metrics.rttMs == 0.5 && metrics.variationMs < 0
            && metrics.lossPercent == 0, "Preserve sub-millisecond RTT and measured zero loss");
    view.videoRoundTrip = 81ms;
    view.hostSampleReceived = now + 2s;
    view.videoPacketLossPercent = 2.5;
    metrics.update(view, now + 2s);
    require(metrics.variationMs == 80.5 && metrics.lossPercent == 2.5 && !metrics.update(view, now + 2300ms),
            "Repeated UI ticks preserve the last RTT change");
    view.hostSampleReceived = now + 3s;
    view.videoPacketLossPercent.reset();
    metrics.update(view, now + 3s);
    require(metrics.variationMs == 0 && metrics.lossPercent < 0, "Equal samples and idle video clear alerts");
    view.recovery = RecoveryStage::grace;
    metrics.update(view, now + 4s);
    require(metrics.rttMs < 0 && metrics.variationMs < 0, "Hide old metrics during recovery");
    view.state = SessionState::idle;
    view.recovery = RecoveryStage::waiting;
    metrics.update(view, now + 7s);
    view.state = SessionState::controlling;
    view.recovery = RecoveryStage::none;
    view.videoRoundTrip = 2ms;
    metrics.update(view, now + 25h);
    require(metrics.seconds == 90000 && metrics.variationMs < 0, "Continue the session clock across reconnect");
    view = {};
    metrics.update(view, now + 26h);
    require(metrics.seconds == 0 && metrics.rttMs < 0, "Disconnect clears the clock and samples");

    view.state = SessionState::controlling;
    view.hostActive = true;
    view.hostLimitBps = 12'800'000;
    view.hostTargetBps = 7'680'000;
    const auto reconnected = now + 27h;
    const auto sample = [&](int sec) {
        view.hostSampleReceived = reconnected + std::chrono::seconds(sec);
        metrics.update(view, view.hostSampleReceived);
        return metrics.bandwidthDeficitPercent;
    };
    require(!sample(0) && !sample(4) && !sample(5) && !sample(5), "Wait for two active budget samples after startup");
    require(sample(6) == 40, "Compare the encoder budget with the video limit after the audio reservation");
    view.hostTargetBps = 4'000'000;
    require(sample(7) == 68, "Report the current sustained shortfall");
    view.hostActive = false;
    require(!sample(8), "Idle desktop does not imply low bandwidth");
    view.hostActive = true;
    require(!sample(9) && !sample(12) && sample(13) == 68, "A gap restarts the sample pair");
    metrics.update(view, reconnected + 16s);
    require(!metrics.bandwidthDeficitPercent, "Expire stale budget samples");
    view.hostLimitBps = 10'000'000;
    require(!sample(17) && sample(18) == 60, "Use the new cap");
    view.hostLimitBps = 8'000'000;
    require(!sample(19) && sample(20) == 50, "Do not mix distinct caps");
    view.videoSettingsPending = true;
    require(!sample(21), "Ignore settings changes");
    view.videoSettingsPending = false;
    require(!sample(22) && sample(23) == 50, "Resume on new active samples");
    metrics.update(view, reconnected + 23s, true);
    require(!metrics.bandwidthDeficitPercent, "Clear the deficit when minimized");
    require(!sample(24) && sample(25) == 50, "Recheck bandwidth after restore");
    view.hostTargetBps = 4'800'001;
    require(!sample(26) && !sample(27), "A budget above 60 percent clears the deficit");
    view.hostTargetBps = 4'800'000;
    require(!sample(28), "One low sample after recovery does not trigger an alert");
    view.hostTargetBps = 5'200'000;
    require(!sample(29) && !sample(30), "A sustained 65 percent budget stays quiet");

    CodecLoad load;
    load.observe(60, 40'000, 1'000);
    load.observe(60, 5'000, 30'500);
    load.observe(60, 1'000, 1'000);
    require(load.peakEncodeMs == 40 && load.peakDecodeMs == 30.5, "Track independent codec peaks across frames");
    load.observe(120, 2'000, 3'000);
    require(load.frameRate == 120 && load.peakEncodeMs == 2 && load.peakDecodeMs == 3,
            "A new frame rate starts a new timing interval");
}

}
