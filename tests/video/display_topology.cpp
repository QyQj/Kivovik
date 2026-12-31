module;
#include <windows.h>

module kivovik.video;

import :display_topology;
import :display_layout;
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

void checkSharedAdapter()
{
    auto sibling = output(2, 2);
    sibling.flags = DISPLAYCONFIG_PATH_ACTIVE;
    auto occupied = output(2, 1);
    occupied.sourceInfo.id = sibling.sourceInfo.id;
    auto otherAdapter = output(1, 1);
    otherAdapter.flags = DISPLAYCONFIG_PATH_ACTIVE;
    DisplayTopology layout;
    layout.paths = {occupied, sibling, otherAdapter};
    const auto target = occupied.targetInfo;
    expect(!layout.pathForTarget(target), "Do not reuse another monitor's active source on the same adapter");

    layout.paths.push_back(output(2, 1));
    const auto available = layout.pathForTarget(target);
    expect(available && available->sourceInfo.id == 1 && available->sourceInfo.adapterId.LowPart == 2,
           "Allow a free source even when another adapter uses the same number");

    layout.paths.front().flags = DISPLAYCONFIG_PATH_ACTIVE;
    const auto unshared = layout.pathForTarget(target);
    expect(unshared && unshared->sourceInfo.id == 1, "Do not take the active source of a cloned sibling");
    layout.paths.front().flags = 0;

    auto active = output(2, 1);
    active.sourceInfo.id = 3;
    active.flags = DISPLAYCONFIG_PATH_ACTIVE;
    layout.paths.push_back(active);
    const auto selected = layout.pathForTarget(target);
    expect(selected && selected->sourceInfo.id == 3, "Prefer the active path of this target over a free source");

    DisplayTopology saved;
    saved.paths = {sibling};
    layout.paths = {occupied, output(2, 1)};
    layout.paths.front().flags = DISPLAYCONFIG_PATH_ACTIVE;
    const auto restored = layout.pathForTarget(target, &saved);
    expect(restored && restored->sourceInfo.id == 1, "Reserve a hidden sibling's source when leaving privacy");
}

void checkLiveMode(const DisplayTopology& original)
{
    const auto target = output(2, 1);
    const DisplayResolution size{3840, 2160};
    VirtualDisplayMode mode{119880, 10, true, true};
    const DisplayTargets targets{target};
    auto isolated = arrangeDisplays(original, targets, {VirtualScreen{size, mode, {}, true}}, false);
    expect(isolated.paths.size() == 1 && !isolated.matches(target, size, mode, true),
           "Private updates must not enable old displays or accept a refresh hint alone");
    isolated.specifySignal(size, mode);
    const auto& info = isolated.modes.at(isolated.paths.front().targetInfo.modeInfoIdx);
    expect(info.infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET && info.id == 1 && info.adapterId.LowPart == 2
               && info.targetMode.targetVideoSignalInfo.pixelRate == 994332672
               && isolated.matches(target, size, mode, true),
           "Set exact source and target timing on the original connector");
    mode = {73500, 8, false, false};
    const DisplayResolution next{2031, 1111};
    auto extended = arrangeDisplays(original, targets, {VirtualScreen{next, mode, {}, true}}, false);
    extended.specifySignal(next, mode);
    expect(extended.matches(target, next, mode, true) && extended.preserves(original)
               && extended.paths.size() == original.paths.size() + 1 && extended.modes.front().sourceMode.position.x == 2031,
           "Use the saved layout once when switching back to an extended odd-sized desktop");
    extended.modes.back().targetMode = info.targetMode;
    expect(!extended.matches(target, next, mode, true), "Reject an updated source scaled to the previous target");
}

void checkMultipleOutputs(const DisplayTopology& original)
{
    DisplayTargets targets{};
    targets[0] = output(2, 1);
    targets[2] = output(2, 3);
    targets[7] = output(2, 8);
    VirtualLayout layout{};
    layout[0] = {{1280, 720}, {75000}};
    layout[7] = {{2560, 1440}, {119880, 10, true}};
    const auto position = [](const DisplayTopology& result, ScreenId id) {
        const auto path = std::ranges::find(result.paths, id, &DisplayTopology::sourceId);
        if (path == result.paths.end()) throw std::runtime_error("Missing desktop source");
        return result.modes.at(path->sourceInfo.modeInfoIdx).sourceMode.position.x;
    };
    const auto extended = arrangeDisplays(original, targets, layout, true);
    expect(extended.paths.size() == 4 && extended.preserves(original)
               && position(extended, {1, 0, 1}) == -1920 && position(extended, {1, 0, 2}) == 0
               && position(extended, {2, 0, 1}) == 2560 && position(extended, {2, 0, 8}) == 3840,
           "Extend the desktop on the right without changing the original primary");
    expect(extended.matches(targets[0], layout[0].size, layout[0].mode, true)
               && extended.matches(targets[7], layout[7].size, layout[7].mode, true),
           "Each connector keeps its own signal timing, including non-primary outputs");

    layout[0] = {};
    auto reduced = arrangeDisplays(original, targets, layout, true);
    expect(reduced.paths.size() == 3 && reduced.preserves(original)
               && position(reduced, {2, 0, 8}) == 2560 && reduced.matches(targets[7], layout[7].size, layout[7].mode, true),
           "Closing the first output keeps the other virtual monitor connected");

    auto mirrored = original;
    auto clone = original.paths.back();
    clone.targetInfo.id = 3;
    mirrored.paths.push_back(clone);
    layout[0] = {{3840, 2160}, {144000}, {1, 0, 1}};
    const auto replaced = arrangeDisplays(mirrored, targets, layout, true);
    expect(replaced.paths.size() == 3 && position(replaced, {2, 0, 1}) == -3840
               && position(replaced, {1, 0, 2}) == 0 && position(replaced, {2, 0, 8}) == 2560,
           "One replacement disables only the cloned source and keeps a larger left screen flush with the primary");

    layout[2] = {{1920, 1080}, {60000}, {1, 0, 2}};
    const auto allVirtual = arrangeDisplays(mirrored, targets, layout, true);
    expect(allVirtual.paths.size() == 3 && position(allVirtual, {2, 0, 3}) == 0
               && position(allVirtual, {2, 0, 8}) == 1920,
           "Replacing the original primary retains every independently owned virtual output");
    layout[7].primary = true;
    const auto legacyPrimary = arrangeDisplays(mirrored, targets, layout, false);
    expect(position(legacyPrimary, {2, 0, 8}) == 0 && position(legacyPrimary, {2, 0, 1}) == 2560
               && position(legacyPrimary, {2, 0, 3}) == 6400,
           "The legacy virtual primary moves all replacement screens away from the origin");

    layout[0] = {};
    layout[7] = {};
    const auto partial = arrangeDisplays(mirrored, targets, layout, false);
    expect(partial.paths.size() == 3 && position(partial, {1, 0, 1}) == -1920
               && position(partial, {2, 0, 3}) == 0
               && partial.paths[1].sourceInfo.modeInfoIdx == partial.paths[2].sourceInfo.modeInfoIdx,
           "Restoring a physical clone group shares one source and leaves the other replacement enabled");
    auto row = original;
    row.modes.front().sourceMode.position.x = 2560;
    layout[2].size = {3840, 2160};
    const auto enlarged = arrangeDisplays(row, targets, layout, false);
    expect(position(enlarged, {2, 0, 3}) == 0 && position(enlarged, {1, 0, 1}) == 3840,
           "An enlarged primary moves an overlapping panel to the new right edge");
    layout[2].mode.privacy = true;
    const auto isolated = arrangeDisplays(mirrored, targets, layout, true);
    expect(isolated.paths.size() == 1 && isolated.matches(targets[2], layout[2].size, layout[2].mode, true),
           "A private replacement cannot expose an unrelated panel");

    layout[2].mode.privacy = false;
    layout[2].replaces.high = 1;
    try {
        arrangeDisplays(mirrored, targets, layout, false);
        throw std::logic_error("Do not replace a source from another adapter");
    } catch (const std::runtime_error&) {}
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
    auto staggered = original;
    staggered.modes[0].sourceMode.position.y = 1080;
    staggered.makePrimary(device, {1280, 720}, 60000);
    expect(staggered.modes[0].sourceMode.position.x == 1280 && staggered.modes[0].sourceMode.position.y == 0
               && staggered.modes[1].sourceMode.position.y == -1080,
           "Keep a staggered desktop connected to a shorter virtual primary without moving its panels apart");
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
    ++restored.paths[0].sourceInfo.id;
    expect(!restored.sameLayout(original), "A new physical source invalidates the original tab identity");
    restored = original;
    restored.paths[0].targetInfo.refreshRate = {60, 1};
    expect(!restored.sameLayout(original), "Reject the wrong restored refresh rate");
    checkLiveMode(original);
    checkMultipleOutputs(original);
    expect(original.sameLayout(DisplayTopology::load(saved)), "Updates leave the disconnect layout unchanged");
    checkSharedAdapter();
    checkSignalTiming();
}
