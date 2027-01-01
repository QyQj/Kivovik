export module kivovik.desktop_presentation;

extern "C++" {
class QQuickWindow;
class QString;
class QSize;
}

export import kivovik.codec_load;
import kivovik.session;
import kivovik.desktop_item;
import std;

namespace kivovik {

export enum class DesktopEvent { frame, message, stats, codecLoad, diagnostics, status, releaseInput, textureError };

export class DesktopPresentation {
public:
    DesktopPresentation(DesktopItem& item, SessionService& session, const SessionStatus& status,
                        std::function<void(DesktopEvent)> notify);
    ~DesktopPresentation();

    void observeWindow(QQuickWindow* window, bool allowRefreshBoost = true);
    bool setMinimized(bool minimized);
    bool minimized() const;
    bool ready() const;
    QQuickWindow* window() const;
    bool hasFrame() const;
    bool hasUserFrame() const;
    QString displayedVideoFormat() const;
    bool usesLocalCursor() const;
    QSize sourceSize() const;
    QString loadingStage() const;
    const QString& message() const;
    const QString& diagnostics() const;
    const QString& stats() const;
    const CodecLoad& codecLoad() const;

    void setFrameSkipping(bool allowDecode, bool allowRender);
    void resetVideo();
    void decodeDesktop(EncodedVideoFrame frame);
    void sampleDesktopStats(std::string_view surfaceCursor);
    void refreshDesktopStats();


private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
