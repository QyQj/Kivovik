module;
#include <QJsonArray>
#include <QJsonObject>

module kivovik.session:screen_settings;
import kivovik.session;
import std;

namespace kivovik::session_detail {
namespace {
QJsonArray screenKey(ScreenId id)
{
    return {qint64(id.low), qint64(id.high), qint64(id.source)};
}

std::optional<ScreenId> parseScreenKey(const QJsonValue& value)
{
    const auto key = value.toArray();
    if (key.size() != 3) return {};
    for (const auto& part : key)
        if (!std::in_range<std::uint32_t>(part.toInteger(-1))) return {};
    return ScreenId{std::uint32_t(key[0].toInteger()), std::uint32_t(key[1].toInteger()), std::uint32_t(key[2].toInteger())};
}
}

void retainPhysicalScreens(VideoCapabilities& next, const SessionStatus& current, const std::optional<VideoSettings>& requested)
{
    const auto& previous = current.videoCapabilities;
    if (!previous) return;
    const bool virtualLayout = current.videoSettings.hasVirtualOutputs() || (requested && requested->hasVirtualOutputs());
    if (!virtualLayout && !next.signInOnly) return;
    // Windows omits replaced sources and reports the virtual primary's modes on a new desktop.
    if (virtualLayout || !previous->screens.empty()) next.screens = previous->screens;
    if (virtualLayout && !previous->screens.empty()) {
        next.display = previous->display;
        next.resolutions = previous->resolutions;
    }
}

QJsonArray screenList(const VideoCapabilities& caps)
{
    QJsonArray list;
    for (const auto& screen : caps.screens)
        list.append(QJsonArray{screenKey(screen.id), screen.size.width, screen.size.height,
                               screen.refreshMilliHz, screen.primary});
    return list;
}

bool readScreenList(const QJsonValue& value, VideoCapabilities& caps)
{
    if (value.isUndefined()) return true;
    const auto list = value.toArray();
    if (list.isEmpty() || list.size() > maxPhysicalScreens) return false;
    for (const auto& item : list) {
        const auto fields = item.toArray();
        if (fields.size() != 5 || !fields[4].isBool()) return false;
        const auto id = parseScreenKey(fields[0]);
        const int width = fields[1].toInt(), height = fields[2].toInt(), refresh = fields[3].toInt(-1);
        if (!id || !id->physical() || std::ranges::contains(caps.screens, *id, &ScreenInfo::id)
            || width < 1 || width > 65535 || height < 1 || height > 65535 || refresh < 0) return false;
        caps.screens.push_back({*id, {width, height}, refresh, fields[4].toBool()});
    }
    return std::ranges::count(caps.screens, true, &ScreenInfo::primary) == 1;
}

void writeScreenSettings(QJsonObject& message, const VideoSettings& settings)
{
    if (settings.screen == ScreenId{}) return;
    message.insert("screen", screenKey(settings.screen));
    QJsonArray outputs;
    for (int slot = 0; slot < int(settings.outputs.size()); ++slot) {
        const auto& output = settings.outputs[slot];
        if (!output.enabled()) continue;
        const auto& mode = output.mode;
        outputs.append(QJsonArray{slot, output.size.width, output.size.height, mode.refreshMilliHz,
            mode.bitsPerChannel, mode.hdr, mode.privacy, screenKey(output.replaces), output.primary});
    }
    message.insert("outputs", outputs);
}

bool readScreenSettings(const QJsonObject& message, VideoSettings& settings)
{
    if (!message.contains("screen")) return !message.contains("outputs");
    const auto id = parseScreenKey(message.value("screen"));
    const auto outputs = message.value("outputs");
    if (!id || *id == ScreenId{} || !outputs.isArray() || outputs.toArray().size() > settings.outputs.size()) return false;
    settings.screen = *id;
    for (const auto& value : outputs.toArray()) {
        const auto fields = value.toArray();
        if (fields.size() != 9 || !fields[5].isBool() || !fields[6].isBool() || !fields[8].isBool()) return false;
        const int slot = fields[0].toInt(-1);
        const auto replaces = parseScreenKey(fields[7]);
        if (!replaces || slot < 0 || slot >= int(settings.outputs.size()) || settings.outputs[slot].enabled()) return false;
        settings.outputs[slot] = {{fields[1].toInt(), fields[2].toInt()},
            {fields[3].toInt(), fields[4].toInt(), fields[5].toBool(), fields[6].toBool()}, *replaces, fields[8].toBool()};
        if (!settings.outputs[slot].enabled()) return false;
    }
    return validVirtualLayout(settings.outputs);
}
}
