module;
#include <windows.h>
#include <ole2.h>
#include <wrl/implements.h>
#include <QDeadlineTimer>
#include <QTimer>

module kivovik.clipboard_sync:host_file_drag;

import std;
import kivovik.session;
import kivovik.shell_folder;
import kivovik.desktop_geometry;
import kivovik.drag_image;
import :drag_source;

namespace kivovik {
class HostFileDrag final : public QObject {
public:
    explicit HostFileDrag(SessionService& session) : service(session)
    {
        timer.setTimerType(Qt::PreciseTimer);
        connect(&timer, &QTimer::timeout, this, [this] { poll(); });
    }

    ~HostFileDrag() override { closeTarget(); }

    void update(const SessionStatus& status)
    {
        const auto& drag = status.fileDrag;
        if (status.state != SessionState::hosting || !status.fileDragAvailable || drag.id.empty()
            || status.signInDesktop || status.recovery != RecoveryStage::none) {
            if (image) image->hide();
            if (!pending.empty()) closeTarget();
            last = {};
            return;
        }
        if (last == drag) return;
        last = drag;
        if (drag.x >= 0) {
            const auto layout = desktopGeometry();
            const auto p = layout ? layout->point(drag.x, drag.y) : std::nullopt;
            if (!p) {
                if (image) image->hide();
                last = {};
                return;
            }
            if (!image) image.emplace();
            image->follow(drag, p->x, p->y, files::shellViewAt(p->x, p->y) != 0);
            return;
        }
        if (image) image->hide();
        if (drag.count) return;
        closeTarget();
        pending = drag.id;
        if (!openTarget()) {
            reply({});
            closeTarget();
            return;
        }
        deadline = QDeadlineTimer(200);
        timer.start(8);
    }

private:
    SessionService& service;
    FileDrag last;
    std::optional<DragImage> image;
    std::string pending;
    Microsoft::WRL::ComPtr<DragSource> source;
    HWND target = nullptr;
    bool initialized = false;
    QTimer timer;
    QDeadlineTimer deadline;

    bool openTarget()
    {
        POINT point{};
        const auto layout = desktopGeometry();
        if (!layout || GetAsyncKeyState(VK_LBUTTON) >= 0 || !GetPhysicalCursorPos(&point)
            || !layout->shared.contains({point.x, point.y})) return false;
        GUITHREADINFO gui{sizeof(gui)};
        if (GetGUIThreadInfo(0, &gui) && (gui.flags & GUI_INMOVESIZE)) return false;
        initialized = SUCCEEDED(OleInitialize(nullptr));
        if (!initialized) return false;
        source = Microsoft::WRL::Make<DragSource>();
        if (!source) return false;
        // Only intercept the current OLE gesture, without activating a window or taking focus.
        target = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TOPMOST,
            L"STATIC", nullptr, WS_POPUP | SS_NOTIFY, point.x - 32, point.y - 32, 65, 65,
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!target || !SetLayeredWindowAttributes(target, 0, 1, LWA_ALPHA)
            || FAILED(RegisterDragDrop(target, source.Get()))) return false;
        ShowWindow(target, SW_SHOWNOACTIVATE);
        // OLE re-evaluates WindowFromPoint on motion. No further UDP move is expected.
        if (layout->shared.width() < 2) return false;
        const auto nextX = point.x + (point.x + 1 < layout->shared.right ? 1 : -1);
        return SetPhysicalCursorPos(nextX, point.y) != FALSE;
    }

    void reply(std::vector<std::wstring> paths)
    {
        service.post([id = std::exchange(pending, {}), paths = std::move(paths)](Session& session) mutable {
            session.offerFileDrag(id, std::move(paths));
        });
    }

    void poll()
    {
        const bool released = GetAsyncKeyState(VK_LBUTTON) >= 0;
        if (!pending.empty()) {
            if (!source->selection && !deadline.hasExpired() && !released) return;
            reply(source->selection ? std::move(*source->selection) : std::vector<std::wstring>{});
            // The input release follows the reply. Keep the inert drop target under the cursor until then.
            deadline = QDeadlineTimer(1200);
        }
        if (released || deadline.hasExpired()) closeTarget();
    }

    void closeTarget()
    {
        timer.stop();
        if (target) {
            RevokeDragDrop(target);
            DestroyWindow(std::exchange(target, nullptr));
        }
        source.Reset();
        if (std::exchange(initialized, false)) OleUninitialize();
        pending.clear();
    }
};
}
