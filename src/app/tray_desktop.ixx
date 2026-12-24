module;
#include <QObject>

export module kivovik.tray_desktop;

import std;
import kivovik.session;
import kivovik.sign_in;
import kivovik.clipboard_sync;

namespace kivovik {
// The GUI owns clipboard access. File sockets and video run on the two threads
// of this desktop session. Destroying it never quits the tray application.
export class TrayDesktop final : public QObject {
public:
    explicit TrayDesktop(std::wstring name)
        : channel(std::move(name)), desktop(AuthorizationPolicy::desktop, channel),
          clipboard(desktop, [](FileRequest) {})
    {
        desktop.onUpdate([this] {
            QMetaObject::invokeMethod(this, [this] {
                auto snapshot = desktop.takeUpdate();
                if (sign_in::stateOf(sign_in::currentSession()) != sign_in::SessionState::unlocked) return;
                clipboard.setSession(snapshot.status);
                if (snapshot.clipboard) clipboard.receive(std::move(*snapshot.clipboard));
            }, Qt::QueuedConnection);
        });
    }

    const std::wstring channel;

private:
    SessionService desktop;
    ClipboardSync clipboard;
};
}
