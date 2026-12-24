module;
#include <windows.h>
#include <QDeadlineTimer>
#include <QTimer>

export module kivovik.drag_out;

import std;
import kivovik.session;
import kivovik.drag_image;
import kivovik.shell_folder;
import kivovik.paste_directory;

namespace kivovik {
export class DragOut final : public QObject {
public:
    DragOut(SessionService& service, const SessionStatus& view, std::function<void(FileRequest)> start)
        : service(service), view(view), start(std::move(start))
    {
        timer.setTimerType(Qt::PreciseTimer);
        connect(&timer, &QTimer::timeout, this, [this] { update(); });
    }

    bool begin(int x, int y)
    {
        if (!id.empty() || !view.fileDragAvailable) return false;
        session = view.clipboardSession;
        service.call([this, x, y](Session& current) { id = current.pullFileDrag(session, x, y); });
        if (id.empty()) return false;
        waiting = QDeadlineTimer(1200);
        timer.start(16);
        return true;
    }

    void finish(bool drop)
    {
        if (id.empty()) return;
        if (image) image->hide();
        if (!drop || !active()) return cancel();
        // Pin the window at mouse-up, even when the offer is still in flight.
        const auto position = GetMessagePos();
        destination = files::shellViewAt(short(LOWORD(position)), short(HIWORD(position)));
        if (!destination) return cancel();
        update();
    }

    void cancel()
    {
        timer.stop();
        if (image) image->hide();
        directory.cancel();
        destination = 0;
        if (id.empty()) return;
        service.post([token = std::exchange(id, {})](Session& current) { current.endFileDrag(token); });
    }

private:
    SessionService& service;
    const SessionStatus& view;
    std::function<void(FileRequest)> start;
    std::optional<DragImage> image;
    PasteDirectory directory;
    QTimer timer;
    QDeadlineTimer waiting;
    std::uint64_t session = 0;
    std::string id;
    std::uintptr_t destination = 0;

    bool active() const
    {
        return view.state == SessionState::controlling && view.fileDragAvailable
            && view.clipboardSession == session && view.recovery == RecoveryStage::none;
    }

    void update()
    {
        if (!active() || GetAsyncKeyState(VK_ESCAPE) < 0) return cancel();
        const auto& drag = view.fileDrag;
        if (drag.id != id || !drag.count) {
            if (waiting.hasExpired() || (drag.id.empty() && view.capture == CaptureState::released)) cancel();
            return;
        }
        if (destination) {
            timer.stop();
            directory.request(destination, files::shellDirectory, [this] {
                if (active() && view.fileDrag.id == id) return true;
                cancel();
                return false;
            }, [this](std::wstring path) {
                FileRequest request{.operation = FileOperation::download, .localDirectory = std::move(path),
                                    .names = {view.fileDrag.firstName}, .target = FileTarget::drop, .dragId = id};
                start(std::move(request));
                cancel();
            });
            return;
        }
        POINT point{};
        if (!GetCursorPos(&point)) return cancel();
        if (!image) image.emplace();
        image->follow(drag, point.x, point.y, files::shellViewAt(point.x, point.y) != 0);
    }
};
}
