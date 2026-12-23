module;
#include <windows.h>
#include <dxgi1_2.h>
#include <QJsonObject>

module kivovik.session;
import :stream_log;
import :cursor_motion;
import :cursor_output;
import std;

namespace kivovik {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

using namespace cursor_detail;

QString cursorMode(HMONITOR monitor, std::optional<bool> separate, Motion& system)
{
    CURSORINFO cursor{sizeof(CURSORINFO)};
    const bool known = GetCursorInfo(&cursor);
    LARGE_INTEGER sampled;
    QueryPerformanceCounter(&sampled);
    if (known && (cursor.flags & CURSOR_SHOWING) && !(cursor.flags & CURSOR_SUPPRESSED)
        && MonitorFromPoint(cursor.ptScreenPos, MONITOR_DEFAULTTONULL) == monitor) {
        system.observe(cursor.ptScreenPos, sampled.QuadPart);
        if (!separate.has_value()) return QStringLiteral("unknown");
        return *separate ? QStringLiteral("hardware") : QStringLiteral("possibly_composited");
    }
    system.resetPosition();
    if (!known) return QStringLiteral("unknown");
    if (!(cursor.flags & CURSOR_SHOWING) || (cursor.flags & CURSOR_SUPPRESSED)) return QStringLiteral("hidden");
    return QStringLiteral("other_monitor");
}
}

struct ControllerCursorMonitor::Impl {
    std::mutex mutex;
    std::condition_variable changed;
    CursorDisplay target;
    bool stopping = false;
    const bool useDuplication = qgetenv("KIVOVIK_CURSOR_DXGI") != "0";
    std::jthread worker{[this] { run(); }};

    ~Impl()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        changed.notify_one();
        worker.join();
    }

    void run()
    {
        std::unique_lock lock(mutex);
        while (!stopping) {
            changed.wait(lock, [&] { return stopping || target.monitor; });
            if (stopping) return;
            auto display = target;
            lock.unlock();
            sample(display);
            lock.lock();
        }
    }

    void sample(CursorDisplay display)
    {
        const auto monitor = reinterpret_cast<HMONITOR>(display.monitor);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        GetMonitorInfoW(monitor, &info);
        CursorOutput output(monitor);
        const auto opened = Clock::now();
        std::optional<bool> separate;
        Motion system, dxgi;
        std::vector<double> vblanks;
        std::int64_t lastBlank = 0;
        std::map<QString, int> modes;
        QString mode;
        int updates = 0;
        auto start = Clock::now();
        const auto report = [&](Clock::time_point now) {
            if (modes.empty()) return;
            QJsonObject counts;
            for (const auto& [name, count] : modes) counts.insert(name, count);
            QJsonObject event{{"event", "cursor_sample"}, {"display", QString::fromWCharArray(info.szDevice)},
                {"durationMs", streamElapsedMs(start, now)}, {"inputCaptured", display.inputCaptured},
                {"localCursor", display.localCursor}, {"fullscreen", display.fullscreen},
                {"surfaceCursor", QString::fromStdString(display.surfaceCursor)}, {"cursorMode", mode},
                {"modeSamples", counts}, {"configuredHz", rounded(display.refreshHz)},
                {"systemMove", system.take()}, {"dxgiMove", dxgi.take()}, {"pointerUpdates", updates},
                {"dxgiEnabled", useDuplication}, {"foreground", display.foreground}, {"boostHeld", display.boostHeld}};
            if (!vblanks.empty())
                event.insert("vblankHz", rounded(1000.0 * vblanks.size() / std::accumulate(vblanks.begin(), vblanks.end(), 0.0)));
            event.insert("vblank", intervals(vblanks));
            if (FAILED(output.outputResult)) event.insert("outputError", QString::number(UINT(output.outputResult), 16));
            if (useDuplication && FAILED(output.dxgiResult)) event.insert("dxgiError", QString::number(UINT(output.dxgiResult), 16));
            recordStreamEvent(false, display.traceId, std::move(event));
            start = now;
            modes.clear();
            updates = 0;
        };

        for (;;) {
            const auto ticks = output.wait(useDuplication);
            if (output.reopened) {
                lastBlank = 0;
                system.resetPosition();
            }
            if (SUCCEEDED(output.outputResult)) {
                if (lastBlank && ticks > lastBlank) vblanks.push_back(milliseconds(ticks - lastBlank));
                lastBlank = ticks;
            } else {
                lastBlank = 0;
            }
            if (const auto frame = output.pointerUpdate()) {
                ++updates;
                separate = frame->PointerPosition.Visible != FALSE;
                if (!*separate || frame->PointerShapeBufferSize) dxgi.resetPosition();
                if (*separate) dxgi.observe(frame->PointerPosition.Position, frame->LastMouseUpdateTime.QuadPart);
            } else if (FAILED(output.dxgiResult)) {
                separate.reset();
                dxgi.resetPosition();
            }
            mode = cursorMode(monitor, separate, system);
            ++modes[mode];
            const auto now = Clock::now();
            std::unique_lock lock(mutex);
            const bool done = stopping || target.traceId != display.traceId || target.monitor != display.monitor
                || target.refreshHz != display.refreshHz || (FAILED(output.outputResult) && now - opened >= 5s);
            if (!done && now - start < 1s && target == display) continue;
            const auto next = target;
            lock.unlock();
            report(now);
            if (done) return;
            if (next != display) {
                display = next;
                system.resetPosition();
                dxgi.resetPosition();
            }
        }
    }
};

ControllerCursorMonitor::ControllerCursorMonitor() = default;
ControllerCursorMonitor::~ControllerCursorMonitor() = default;

void ControllerCursorMonitor::observe(CursorDisplay display)
{
    if (display.traceId.empty()) display = {};
    if (!impl && !display.monitor) return;
    if (!impl) impl = std::make_unique<Impl>();
    {
        std::lock_guard lock(impl->mutex);
        if (impl->target == display) return;
        impl->target = std::move(display);
    }
    impl->changed.notify_one();
}
}
