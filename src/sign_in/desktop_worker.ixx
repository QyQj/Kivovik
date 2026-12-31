module;
#include <windows.h>
#include <timeapi.h>
#include <QScopeGuard>
#include <QCoreApplication>
#include <QTimer>
#include <QWinEventNotifier>

export module kivovik.desktop_worker;

import std;
import kivovik.sign_in;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
import kivovik.input;
import kivovik.video;
import kivovik.audio;
import kivovik.worker_video;
import kivovik.desktop_layout;
import kivovik.input_desktop;

namespace kivovik::sign_in {
namespace {
using namespace kivovik::host;
using namespace std::chrono_literals;

bool systemAccount()
{
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_USER) std::byte data[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD bytes{};
    const auto ok = GetTokenInformation(token, TokenUser, data, sizeof(data), &bytes)
        && IsWellKnownSid(reinterpret_cast<TOKEN_USER*>(data)->User.Sid, WinLocalSystemSid);
    CloseHandle(token);
    return ok;
}

void playInput(std::stop_token stop, DesktopExchange& exchange)
{
    auto& data = exchange.state();
    InputDesktop desktop(data);
    Playback playback;
    auto* channel = exchange.pointers();
    if (channel) {
        channel->reportsInput = true;
        channel->supportsLockKeys = desktop.onUserDesktop();
    }
    auto previous = DesktopTarget::none;
    std::uint32_t inputEpoch = 0;
    while (!stop.stop_requested() && !data.closing) {
        const bool input = exchange.wait(Signal::input, 40);
        const bool inactive = channel && !data.survey;
        if (previous == DesktopTarget::user && (inactive || !data.presented || !desktop.stillActive()
            || !playback.activeDesktop())) {
            playback.releaseAll();
            previous = DesktopTarget::none;
        }
        if (!input) {
            if (channel) channel->supportsLockKeys = desktop.onUserDesktop();
            continue;
        }
        const auto id = data.inputId.load();
        if (data.closing || id == data.appliedId) continue;
        auto event = data.input;
        std::optional<GameTurnMode> turn;
        if (event.kind == InputKind::cursorDelta) turn = GameTurnMode::controllerCurve;
        if (event.kind == InputKind::rawTurn) turn = GameTurnMode::raw;
        if (turn) event.kind = InputKind::relativeMove;
        const bool locks = event.kind == InputKind::lockKeys;
        const auto target = desktop.inputTarget(locks);
        const bool switching = !data.presented || (locks && (!channel || !data.user)) || (data.user
            ? inactive || target != DesktopTarget::user || data.target != DesktopTarget::user
            : !signInInputReady(target, data.inputTarget, data.target, data.visibleTarget));
        // Ignore stale packets without revoking the controller's input grant.
        const auto nextEpoch = channel ? channel->inputEpoch.load() : 0;
        if (!switching && (target != previous || nextEpoch != inputEpoch)) {
            playback.releaseAll();
            playback.bindDesktop(data.user && data.survey ? desktopGeometry() : std::nullopt);
            previous = target;
            inputEpoch = nextEpoch;
        }
        SetLastError(ERROR_SUCCESS);
        const bool skip = switching || (locks && !playback.supportsLockKeys());
        const bool applied = !skip && playback.apply(event, data.user ? turn : std::nullopt);
        data.accepted = skip || applied;
        if (!data.accepted) {
            const auto error = GetLastError();
            if (!desktop.stillActive() || data.closing || !data.presented) data.accepted = true;
            else data.playbackError = error ? error : ERROR_GEN_FAILURE;
        }
        data.injection = !applied || !data.user ? MouseInjection{.skipped = true} : playback.lastInjection();
        data.appliedId = id;
        exchange.signal(Signal::applied);
    }
}

void samplePointer(DesktopExchange& exchange, std::uintptr_t& previous)
{
    auto& data = exchange.state();
    if (data.survey) {
        auto* channel = exchange.pointers();
        const auto pointer = observePointer(channel && channel->refreshDevices.exchange(false));
        if (channel) channel->publish(pointer);
        else if (pointer) {
            const auto pos = pointer->layout.normalized(pointer->position);
            if (pos) {
                data.pointerX = pos->x;
                data.pointerY = pos->y;
            }
            data.pointerVisible = pointer->visible || pointer->suppressed || !pos;
        }
    }
    if (!data.cursorEnabled) return;
    if (const auto cursor = cursorChange(previous, data.systemArrow)) {
        if (cursor->premultipliedArgb.size() > data.cursor.pixels.size()) return;
        ++data.cursorId;
        data.cursor.width = cursor->width;
        data.cursor.height = cursor->height;
        data.cursor.hotX = cursor->hotX;
        data.cursor.hotY = cursor->hotY;
        data.cursor.systemArrow = cursor->systemArrow;
        std::ranges::copy(cursor->premultipliedArgb, data.cursor.pixels.begin());
        ++data.cursorId;
    }
}

void captureAudio(std::stop_token stop, DesktopExchange& exchange)
{
    auto& data = exchange.state();
    try {
        audio::captureLoopback(stop, [&](const audio::Frame& frame) {
            if (!data.closing && data.recording && data.audio.push(frame)) exchange.signal(Signal::audio);
        });
    } catch (const std::exception&) {
        data.audioFailed = true;
        exchange.signal(Signal::audio);
    }
}

void updateFeedback(DesktopExchange& exchange, std::uintptr_t& previous, std::optional<std::jthread>& audioThread)
{
    auto& data = exchange.state();
    samplePointer(exchange, previous);
    if (data.recording && !audioThread && !data.audioFailed)
        audioThread.emplace([&exchange](std::stop_token stop) { captureAudio(stop, exchange); });
    if (!data.recording || data.audioFailed) audioThread.reset();
}

int serveSignIn(DesktopExchange& exchange, DesktopLayout& layout)
{
    auto& data = exchange.state();
    InputDesktop desktop(data, &layout);
    const auto until = GetTickCount64() + 1500;
    while (desktop.publish() == DesktopTarget::none) {
        if (layout.stopping() || data.closing || GetTickCount64() >= until)
            return ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION;
        Sleep(8);
    }
    WorkerVideo screen(exchange, CaptureBackend::dxgi, [&data] {
        // New capture threads start on the process desktop, even when the
        // dispatcher has already bound itself to the other sign-in desktop.
        thread_local InputDesktop source(data);
        const auto active = source.current();
        return active != DesktopTarget::none && active == data.target
            && (active == DesktopTarget::user) == data.user.load();
    });
    // Never queue a frame from an unverified desktop. LockApp can lose focus
    // just before Winlogon becomes active. Keep the exchange and capabilities.
    const auto resume = [&] {
        if (!desktop.canRetry()) return false;
        if (!screen.pipelined() && !screen.process({Operation::pause}).accepted) return false;
        const auto deadline = GetTickCount64() + 300;
        while (!layout.stopping() && desktop.canRetry() && GetTickCount64() < deadline) {
            Sleep(4);
            if (desktop.publish() != DesktopTarget::none) return true;
        }
        return false;
    };
    layout.update();
    std::optional<std::jthread> audioThread;
    auto previous = std::numeric_limits<std::uintptr_t>::max();
    auto nextFeedback = GetTickCount64();
    data.ready = true;
    while (!layout.stopping() && !data.closing) {
        const bool requested = exchange.wait(Signal::capture, 12);
        auto before = desktop.publish();
        if (before == DesktopTarget::none) {
            if (!resume()) break;
            before = data.target.load();
        }
        if (layout.stopping()) break;
        layout.update();
        if (before == DesktopTarget::user && data.user && GetTickCount64() >= nextFeedback) {
            nextFeedback = GetTickCount64() + 16;
            updateFeedback(exchange, previous, audioThread);
        }
        if (!requested) continue;
        const auto id = data.requestId.load();
        if (id == data.responseId) continue;
        const auto op = data.request.operation;
        const bool frame = op == Operation::capture || op == Operation::output;
        // The stream confirms the broker's owner check by changing data.user.
        // Until then only the encrypted login role is allowed to produce video.
        const bool waitingForOwner = before == DesktopTarget::user && !data.user;
        auto reply = op == Operation::checkDesktop
            ? Reply{.accepted = data.user && layout.canCapture() ? 1u : 0u}
            : frame && waitingForOwner ? Reply{.accepted = 1}
            : frame && !layout.canCapture() ? Reply{} : screen.process(data.request);
        const auto after = desktop.publish();
        if (layout.stopping() || (frame && !layout.canCapture())) break;
        if (after == DesktopTarget::none && !resume()) break;
        const bool firstUserImage = data.visibleTarget != DesktopTarget::user;
        const bool stale = data.target == DesktopTarget::user && (before != DesktopTarget::user
            || (reply.payloadSize && !currentUserFrame(reply, desktop.userSince, firstUserImage)));
        if (frame && (stale || (after == DesktopTarget::none && !screen.pipelined()))) {
            // No response has been signalled yet. The consumer cannot own this slot.
            if (reply.payloadSize) {
                data.produced = reply.slot;
                // A static desktop may never send another update. Reopen only
                // after a stale refresh so the next request acquires real pixels.
                if (stale && firstUserImage && reply.keyFrame) screen.discardCapture();
            }
            reply = {.accepted = 1};
        }
        // Both approved targets share the encrypted sign-in stream. Only a new
        // image can enable input after a change. A repeated frame cannot.
        if (frame && reply.payloadSize && before == after && newDesktopImage(reply))
            data.visibleTarget = after;
        data.reply = reply;
        data.responseId = id;
        exchange.signal(Signal::reply);
    }
    exchange.close();
    return ERROR_SUCCESS;
}

int serveDesktop(DesktopExchange& exchange, DesktopLayout& layout, bool user)
{
    auto& data = exchange.state();
    if (user && bootTarget() != data.session) return ERROR_ACCESS_DENIED;
    // The stream process's timer period does not cover this worker. Without
    // its own request a 1 ms DXGI poll can take a full 15.6 ms system tick.
    const bool precise = timeBeginPeriod(1) == TIMERR_NOERROR;
    const auto restoreTimer = qScopeGuard([precise] { if (precise) timeEndPeriod(1); });
    int count = 1;
    char program[] = "KivovikWorker";
    char* arguments[]{program, nullptr};
    QCoreApplication app(count, arguments);
    QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
    std::jthread input([&](std::stop_token stop) { playInput(stop, exchange); });
    if (!user) {
        // Keep Qt's hidden windows on the main thread so the dispatcher,
        // input and DXGI threads can bind their own desktops.
        std::packaged_task<int()> serve([&] { return serveSignIn(exchange, layout); });
        auto completed = serve.get_future();
        std::jthread dispatch(std::move(serve));
        dispatch.join();
        return completed.get();
    }
    InputDesktop desktop(data);
    if (desktop.publish() != DesktopTarget::user) return ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION;
    layout.update();
    std::optional<std::jthread> audioThread;
    std::uintptr_t previous = std::numeric_limits<std::uintptr_t>::max();
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (layout.stopping() || desktop.current() != DesktopTarget::user) {
            exchange.close();
            QCoreApplication::quit();
            return;
        }
        layout.update();
        updateFeedback(exchange, previous, audioThread);
    });
    poll.start(16ms);

    WorkerVideo screen(exchange);
    QWinEventNotifier capture(exchange.event(Signal::capture));
    QObject::connect(&capture, &QWinEventNotifier::activated, [&] {
        const auto id = data.requestId.load();
        if (layout.stopping() || desktop.current() != DesktopTarget::user) {
            exchange.close();
            QCoreApplication::quit();
            return;
        }
        if (id == data.responseId) return;
        const bool frame = data.request.operation == Operation::capture || data.request.operation == Operation::output;
        const auto reply = data.request.operation == Operation::checkDesktop
            ? Reply{.accepted = layout.canCapture() ? 1u : 0u}
            : frame && !layout.canCapture() ? Reply{} : screen.process(data.request);
        if (layout.stopping() || desktop.current() != DesktopTarget::user) {
            exchange.close();
            QCoreApplication::quit();
            return;
        }
        data.reply = frame && !layout.canCapture() ? Reply{} : reply;
        data.responseId = id;
        exchange.signal(Signal::reply);
    });
    data.ready = true;
    return app.exec();
}
}

export int restoreDesktop(std::wstring_view ticket)
{
    if (!systemAccount()) return ERROR_ACCESS_DENIED;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    DesktopLayout(ticket).finish();
    return ERROR_SUCCESS;
}

export int runDesktopWorker(std::wstring name, bool user)
{
    if (!systemAccount()) return ERROR_ACCESS_DENIED;
    const auto exchange = DesktopExchange::join(name, user);
    std::optional<DesktopLayout> layout;
    int result = ERROR_GEN_FAILURE;
    try {
        layout.emplace(std::wstring_view(name).substr(0, 32));
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        result = serveDesktop(*exchange, *layout, user);
    } catch (const std::exception& error) {
        qWarning("Desktop worker stopped: %s", error.what());
    }
    exchange->close();
    if (layout) layout->finish();
    return result;
}
}
