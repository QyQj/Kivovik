module;
#include <windows.h>

module kivovik.video:display_layout;

import kivovik.video;
import :display_topology;
import std;

namespace kivovik {
using DisplayTargets = std::array<DISPLAYCONFIG_PATH_INFO, std::tuple_size_v<VirtualLayout>>;

namespace {
RECT bounds(const DISPLAYCONFIG_SOURCE_MODE& source)
{
    const auto [x, y] = source.position;
    return {x, y, x + LONG(source.width), y + LONG(source.height)};
}

POINTL rightEdge(const DisplayTopology& layout)
{
    POINTL edge{};
    for (const auto& mode : layout.modes) {
        if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
        const auto rect = bounds(mode.sourceMode);
        if (rect.right > edge.x) edge = {rect.right, rect.top};
    }
    return edge;
}

// Keep all unaffected positions that still fit. Windows needs a connected desktop
// even when a replacement is larger or smaller than the panel it takes over.
void joinSources(DisplayTopology& layout)
{
    std::vector<DISPLAYCONFIG_SOURCE_MODE*> pending;
    std::vector<RECT> placed;
    for (auto& mode : layout.modes) {
        if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) continue;
        auto& source = mode.sourceMode;
        if (source.position.x || source.position.y) pending.push_back(&source);
        else placed.push_back(bounds(source));
    }
    if (placed.size() != 1) throw std::runtime_error("无法确定唯一的主屏。");
    const auto fits = [&](const auto* source) {
        const auto rect = bounds(*source);
        bool adjacent = false;
        for (const auto& current : placed) {
            const auto dx = std::min(rect.right, current.right) - std::max(rect.left, current.left);
            const auto dy = std::min(rect.bottom, current.bottom) - std::max(rect.top, current.top);
            if (dx > 0 && dy > 0) return false;
            adjacent |= (dx == 0 && dy > 0) || (dx > 0 && dy == 0);
        }
        return adjacent;
    };
    while (!pending.empty()) {
        auto next = std::ranges::find_if(pending, fits);
        if (next == pending.end()) {
            const auto& edge = *std::ranges::max_element(placed, {}, &RECT::right);
            next = pending.begin();
            (*next)->position = {edge.right, edge.top};
        }
        placed.push_back(bounds(**next));
        pending.erase(next);
    }
}

DisplayTopology retainedSources(const DisplayTopology& original, const VirtualLayout& layout)
{
    if (std::ranges::none_of(layout, [](const auto& screen) { return screen.replaces.physical(); }))
        return original;
    DisplayTopology result;
    std::vector<UINT32> indices(original.modes.size(), DISPLAYCONFIG_PATH_MODE_IDX_INVALID);
    const auto retain = [&](UINT32& index) {
        if (index == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) return;
        auto& mapped = indices.at(index);
        if (mapped == DISPLAYCONFIG_PATH_MODE_IDX_INVALID) {
            mapped = static_cast<UINT32>(result.modes.size());
            result.modes.push_back(original.modes.at(index));
        }
        index = mapped;
    };
    for (auto path : original.paths) {
        if (std::ranges::find(layout, DisplayTopology::sourceId(path), &VirtualScreen::replaces) != layout.end())
            continue;
        retain(path.sourceInfo.modeInfoIdx);
        retain(path.targetInfo.modeInfoIdx);
        result.paths.push_back(path);
    }
    return result;
}
}

DisplayTopology arrangeDisplays(const DisplayTopology& original, const DisplayTargets& targets,
                                const VirtualLayout& layout, bool exact)
{
    auto result = retainedSources(original, layout);
    const auto add = [&](std::size_t slot, POINTL position, bool primary = false) {
        const auto& output = layout[slot];
        if (primary) result.makePrimary(targets[slot], output.size, output.mode.refreshMilliHz);
        else result.addOutput(targets[slot], output.size, output.mode.refreshMilliHz, position);
        if (exact) result.specifySignal(output.size, output.mode);
    };
    bool resized = false;
    for (std::size_t slot = 0; slot < layout.size(); ++slot) {
        const auto& output = layout[slot];
        if (!output.enabled()) continue;
        if (output.mode.privacy) {
            result = {};
            add(slot, {}, true);
            return result;
        }
        if (!output.replaces.physical()) continue;
        const auto path = std::ranges::find(original.paths, output.replaces, &DisplayTopology::sourceId);
        if (path == original.paths.end()) throw std::runtime_error("要替换的屏幕不在原显示布局中。");
        const auto& source = original.modes.at(path->sourceInfo.modeInfoIdx).sourceMode;
        auto position = source.position;
        const auto rect = bounds(source);
        if (rect.right <= 0) position.x = rect.right - output.size.width;
        if (rect.bottom <= 0) position.y = rect.bottom - output.size.height;
        resized |= source.width != output.size.width || source.height != output.size.height;
        add(slot, position);
    }
    if (resized) joinSources(result);
    for (std::size_t slot = 0; slot < layout.size(); ++slot) {
        const auto& output = layout[slot];
        if (output.enabled() && !output.primary && !output.replaces.physical()) add(slot, rightEdge(result));
    }
    for (std::size_t slot = 0; slot < layout.size(); ++slot)
        if (layout[slot].primary) add(slot, {}, true);
    return result;
}
}
