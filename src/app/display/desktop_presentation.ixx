export module kivovik.desktop_presentation;

extern "C++" {
class QQuickWindow;
class QString;
class QSize;
}

export import kivovik.codec_load;
import kivovik.session;
import kivovik.desktop_images;
import std;

namespace kivovik {

export enum class DesktopEvent { frame, stats, codecLoad, diagnostics, status, releaseInput };

export class DesktopPresentation {
public:
    DesktopPresentation(DesktopImages& images, SessionService& session, const SessionStatus& status,
                        std::function<void(DesktopEvent)> notify);
    ~DesktopPresentation();

    void observeWindow(QQuickWindow* window);
    bool setMinimized(bool minimized);
    bool minimized() const;
    bool ready() const;
    QQuickWindow* window() const;
    bool hasFrame() const;
    bool usesLocalCursor() const;
    QSize sourceSize() const;
    QString source() const;
    QString loadingStage() const;
    const QString& message() const;
    const QString& diagnostics() const;
    const QString& stats() const;
    const CodecLoad& codecLoad() const;

    void resetVideo();
    void decodeDesktop(EncodedVideoFrame frame);
    void sampleDesktopStats();
    void refreshDesktopStats();


private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
