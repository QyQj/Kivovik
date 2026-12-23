module;
#include <windows.h>
#include <QAbstractNativeEventFilter>
#include <QCursor>
#include <QGuiApplication>
#include <QPixmap>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>

module kivovik.remote_input;

import kivovik.session;
import kivovik.desktop_presentation;
import kivovik.game_mouse_motion;
import kivovik.game_mouse_turn;
import kivovik.keyboard_route;
import :keyboard;
import std;

namespace kivovik {

struct RemoteInput::Impl : QAbstractNativeEventFilter {
    Impl(SessionService& session, SessionStatus& status, const DesktopPresentation& presentation,
                QString& localMessage, std::function<void()> notifyStatus);
    ~Impl() override
    {
        setRawInput(false);
        releaseCursorClip();
    }

    void setSurface(QQuickItem* area)
    {
        for (auto& conn : areaConnections) QObject::disconnect(conn);
        areaConnections = {};
        captureArea = area;
        if (!area) {
            setRawInput(false);
            gameTurn.reset();
            releaseCursorClip();
            return;
        }
        const auto refresh = [this] {
            if (needsCursorClip()) updateCursorClip();
        };
        areaConnections[0] = QObject::connect(area, &QQuickItem::widthChanged, &relativeMoveTimer, refresh);
        areaConnections[1] = QObject::connect(area, &QQuickItem::heightChanged, &relativeMoveTimer, refresh);
        areaConnections[2] = QObject::connect(area, &QQuickItem::xChanged, &relativeMoveTimer, refresh);
        areaConnections[3] = QObject::connect(area, &QQuickItem::yChanged, &relativeMoveTimer, refresh);
    }
    void enterSurface();
    void release();
    KeyboardCapture keyboard;
    void reset()
    {
        setRawInput(false);
        sizingOrMoving = false;
        releaseCursorClip();
        keyboard.release();
        resumeCapture = autoCapturePending = false;
        gameTurn.reset();
        relativeMoveTimer.stop();
        gameMouseMotion.reset();
    }
    void takeInputWhenReady();
    void updateState();
    int gameMouseSpeedPercent() const { return gameMouseMotion.speedPercent(); }
    void setGameMouseSpeedPercent(int percent) { gameMouseMotion.setSpeedPercent(percent); }
    void pointer(double x, double y);
    void button(int value, bool down);
    void wheel(int vertical, int horizontal);

    bool capturing() const { return resumeCapture && view.capture == CaptureState::captured; }
    bool engaged() const { return resumeCapture && (capturing() || view.capture == CaptureState::acquiring); }
    bool gameMouse() const { return view.mode == MouseMode::game; }
    bool canReadRawInput() const { return rawInputAvailable; }

private:
    friend class RemoteInput;
    SessionService& session;
    SessionStatus& view;
    const DesktopPresentation& presentation;
    QString& localMessage;
    std::function<void()> notifyStatus;
    QPointer<QQuickItem> captureArea;
    bool autoCapturePending = false;
    bool resumeCapture = false;
    HWND nativeWindow = nullptr;
    bool rawInputAvailable = false;
    bool cursorTurn = true;
    GameMouseMotion gameMouseMotion;
    GameMouseTurn gameTurn;
    InputEvent desktopPosition{InputKind::absoluteMove};
    QTimer relativeMoveTimer;
    bool surfaceCursorActive = false;
    bool cursorClipped = false;
    bool sizingOrMoving = false;
    std::array<QMetaObject::Connection, 4> areaConnections;
    std::shared_ptr<const CursorAppearance> surfaceCursor;

    bool needsCursorClip() const { return capturing() && (gameMouse() || gameTurn.anchor()); }
    bool controlling() const { return view.state == SessionState::controlling; }
    bool canCapture() const;
    bool surfaceContainsCursor() const;
    QPointF areaPosition(const InputEvent& position) const;
    void setRawInput(bool enabled);
    void updateGameTurn();
    void updateCursorClip();
    void releaseCursorClip();
    bool nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result) override;
    void flushRelativeMove();
    void sendInput(InputEvent event);
};

RemoteInput::Impl::Impl(SessionService& session, SessionStatus& status, const DesktopPresentation& presentation,
                         QString& localMessage, std::function<void()> notifyStatus)
    : session(session), view(status), presentation(presentation), localMessage(localMessage),
      notifyStatus(std::move(notifyStatus))
{
    relativeMoveTimer.setTimerType(Qt::PreciseTimer);
    relativeMoveTimer.setSingleShot(true);
    QObject::connect(&relativeMoveTimer, &QTimer::timeout, &relativeMoveTimer, [this] {
        if (capturing() && gameMouse()) flushRelativeMove();
        else gameMouseMotion.reset();
    });
}

bool RemoteInput::Impl::canCapture() const
{
    return controlling() && view.recovery == RecoveryStage::none && !presentation.minimized()
        && presentation.hasFrame() && !view.videoSettingsPending
        && view.capture == CaptureState::released;
}

void RemoteInput::Impl::enterSurface()
{
    if (autoCapturePending || engaged()) return;
    autoCapturePending = true;
    takeInputWhenReady();
}

void RemoteInput::Impl::release()
{
    setRawInput(false);
    sizingOrMoving = false;
    releaseCursorClip();
    keyboard.release();
    relativeMoveTimer.stop();
    gameMouseMotion.reset();
    gameTurn.reset();
    const bool wasRequested = std::exchange(resumeCapture, false);
    autoCapturePending = false;
    if (wasRequested && controlling()) {
        session.post([](Session& current) { current.releaseInput(); });
        notifyStatus();
    }
}

void RemoteInput::Impl::pointer(double x, double y)
{
    if (!engaged()) return;
    if (needsCursorClip()) {
        updateCursorClip();
        return;
    }
    if (!captureArea || !captureArea->contains({x, y})) {
        release();
        return;
    }
    if (!capturing()) return;
    const auto normalize = [](double coordinate, double extent) {
        return static_cast<std::int32_t>(std::clamp(qRound(coordinate * 65535 / std::max(1.0, extent - 1)), 0, 65535));
    };
    desktopPosition = {InputKind::absoluteMove, normalize(x, captureArea->width()), normalize(y, captureArea->height())};
    sendInput(desktopPosition);
}

void RemoteInput::Impl::button(int value, bool down)
{
    if (!capturing()) return;
    MouseButton button;
    switch (static_cast<Qt::MouseButton>(value)) {
    case Qt::LeftButton: button = MouseButton::left; break;
    case Qt::RightButton: button = MouseButton::right; break;
    case Qt::MiddleButton: button = MouseButton::middle; break;
    case Qt::BackButton: button = MouseButton::back; break;
    case Qt::ForwardButton: button = MouseButton::forward; break;
    default: return;
    }
    if (gameMouse()) flushRelativeMove();
    sendInput({down ? InputKind::buttonDown : InputKind::buttonUp, std::to_underlying(button)});
    if (button == MouseButton::right) {
        if (down) gameTurn.press(view.mode, desktopPosition);
        else gameTurn.release(GameMouseTurn::Clock::now());
        if (!down && gameTurn.anchor()) updateState();
    }
}

void RemoteInput::Impl::wheel(int vertical, int horizontal)
{
    if (!capturing()) return;
    if (gameMouse() && (vertical || horizontal)) flushRelativeMove();
    if (vertical) sendInput({InputKind::wheel, vertical, 0});
    if (horizontal) sendInput({InputKind::wheel, horizontal, 1});
}

bool RemoteInput::Impl::nativeEventFilter(const QByteArray& eventType, void* message, qintptr* result)
{
    if (eventType != "windows_generic_MSG" || !nativeWindow) return false;
    const auto& event = *static_cast<const MSG*>(message);
    if (event.hwnd != nativeWindow || (!engaged() && !cursorClipped))
        return false;
    if (capturing() && event.time && (event.message == WM_MOUSEMOVE || event.message == WM_INPUT)) {
        // Both timestamps use Windows uptime in milliseconds, including the same DWORD wrap.
        const auto ageMs = static_cast<int>(GetTickCount() - event.time);
        auto& peak = session.controllerProgress().mouseMessageAgeMs;
        if (ageMs > peak.load(std::memory_order_relaxed)) peak.store(ageMs, std::memory_order_relaxed);
    }
    switch (event.message) {
    case WM_KILLFOCUS:
        sizingOrMoving = false;
        releaseCursorClip();
        if (engaged()) release();
        return false;
    case WM_ACTIVATE:
        if (LOWORD(event.wParam) == WA_INACTIVE) {
            sizingOrMoving = false;
            gameTurn.reset();
            releaseCursorClip();
        } else if (needsCursorClip()) {
            updateCursorClip();
        }
        return false;
    case WM_ENTERSIZEMOVE:
        gameTurn.reset();
        sizingOrMoving = true;
        releaseCursorClip();
        return false;
    case WM_EXITSIZEMOVE:
        sizingOrMoving = false;
        if (needsCursorClip()) updateCursorClip();
        return false;
    case WM_SIZE:
    case WM_MOVE:
        if (!sizingOrMoving && needsCursorClip()) updateCursorClip();
        return false;
    case WM_INPUT: {
        if (!needsCursorClip() || GetForegroundWindow() != nativeWindow) {
            releaseCursorClip();
            return false;
        }
        if (!gameMouse()) return false;
        updateCursorClip();
        if (!cursorClipped && !surfaceContainsCursor()) {
            release();
            return false;
        }
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(event.lParam), RID_INPUT, &raw, &size,
                            sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)
            && raw.header.dwType == RIM_TYPEMOUSE && !(raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)
            && (raw.data.mouse.lLastX || raw.data.mouse.lLastY)) {
            const auto now = GameMouseMotion::Clock::now();
            if (gameTurn.ignoreRelativeMove(now)) return false;
            const bool rightDown = QGuiApplication::mouseButtons().testFlag(Qt::RightButton);
            if (const auto delta = gameMouseMotion.push(raw.data.mouse.lLastX, raw.data.mouse.lLastY, now, rightDown)) {
                sendInput({InputKind::relativeMove, delta->first, delta->second});
                if (!gameMouseMotion.hasPending()) relativeMoveTimer.stop();
            }
            if (gameMouseMotion.hasPending() && !relativeMoveTimer.isActive())
                relativeMoveTimer.start(static_cast<int>(gameMouseMotion.delayUntilDue(now).count()));
        }
        return false;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP: {
        if (!engaged()) return false;
        const bool down = event.message == WM_KEYDOWN || event.message == WM_SYSKEYDOWN;
        if (event.wParam == VK_F12) {
            if (down) keyboard.local(false);
        } else {
            if (!capturing() || !keyboard.ready() || GetForegroundWindow() != nativeWindow) return false;
            if (keyboard.hooked() || keyboard.localHold(unsigned(event.wParam), down)) return false;
            const auto held = [](int key) { return GetKeyState(key) < 0; };
            if (down && event.wParam == 'X' && held(VK_CONTROL) && held(VK_MENU) && held(VK_SHIFT)) {
                keyboard.local(true);
                return true;
            }
            if (event.wParam == VK_LWIN || event.wParam == VK_RWIN || held(VK_LWIN) || held(VK_RWIN)
                || (held(VK_MENU) && (event.wParam == VK_F4 || event.wParam == VK_TAB))
                || (held(VK_CONTROL) && event.wParam == VK_ESCAPE)) return false;
            if (keyboard.handlePaste(unsigned(event.wParam), down, held(VK_CONTROL) && !held(VK_MENU)
                && !held(VK_SHIFT))) return true;
            const auto raw = unsigned((static_cast<std::uintptr_t>(event.lParam) >> 16) & 0x1ff);
            const auto scan = KeyboardRoute::scanFor(unsigned(event.wParam), raw & 0xff, raw & 0x100);
            if (scan) sendInput({down ? InputKind::keyDown : InputKind::keyUp, scan});
        }
        if (result) *result = 0;
        return true;
    }
    default:
        return false;
    }
}

void RemoteInput::Impl::takeInputWhenReady()
{
    auto* remoteDisplay = presentation.window();
    if (capturing() && remoteDisplay && remoteDisplay->isActive()) {
        if (needsCursorClip()) updateCursorClip();
        if (captureArea && captureArea->isEnabled() && captureArea->hasActiveFocus())
            keyboard.activate(nativeWindow, remoteDisplay->visibility() == QWindow::FullScreen, localMessage);
        return;
    }
    if (keyboard.held() || !autoCapturePending || !canCapture() || !remoteDisplay || !remoteDisplay->isActive()
        || !captureArea || !captureArea->isEnabled()) return;
    // MouseArea cancels the request on exit. Keep local clicks and shortcuts local.
    // KeyboardCapture checks modifiers again when the peer confirms capture.
    for (const int key : {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2,
                          VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN, VK_F12})
        if (GetAsyncKeyState(key) & 0x8000) return;
    resumeCapture = true;
    autoCapturePending = false;
    localMessage.clear();
    nativeWindow = reinterpret_cast<HWND>(remoteDisplay->winId());
    captureArea->forceActiveFocus(Qt::OtherFocusReason);
    view.capture = CaptureState::acquiring;
    session.post([useCursor = cursorTurn](Session& current) { current.acquireInput(useCursor); });
    notifyStatus();
}

bool RemoteInput::Impl::surfaceContainsCursor() const
{
    return captureArea && captureArea->isEnabled()
        && captureArea->contains(captureArea->mapFromGlobal(QCursor::pos()));
}

QPointF RemoteInput::Impl::areaPosition(const InputEvent& position) const
{
    return {position.x * (captureArea->width() - 1) / 65535.0,
            position.y * (captureArea->height() - 1) / 65535.0};
}

void RemoteInput::Impl::updateGameTurn()
{
    if (!capturing() || !captureArea || !captureArea->isEnabled() || GetForegroundWindow() != nativeWindow) {
        gameTurn.reset();
        return;
    }
    if (const auto origin = gameTurn.update(view.mode)) {
        releaseCursorClip();
        const auto screen = captureArea->mapToGlobal(areaPosition(*origin)).toPoint();
        if (QCursor::pos() != screen) QCursor::setPos(screen);
        desktopPosition = *origin;
        sendInput(desktopPosition);
    }
}

void RemoteInput::Impl::updateCursorClip()
{
    auto* remoteDisplay = captureArea ? captureArea->window() : nullptr;
    if (sizingOrMoving || !needsCursorClip() || !nativeWindow
        || GetForegroundWindow() != nativeWindow
        || !captureArea || !captureArea->isEnabled() || !remoteDisplay
        || remoteDisplay->width() <= 0 || remoteDisplay->height() <= 0
        || captureArea->width() < 8.0 || captureArea->height() < 8.0) {
        releaseCursorClip();
        return;
    }
    RECT client{};
    if (!GetClientRect(nativeWindow, &client)) {
        releaseCursorClip();
        return;
    }
    POINT topLeft{client.left, client.top};
    POINT bottomRight{client.right, client.bottom};
    if (!ClientToScreen(nativeWindow, &topLeft) || !ClientToScreen(nativeWindow, &bottomRight)
        || bottomRight.x - topLeft.x < 8 || bottomRight.y - topLeft.y < 8) {
        releaseCursorClip();
        return;
    }
    const QRectF sceneRect = captureArea->mapRectToScene(QRectF(0, 0, captureArea->width(), captureArea->height()));
    const double winWidth = remoteDisplay->width();
    const double winHeight = remoteDisplay->height();
    const double clientWidth = static_cast<double>(bottomRight.x - topLeft.x);
    const double clientHeight = static_cast<double>(bottomRight.y - topLeft.y);
    const double leftRatio = std::clamp(sceneRect.left() / winWidth, 0.0, 1.0);
    const double topRatio = std::clamp(sceneRect.top() / winHeight, 0.0, 1.0);
    const double rightRatio = std::clamp(sceneRect.right() / winWidth, 0.0, 1.0);
    const double bottomRatio = std::clamp(sceneRect.bottom() / winHeight, 0.0, 1.0);
    RECT clip{
        topLeft.x + static_cast<LONG>(std::ceil(leftRatio * clientWidth)) + 2,
        topLeft.y + static_cast<LONG>(std::ceil(topRatio * clientHeight)) + 2,
        topLeft.x + static_cast<LONG>(std::floor(rightRatio * clientWidth)) - 2,
        topLeft.y + static_cast<LONG>(std::floor(bottomRatio * clientHeight)) - 2
    };
    if (clip.right - clip.left < 4 || clip.bottom - clip.top < 4) {
        releaseCursorClip();
        return;
    }
    if (const auto* origin = gameTurn.anchor()) {
        // Keep the hidden desktop cursor at the press point. WM_INPUT still reports relative motion.
        const auto point = captureArea->mapToScene(areaPosition(*origin));
        const auto x = std::clamp(topLeft.x + qRound(point.x() * clientWidth / winWidth), clip.left, clip.right - 1);
        const auto y = std::clamp(topLeft.y + qRound(point.y() * clientHeight / winHeight), clip.top, clip.bottom - 1);
        clip = {x, y, x + 1, y + 1};
    }
    RECT activeClip{};
    if (cursorClipped && GetClipCursor(&activeClip) && EqualRect(&activeClip, &clip)) return;
    if (ClipCursor(&clip)) cursorClipped = true;
    else releaseCursorClip();
}

void RemoteInput::Impl::releaseCursorClip()
{
    if (!cursorClipped) return;
    ClipCursor(nullptr);
    cursorClipped = false;
}

void RemoteInput::Impl::setRawInput(bool enabled)
{
    if (rawInputAvailable == enabled) return;
    RAWINPUTDEVICE device{0x01, 0x02, enabled ? 0UL : RIDEV_REMOVE, enabled ? nativeWindow : nullptr};
    if (RegisterRawInputDevices(&device, 1, sizeof(device))) rawInputAvailable = enabled;
}

void RemoteInput::Impl::updateState()
{
    setRawInput(capturing() && gameMouse() && captureArea);
    if (!capturing() && keyboard.ready()) keyboard.release();
    updateGameTurn();
    if (!capturing() || !gameMouse()) {
        relativeMoveTimer.stop();
        gameMouseMotion.reset();
    }
    updateCursorClip();
    if (!captureArea) return;
    const bool active = capturing();
    const auto cursor = active && !gameTurn.anchor() && presentation.usesLocalCursor() ? view.cursor : nullptr;
    if (active == surfaceCursorActive && cursor == surfaceCursor) return;
    surfaceCursorActive = active;
    surfaceCursor = cursor;
    if (!active) {
        captureArea->unsetCursor();
    } else if (!cursor) {
        captureArea->setCursor(QCursor(Qt::BlankCursor));
    } else if (cursor->systemArrow) {
        captureArea->setCursor(QCursor(Qt::ArrowCursor));
    } else {
        const QImage image(reinterpret_cast<const uchar*>(cursor->premultipliedArgb.data()),
                           cursor->width, cursor->height, QImage::Format_ARGB32_Premultiplied);
        captureArea->setCursor(QCursor(QPixmap::fromImage(image), cursor->hotX, cursor->hotY));
    }
}

void RemoteInput::Impl::flushRelativeMove()
{
    relativeMoveTimer.stop();
    const auto now = GameMouseMotion::Clock::now();
    while (const auto delta = gameMouseMotion.flush(now))
        sendInput({InputKind::relativeMove, delta->first, delta->second});
}

void RemoteInput::Impl::sendInput(InputEvent event)
{
    session.sendInput(event);
}

RemoteInput::RemoteInput(SessionService& session, SessionStatus& status, const DesktopPresentation& presentation,
                         QString& localMessage, std::function<void()> notifyStatus)
    : impl(std::make_unique<Impl>(session, status, presentation, localMessage, std::move(notifyStatus))) {}

RemoteInput::~RemoteInput() = default;

QAbstractNativeEventFilter* RemoteInput::eventFilter() const { return impl.get(); }
void RemoteInput::setShortcutMode(int mode) { impl->keyboard.mode = mode; }
bool RemoteInput::cursorTurn() const { return impl->cursorTurn; }
void RemoteInput::setCursorTurn(bool enabled) { impl->cursorTurn = enabled; }
void RemoteInput::setLocalActions(std::function<void()> released, std::function<void()> toggleFullScreen,
                                  std::function<bool()> pasteFiles)
{
    impl->keyboard.pasteFiles = std::move(pasteFiles);
    impl->keyboard.forward = [this](InputEvent event) { impl->session.sendInput(event); };
    impl->keyboard.local = [this, released = std::move(released), toggle = std::move(toggleFullScreen)](bool full) {
        release();
        if (full) toggle();
        else released();
    };
}
void RemoteInput::setSurface(QQuickItem* area) { impl->setSurface(area); }
void RemoteInput::enterSurface() { impl->enterSurface(); }
void RemoteInput::release() { impl->release(); }
void RemoteInput::reset() { impl->reset(); }
void RemoteInput::takeInputWhenReady() { impl->takeInputWhenReady(); }
void RemoteInput::updateState() { impl->updateState(); }
int RemoteInput::gameMouseSpeedPercent() const { return impl->gameMouseSpeedPercent(); }
void RemoteInput::setGameMouseSpeedPercent(int percent) { impl->setGameMouseSpeedPercent(percent); }
void RemoteInput::pointer(double x, double y) { impl->pointer(x, y); }
void RemoteInput::button(int value, bool down) { impl->button(value, down); }
void RemoteInput::wheel(int vertical, int horizontal) { impl->wheel(vertical, horizontal); }

std::string_view RemoteInput::surfaceCursorStyle() const
{
    if (!impl->surfaceCursorActive) return "default";
    if (!impl->surfaceCursor) return "blank";
    return impl->surfaceCursor->systemArrow ? "arrow" : "custom";
}

bool RemoteInput::capturing() const { return impl->capturing(); }
bool RemoteInput::engaged() const { return impl->engaged(); }
bool RemoteInput::gameMouse() const { return impl->gameMouse(); }
bool RemoteInput::canReadRawInput() const { return impl->canReadRawInput(); }
}
