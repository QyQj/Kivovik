export module kivovik.remote_input;

extern "C++" {
class QAbstractNativeEventFilter;
class QQuickItem;
class QString;
}

import kivovik.session;
import kivovik.desktop_presentation;
import std;

namespace kivovik {

export class RemoteInput {
public:
    RemoteInput(SessionService& session, SessionStatus& status, const DesktopPresentation& presentation,
                QString& localMessage, std::function<void()> notifyStatus);
    ~RemoteInput();
    QAbstractNativeEventFilter* eventFilter() const;

    void setShortcutMode(int mode);
    GameTurnMode gameTurnMode() const;
    void setGameTurnMode(GameTurnMode mode);
    void setLocalActions(std::function<void()> released, std::function<void()> toggleFullScreen,
                         std::function<bool()> pasteFiles);
    void setSurface(QQuickItem* area);
    void enterSurface();
    void release();
    void reset();
    void takeInputWhenReady();
    void updateState();
    int gameMouseSpeedPercent() const;
    void setGameMouseSpeedPercent(int percent);
    void pointer(double x, double y);
    void button(int value, bool down);
    void wheel(int vertical, int horizontal);

    std::string_view surfaceCursorStyle() const;
    bool capturing() const;
    bool engaged() const;
    bool gameMouse() const;
    bool canReadRawInput() const;


private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
