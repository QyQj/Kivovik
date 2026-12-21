module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using audio::Devices;
using audio::Frame;
using audio::DeviceStats;

void checkDelayedAudioStop()
{
    struct Gate {
        std::atomic<unsigned> opened{}, exited{};
        std::atomic<unsigned> released{};
        std::atomic<bool> stale{};
    };
    auto gate = std::make_shared<Gate>();
    Devices devices;
    devices.capture = [](std::stop_token stop, const auto& consume) {
        for (unsigned n = 0; !stop.stop_requested(); ++n) {
            consume(Frame{n * 240});
            std::this_thread::sleep_for(5ms);
        }
        return DeviceStats{};
    };
    devices.render = [gate](std::stop_token stop, const auto& supply) {
        Frame frame;
        const auto generation = ++gate->opened;
        while (!stop.stop_requested() && supply(frame)) std::this_thread::sleep_for(5ms);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (gate->released < generation && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        gate->stale = supply(frame);
        ++gate->exited;
        return DeviceStats{};
    };
    Session controller(L"slow-controller", {}, AuthorizationPolicy::explicitApproval, devices);
    Session host(L"slow-host", {}, AuthorizationPolicy::explicitApproval, devices);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen for delayed playback");
    connectAndAuthorize(controller, host, port, true);
    const auto active = [&] { return controller.status().audioActive && host.status().audioActive; };
    waitFor(controller, host, [&] { return gate->opened == 1 && active(); }, "Open delayed playback");
    const auto before = std::chrono::steady_clock::now();
    controller.requestAudio(false);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - before);
    std::cout << "Mute with delayed device: " << elapsed.count() << " ms.\n";
    require(!controller.status().audioActive && !controller.status().audioSync && !gate->exited && elapsed < 1s,
            "Mute must not join the delayed device");
    waitFor(controller, host, [&] { return !host.status().audioReservedBps; }, "Release bandwidth while closing");
    controller.requestAudio(true);
    waitFor(controller, host, [&] { return gate->opened == 2 && active(); }, "Resume before old playback returns");
    require(!gate->exited, "The old generation is still inside the device");
    const auto sync = controller.status().audioSync;
    gate->released = 1;
    waitFor(controller, host, [&] { return gate->exited == 1; }, "Retire the old generation");
    require(!gate->stale && active() && sync && sync == controller.status().audioSync,
            "Late playback cannot consume or replace the new generation");
    const auto closing = std::chrono::steady_clock::now();
    controller.disconnect();
    require(std::chrono::steady_clock::now() - closing < 1s && gate->exited == 1,
            "Closing the session must not wait for playback");
    gate->released = 2;
    waitFor(controller, host, [&] { return gate->exited == 2; }, "Release replacement playback");
    require(!gate->stale, "Do not supply frames after disconnect");
}
}
