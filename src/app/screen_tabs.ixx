module;
#include <QVariant>

export module kivovik.screen_tabs;

import kivovik.session;
import std;

namespace kivovik {
export class ScreenTabs {
public:
    explicit ScreenTabs(const SessionStatus& view)
        : supportsOddSize(view.videoSettings.preference != EncoderPreference::hardware && view.videoCapabilities
            && (view.videoCapabilities->softwareCodecs & codecBit(view.videoSettings.codec))),
          settings(view.videoSettings), login(view.signInDesktop)
    {
        if (view.videoCapabilities) screens = view.videoCapabilities->screens;
        if (!screens.empty()) settings.outputs = settings.layout();
    }

    const bool supportsOddSize;

    QVariantList rows() const
    {
        QVariantList result;
        if (screens.empty()) return result;
        const auto selected = settings.selectedScreen();
        const auto main = activePrimary();
        const auto append = [&](int number, int slot) {
            const auto* screen = number ? &screens[number - 1] : nullptr;
            const auto id = slot >= 0 ? ScreenId::virtualScreen(slot) : screen->id;
            const bool current = selected == ScreenId{} ? id == main : selected == id;
            const auto size = slot >= 0 ? settings.outputs[slot].size
                : current && settings.display != DisplayResolution{} ? settings.display : screen->size;
            const auto rate = slot >= 0 ? settings.outputs[slot].mode.refreshMilliHz : screen->refreshMilliHz;
            result.append(QVariantMap{{"number", number}, {"slot", slot}, {"current", current},
                {"primary", id == main}, {"width", size.width}, {"height", size.height},
                {"refreshMilliHz", rate}});
        };
        for (int i = 0; i < int(screens.size()); ++i) append(i + 1, replacement(screens[i].id));
        for (int slot = 0; slot < int(settings.outputs.size()); ++slot) {
            const auto& output = settings.outputs[slot];
            if (output.enabled() && !output.replaces.physical()) append(0, slot);
        }
        return result;
    }

    bool canChangeResolution() const
    {
        return !settings.hasVirtualOutputs() && (settings.screen == ScreenId{} || settings.screen == primary());
    }

    bool canConfigureVirtual() const
    {
        if (screens.empty() || !settings.hasVirtualOutputs()) return true;
        return settings.virtualDisplay && (!login || (settings.selectedScreen() == activePrimary()
            && std::ranges::count_if(settings.outputs, &VirtualScreen::enabled) == 1));
    }

    VideoSettings select(int number, int slot)
    {
        if (login) return settings;
        if (slot >= 0 && slot < int(settings.outputs.size()) && settings.outputs[slot].enabled())
            settings.selectScreen(ScreenId::virtualScreen(slot));
        else if (slot == -1 && number > 0 && number <= int(screens.size()))
            settings.selectScreen(screens[number - 1].id);
        return settings;
    }

    VideoSettings replace()
    {
        if (login || settings.virtualDisplay) return settings;
        const auto id = settings.screen.physical() ? settings.screen : primary();
        const auto screen = std::ranges::find(screens, id, &ScreenInfo::id);
        if (screen == screens.end()) return settings;
        auto size = settings.display == DisplayResolution{} ? screen->size : settings.display;
        if (!validDisplaySize(size.width, size.height)) size = {1920, 1080};
        VirtualDisplayMode mode;
        if (screen->refreshMilliHz >= 1'000 && screen->refreshMilliHz <= 1'000'000)
            mode.refreshMilliHz = screen->refreshMilliHz;
        return add({supportsOddSize ? size : evenVideoSize(size), mode, id});
    }

    VideoSettings configure(DisplayResolution size, VirtualDisplayMode mode, bool extend)
    {
        if (screens.empty()) {
            if (!extend) {
                settings.display = size;
                settings.virtualDisplay = mode;
            }
            return settings;
        }
        if (extend ? login : !canConfigureVirtual()) return settings;
        const int slot = settings.selectedScreen().slot();
        if (extend || slot < 0) return add({size, mode, {}, !extend});
        settings.outputs[slot].size = size;
        settings.outputs[slot].mode = mode;
        settings.selectScreen(ScreenId::virtualScreen(slot));
        return settings;
    }

    VideoSettings remove() const
    {
        const int slot = settings.selectedScreen().slot();
        if (login || slot < 0) return settings;
        auto next = settings;
        const auto target = next.outputs[slot].replaces;
        next.outputs[slot] = {};
        next.selectScreen(target.physical() ? target : activePrimaryScreen(screens, next.outputs));
        return next;
    }

    bool removeNeedsSoftware() const
    {
        if (supportsOddSize || !settings.virtualDisplay) return false;
        const auto next = remove();
        return next.virtualDisplay && next.display != evenVideoSize(next.display);
    }

private:
    VideoSettings settings;
    bool login;
    std::span<const ScreenInfo> screens;

    ScreenId primary() const { return activePrimaryScreen(screens, {}); }
    ScreenId activePrimary() const { return activePrimaryScreen(screens, settings.outputs); }

    int replacement(ScreenId id) const
    {
        if (!id.physical()) return -1;
        const auto found = std::ranges::find(settings.outputs, id, &VirtualScreen::replaces);
        return found == settings.outputs.end() ? -1 : int(found - settings.outputs.begin());
    }

    VideoSettings add(VirtualScreen output)
    {
        const auto free = std::ranges::find(settings.outputs, false, &VirtualScreen::enabled);
        if (free == settings.outputs.end()) return settings;
        *free = output;
        settings.selectScreen(ScreenId::virtualScreen(int(free - settings.outputs.begin())));
        return settings;
    }
};
}
