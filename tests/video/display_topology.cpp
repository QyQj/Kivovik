module;
#include <windows.h>

module kivovik.video;

import :display_topology;
import std;

namespace {
using namespace kivovik;

void expect(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

DISPLAYCONFIG_PATH_INFO output(unsigned adapter, unsigned id)
{
    DISPLAYCONFIG_PATH_INFO path{};
    path.sourceInfo.adapterId.LowPart = path.targetInfo.adapterId.LowPart = adapter;
    path.sourceInfo.id = path.targetInfo.id = id;
    path.targetInfo.targetAvailable = true;
    return path;
}

void checkSignalTiming()
{
    const auto device = output(2, 1);
    const DisplayResolution size{3840, 2160};
    const VirtualDisplayMode mode{119880, 10, true, true};
    DisplayTopology layout;
    layout.makePrimary(device, size, mode.refreshMilliHz);
    auto& path = layout.paths.front();
    path.targetInfo.modeInfoIdx = 1;
    auto& target = layout.modes.emplace_back();
    target.infoType = DISPLAYCONFIG_MODE_INFO_TYPE_TARGET;
    target.id = path.targetInfo.id;
    target.adapterId = path.targetInfo.adapterId;
    auto& signal = target.targetMode.targetVideoSignalInfo;
    signal.activeSize = signal.totalSize = {3840, 2160};
    signal.vSyncFreq = {60, 1};
    expect(!layout.matches(device, size, mode), "Prefer the active target timing over a matching path hint");
    signal.vSyncFreq = {2997, 25};
    signal.pixelRate = 135339212; // Reported by MttVDD 26.12.3 for this mode in Windows Sandbox.
    expect(!layout.matches(device, size, mode), "Do not accept an inconsistent pixel clock");
    signal.pixelRate = 3840ull * 2160 * 2997 / 25;
    expect(layout.matches(device, size, mode), "Accept a consistent fractional output");
    auto different = layout;
    different.modes[1].targetMode.targetVideoSignalInfo.vSyncFreq = {60, 1};
    expect(!layout.sameLayout(different), "Compare the effective refresh rate during restoration");
    path.targetInfo.refreshRate = {};
    expect(layout.matches(device, size, mode), "Use target timing when the path has no refresh hint");
    signal.AdditionalSignalInfo.vSyncFreqDivider = 2;
    expect(!layout.matches(device, size, mode), "Reject a lower desktop update rate");
    signal.AdditionalSignalInfo.vSyncFreqDivider = 1;
    signal.activeSize.cx = 1920;
    expect(!layout.matches(device, size, mode), "Do not accept a scaled output signal");
}
}

extern "C" void checkDisplayTopology()
{
    // Exercise the same layout code without changing the test machine's display configuration.
    DisplayTopology original;
    original.makePrimary(output(1, 1), {1920, 1080}, 60000);
    original.makePrimary(output(1, 2), {2560, 1440}, 120000);
    original.modes[0].sourceMode.position.x = -1920;
    std::array<std::byte, 65536> saved{};
    original.save(saved);
    auto resumed = DisplayTopology::load(saved);
    expect(resumed.sameLayout(original), "Reopen both original outputs after a desktop worker handoff");
    resumed.modes.front().sourceMode.position.x = 0;
    expect(!resumed.sameLayout(DisplayTopology::load(saved)), "A new worker cannot overwrite the saved layout");
    try {
        DisplayTopology::load(std::span(saved).first(12));
        throw std::logic_error("Do not accept a truncated display layout");
    } catch (const std::runtime_error&) {}
    const auto device = output(2, 1);
    const DisplayResolution size{2026, 1140};
    VirtualDisplayMode mode{73500, 10, true, true};
    auto extended = original;
    extended.makePrimary(device, size, mode.refreshMilliHz);
    expect(extended.paths.size() == 3 && extended.preserves(original), "Keep both physical outputs in extended mode");
    expect(extended.modes[0].sourceMode.position.x == 2026 && extended.modes[1].sourceMode.position.x == 3946,
           "Move the original displays together to the right of the virtual primary");
    expect(!extended.matches(device, size, mode), "An extended topology is not private");
    mode.privacy = false;
    expect(extended.matches(device, size, mode), "Confirm the extended primary");
    mode.privacy = true;
    DisplayTopology isolated;
    isolated.makePrimary(device, size, mode.refreshMilliHz);
    expect(isolated.matches(device, size, mode), "Confirm a single virtual output");
    expect(!isolated.matches(output(1, 1), size, mode), "Disambiguate equal target IDs on different adapters");
    expect(!isolated.matches(device, {2024, 1140}, mode), "Reject a different desktop size");
    isolated.paths.front().targetInfo.refreshRate = {147, 2};
    expect(isolated.matches(device, size, mode), "Compare equivalent refresh fractions");
    isolated.paths.front().targetInfo.refreshRate = {74, 1};
    expect(!isolated.matches(device, size, mode), "Do not round fractional refresh to integer Hz");
    isolated.paths.front().targetInfo.refreshRate = {147, 2};
    isolated.modes.front().sourceMode.position.x = 10;
    expect(!isolated.matches(device, size, mode), "Require virtual output at the desktop origin");
    isolated.modes.front().sourceMode.position.x = 0;
    isolated.paths.push_back(original.paths.front());
    expect(!isolated.matches(device, size, mode), "Detect a physical display returning during privacy");
    auto restored = original;
    std::ranges::reverse(restored.paths);
    expect(restored.sameLayout(original), "Path enumeration order does not affect restoration");
    restored.modes[0].sourceMode.position.x = 0;
    expect(!restored.sameLayout(original), "Reject the wrong restored position");
    restored = original;
    restored.paths[0].targetInfo.refreshRate = {60, 1};
    expect(!restored.sameLayout(original), "Reject the wrong restored refresh rate");
    checkSignalTiming();
}
