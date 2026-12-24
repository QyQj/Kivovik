module;
#include <QFileInfo>
#include <QJsonObject>

module kivovik.session;

import :state;
import :identity;
import :file_paths;
import :file_progress;
import :file_stream;
import std;

namespace kivovik {
using namespace std::chrono_literals;

namespace {
bool canDrag(const SessionStatus& view, std::uint64_t session)
{
    return session && session == view.clipboardSession && view.fileDragAvailable
        && view.recovery == RecoveryStage::none && !view.signInDesktop;
}

bool validPreview(int x, int y, unsigned count, const QString& name)
{
    return x >= 0 && x <= 65535 && y >= 0 && y <= 65535
        && count && count <= files::maxEntries && !files::nameError(name);
}
}

bool session_detail::Context::holdFileDrag(const QJsonObject& message)
{
    std::lock_guard lock(playbackMutex);
    if (!remoteCaptured || !hostInputCaptured || !playback.leftDown() || hostInputMode != MouseMode::desktop)
        return false;
    // A single move may cross the entire boundary. Deliver that point before showing the OLE target,
    // then ignore delayed UDP moves until the usual release acknowledgement.
    if (!playback.apply({InputKind::absoluteMove, message.value("x").toInt(-1), message.value("y").toInt(-1)}))
        return false;
    hostInputCaptured = false;
    return true;
}

void session_detail::Context::clearFileDrag()
{
    dragSources.clear();
    discardDrag = false;
    dragDeadline = {};
    view.fileDrag = {};
    if (std::exchange(awaitingDrag, false) && transport) sendInputProtocol({InputKind::release});
}

void Session::previewFileDrag(std::uint64_t session, FileDrag preview)
{
    auto& s = *impl;
    if (s.incoming || !canDrag(s.view, session)) return;
    auto& current = s.view.fileDrag;
    if (!preview.count) {
        if (current.x >= 0) endFileDrag(current.id);
        return;
    }
    const auto name = QString::fromStdWString(preview.firstName);
    if (s.transfer.busy() || (!current.id.empty() && current.x < 0)
        || !validPreview(preview.x, preview.y, preview.count, name)) return;
    preview.id = current.id.empty() ? secureRandom(16).toHex().toStdString() : current.id;
    if (preview.id.empty()) return;
    current = std::move(preview);
    s.dragDeadline = Clock::now() + 3s;
    s.sendControl({{"type", "fileDrag"}, {"id", QString::fromStdString(current.id)},
                   {"x", current.x}, {"y", current.y}, {"count", int(current.count)}, {"name", name}});
}

std::string Session::pullFileDrag(std::uint64_t session, int x, int y)
{
    auto& s = *impl;
    if (x < 0 || y < 0 || x > 65535 || y > 65535 || s.incoming || !canDrag(s.view, session)
        || s.view.capture != CaptureState::captured
        || s.view.mode == MouseMode::game || s.transfer.busy() || !s.view.fileDrag.id.empty()) return {};
    {
        std::lock_guard lock(s.inputSendMutex);
        if (!s.sentButtonsDown.contains(std::to_underlying(MouseButton::left))) return {};
    }
    const auto id = secureRandom(16).toHex().toStdString();
    if (id.empty()) return {};
    // Stop forwarding motion now, but keep the host button down until OLE has seen the target.
    s.closeInput();
    s.view.capture = CaptureState::releasing;
    s.awaitingDrag = true;
    s.view.fileDrag.id = id;
    s.dragDeadline = Clock::now() + 1s;
    s.sendControl({{"type", "fileDrag"}, {"id", QString::fromStdString(id)}, {"pull", true}, {"x", x}, {"y", y}});
    return id;
}

void Session::offerFileDrag(std::string id, std::vector<std::wstring> paths)
{
    auto& s = *impl;
    auto& drag = s.view.fileDrag;
    if (!s.incoming || !canDrag(s.view, s.view.clipboardSession) || id.empty()
        || drag.id != id || drag.x >= 0 || drag.count) return;
    std::size_t chars = 0;
    if (paths.size() > files::maxEntries || s.transfer.busy() || std::ranges::any_of(paths, [&](const auto& path) {
        const QFileInfo file(QString::fromStdWString(path));
        return (chars += path.size()) > 8 * 1024 * 1024 || !file.isAbsolute() || files::nameError(file.fileName());
    })) paths.clear();
    const auto first = paths.empty() ? QString{} : QFileInfo(QString::fromStdWString(paths.front())).fileName();
    const auto count = int(paths.size());
    if (count) {
        s.dragSources = std::move(paths);
        drag.count = count;
        drag.firstName = first.toStdWString();
        s.dragDeadline = Clock::now() + 2min;
    } else s.clearFileDrag();
    s.sendControl({{"type", "fileDragOffer"}, {"id", QString::fromStdString(id)},
                   {"name", first}, {"count", count}});
}

void Session::endFileDrag(const std::string& id)
{
    auto& s = *impl;
    if (s.incoming || id.empty() || s.view.fileDrag.id != id) return;
    // Escape or a quick invalid drop can precede DragEnter. Releasing now would drop on the host.
    if (s.awaitingDrag) s.discardDrag = true;
    else s.endControllerDrag();
}

void session_detail::Context::endControllerDrag()
{
    const auto token = QString::fromStdString(view.fileDrag.id);
    clearFileDrag();
    if (transport) sendControl({{"type", "fileDrag"}, {"id", token}, {"end", true}});
}

bool session_detail::Context::dragControl(const QString& type, const QJsonObject& message)
{
    if (!peerFileDrag || incoming != (type == "fileDrag")) return false;
    if (!canDrag(view, view.clipboardSession)) return true;
    const auto id = message.value("id").toString().toStdString();
    auto& drag = view.fileDrag;
    const auto count = message.value("count").toInt(-1);
    const auto name = message.value("name").toString();
    if (!incoming) {
        if (!awaitingDrag || drag.id != id) return true;
        if (discardDrag) {
            endControllerDrag();
            return true;
        }
        if (count == 0) {
            clearFileDrag();
            return true;
        }
        if (!validPreview(0, 0, count, name)) return false;
        drag.count = count;
        drag.firstName = name.toStdWString();
        dragDeadline = Clock::now() + 2min;
        awaitingDrag = false;
        sendInputProtocol({InputKind::release});
    } else if (message.value("end").toBool()) {
        if (drag.id == id) clearFileDrag();
    } else if (message.value("pull").toBool()) {
        if (transfer.busy() || (!inDesktop() && !holdFileDrag(message))) {
            sendControl({{"type", "fileDragOffer"}, {"id", message.value("id")}, {"count", 0}});
            return true;
        }
        clearFileDrag();
        drag.id = id;
        dragDeadline = Clock::now() + 2s;
    } else {
        const int x = message.value("x").toInt(-1), y = message.value("y").toInt(-1);
        if (!validPreview(x, y, count, name)) return false;
        if (transfer.busy()) return true;
        dragSources.clear();
        drag = {id, x, y, unsigned(count), name.toStdWString()};
        dragDeadline = Clock::now() + 3s;
    }
    return true;
}
}
