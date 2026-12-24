module;
#include <windows.h>
#include <QWinEventNotifier>

module kivovik.session:tray_video;

import std;
import kivovik.video;
import kivovik.worker_video;
import kivovik.desktop_exchange;
import kivovik.sign_in;

namespace kivovik {
// Lives on the desktop session's capture thread. This mapping is independent
// of the SYSTEM worker's input, audio and secure desktop mapping.
class TrayVideo {
public:
    explicit TrayVideo(std::wstring_view channel)
        : exchange(channel, false, true), data(exchange.state()),
          screen(exchange, CaptureBackend::wgc), capture(exchange.event(host::Signal::capture))
    {
        if (data.worker != GetCurrentProcessId() || !data.user || data.session != sign_in::currentSession()
            || !unlocked()) throw std::runtime_error("托盘采集会话已失效。");
        QObject::connect(&capture, &QWinEventNotifier::activated, &capture, [this] { respond(); });
        data.trayOffer = screen.process({host::Operation::capabilities});
        data.ready = unlocked();
    }

    ~TrayVideo() { exchange.close(); }

private:
    host::DesktopExchange exchange;
    host::DesktopData& data;
    sign_in::WorkerVideo screen;
    QWinEventNotifier capture;

    bool unlocked() const
    {
        return !data.closing && GetTickCount64() - data.tick.load() < 4000
            && sign_in::stateOf(data.session) == sign_in::SessionState::unlocked;
    }

    void respond()
    {
        const auto id = data.requestId.load();
        if (!unlocked()) {
            capture.setEnabled(false);
            exchange.close();
            return;
        }
        if (id == data.responseId) return;
        const auto command = data.request;
        data.reply = screen.process(command);
        if (!unlocked()) {
            exchange.close();
            return;
        }
        data.responseId = id;
        exchange.signal(host::Signal::reply);
    }
};
}
