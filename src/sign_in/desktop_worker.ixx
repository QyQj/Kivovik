module;
#include <windows.h>
#include <QCoreApplication>
#include <QGuiApplication>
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
import kivovik.session;
import kivovik.clipboard_sync;

namespace kivovik::sign_in {
namespace {
using namespace kivovik::host;
using namespace std::chrono_literals;

bool inputDesktop(bool user)
{
    const auto desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[64]{};
    DWORD bytes{};
    const bool result = GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &bytes)
        && _wcsicmp(name, user ? L"Default" : L"Winlogon") == 0;
    CloseDesktop(desktop);
    return result;
}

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

bool currentDesktop(const DesktopData& data)
{
    const auto tick = data.tick.load();
    if (data.closing || data.session != currentSession() || !tick || GetTickCount64() - tick > 4000) return false;
    const auto state = stateOf(data.session);
    if (data.user) return state == SessionState::unlocked && inputDesktop(true);
    return (state == SessionState::locked || state == SessionState::welcome)
        && bootTarget() == data.session && inputDesktop(false);
}

void playInput(std::stop_token stop, DesktopExchange& exchange)
{
    auto& data = exchange.state();
    Playback playback;
    while (!stop.stop_requested() && !data.closing) {
        if (!exchange.wait(Signal::input, 40)) continue;
        const auto id = data.inputId.load();
        if (data.closing || id == data.appliedId) continue;
        auto event = data.input;
        const bool turn = event.kind == InputKind::cursorDelta;
        if (turn) event.kind = InputKind::relativeMove;
        data.accepted = data.presented && inputDesktop(data.user) && playback.apply(event, turn && data.user);
        data.appliedId = id;
        exchange.signal(Signal::applied);
    }
}

void samplePointer(DesktopData& data, std::uintptr_t& previous)
{
    if (data.survey) {
        if (const auto pointer = observePointer()) {
            data.pointerX = pointer->horizontalPosition;
            data.pointerY = pointer->verticalPosition;
            data.pointerVisible = pointer->visible;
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
}

export int runDesktopWorker(std::wstring name, bool user)
{
    if (user == systemAccount()) return ERROR_ACCESS_DENIED;
    const auto exchange = DesktopExchange::join(name, user);
    auto& data = exchange->state();
    const auto until = GetTickCount64() + 1500;
    while (!currentDesktop(data)) {
        if (data.closing || GetTickCount64() >= until) return ERROR_REQUIRES_INTERACTIVE_WINDOWSTATION;
        Sleep(30);
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int count = 1;
    char program[] = "KivovikWorker";
    char* arguments[]{program, nullptr};
    std::unique_ptr<QCoreApplication> app;
    if (user) app = std::make_unique<QGuiApplication>(count, arguments);
    else app = std::make_unique<QCoreApplication>(count, arguments);
    QCoreApplication::setLibraryPaths({QCoreApplication::applicationDirPath()});
    std::optional<SessionRuntime> runtime;
    std::optional<SessionService> desktop;
    std::optional<ClipboardSync> clipboard;
    if (user) {
        runtime.emplace();
        desktop.emplace(AuthorizationPolicy::desktop, name);
        clipboard.emplace(*desktop, [](FileRequest) {});
        desktop->onUpdate([&] {
            QMetaObject::invokeMethod(app.get(), [&] {
                if (!currentDesktop(data)) return;
                auto snapshot = desktop->takeUpdate();
                clipboard->setSession(snapshot.status);
                if (snapshot.clipboard) clipboard->receive(std::move(*snapshot.clipboard));
            }, Qt::QueuedConnection);
        });
    }

    std::jthread input([&](std::stop_token stop) { playInput(stop, *exchange); });
    std::optional<std::jthread> audioThread;
    std::uintptr_t previous = std::numeric_limits<std::uintptr_t>::max();
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (!currentDesktop(data)) {
            exchange->close();
            app->quit();
            return;
        }
        if (!user) return;
        samplePointer(data, previous);
        if (data.recording && !audioThread && !data.audioFailed)
            audioThread.emplace([&](std::stop_token stop) { captureAudio(stop, *exchange); });
        if (!data.recording || data.audioFailed) audioThread.reset();
    });
    poll.start(16ms);

    WorkerVideo screen(*exchange);
    QWinEventNotifier capture(exchange->event(Signal::capture));
    QObject::connect(&capture, &QWinEventNotifier::activated, [&] {
        const auto id = data.requestId.load();
        if (!currentDesktop(data)) {
            exchange->close();
            app->quit();
            return;
        }
        if (id == data.responseId) return;
        const auto reply = screen.process(data.request);
        if (!currentDesktop(data)) {
            exchange->close();
            app->quit();
            return;
        }
        data.reply = reply;
        data.responseId = id;
        exchange->signal(Signal::reply);
    });
    data.ready = true;
    const auto result = app->exec();
    exchange->close();
    return result;
}
}
