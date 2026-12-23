#include <QElapsedTimer>
#include <QQmlApplicationEngine>
#include <QQuickGraphicsDevice>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>

import std;
import video_lab.options;
import video_lab.run_result;
import kivovik.desktop_item;
import kivovik.desktop_presentation;

using namespace kivovik;

class Client : public QObject {
    Q_OBJECT
    Q_PROPERTY(QQuickItem* desktopItem READ desktopItem CONSTANT)
    Q_PROPERTY(QString stats READ stats NOTIFY statsChanged)
    Q_PROPERTY(QString status MEMBER status NOTIFY statsChanged)
    Q_PROPERTY(QString pairing MEMBER pairing NOTIFY statsChanged)
    Q_PROPERTY(QString devices READ devices CONSTANT)
public:
    explicit Client(const lab::Options& options)
        : options(options), presentation(desktop, session, view, [this](DesktopEvent event) {
            if (event == DesktopEvent::textureError) fail(presentation.message());
            if (event == DesktopEvent::frame) checkFrame();
            if (event == DesktopEvent::stats) emit statsChanged();
        }) {}

    void open(QQuickWindow* window)
    {
        const auto luid = options.adapters[options.decoder].luid;
        window->setGraphicsDevice(QQuickGraphicsDevice::fromAdapter(quint32(luid), qint32(luid >> 32)));
        presentation.observeWindow(window, qEnvironmentVariableIsSet("KIVOVIK_CURSOR_DXGI"));
        if (options.swapTiming) {
            // DesktopPresentation records the frame number in its earlier direct connection.
            connect(window, &QQuickWindow::frameSwapped, this, [this, last = std::int64_t{}]() mutable {
                const auto frame = session.controllerProgress().swappedFrame.load();
                if (!frame || frame == last) return;
                last = frame;
                using namespace std::chrono;
                const auto us = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
                QMetaObject::invokeMethod(this, [frame, us] {
                    std::cout << "SWAP_US " << frame << ' ' << us << '\n';
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
        }
        connect(window, &QWindow::visibilityChanged, this, [this](QWindow::Visibility visibility) {
            if (options.seconds || visibility == QWindow::Hidden) return;
            const bool minimized = visibility == QWindow::Minimized;
            if (presentation.setMinimized(minimized) && !minimized) {
                lastSwap = elapsed.elapsed();
                if (firstSwap < 0) elapsed.restart();
            }
        });
        session.onUpdate([this] {
            QMetaObject::invokeMethod(this, &Client::receive, Qt::QueuedConnection);
        });
        session.post([this](Session& s) {
            s.connect({"127.0.0.1", static_cast<std::uint16_t>(options.port)}, options.peer, options.video);
        });
        connect(&timer, &QTimer::timeout, this, &Client::sample);
        elapsed.start();
        timer.start(250);
        window->show();
    }

    QQuickItem* desktopItem() const { return desktop.item(); }
    QString stats() const { return presentation.stats(); }
    QString devices() const
    {
        const auto& encoder = options.adapters[options.encoder];
        const auto& decoder = options.adapters[options.decoder];
        const auto sender = options.peer.empty() ? tr("手动发送端")
            : QStringLiteral("#%1 %2 (%3)").arg(options.encoder).arg(QString::fromStdWString(encoder.name), QString::fromStdWString(encoder.encoder));
        return tr("%1    →    #%2 %3 (D3D11VA)").arg(sender).arg(options.decoder).arg(QString::fromStdWString(decoder.name));
    }

    Q_INVOKABLE void closing() { run.close(); }
    int exitCode(int code) const { return run.exitCode(code); }

    Q_INVOKABLE void approve()
    {
        session.post([](Session& s) { s.confirmPairing(true); });
        elapsed.restart();
        pairing.clear();
        emit statsChanged();
    }

signals:
    void statsChanged();

private:
    const lab::Options& options;
    DesktopItem desktop;
    lab::RunResult run{options.seconds > 0};
    QTimer timer;
    QElapsedTimer elapsed;
    QString status = tr("正在建立本机连接…");
    QString pairing;
    SessionStatus view;
    SessionService session{L"video-lab-receiver", [](InputEvent) { return false; }};
    DesktopPresentation presentation;
    bool paired = false;
    bool checked = false;
    std::string loggedTrace;
    qint64 firstSwap = -1;
    qint64 lastSwap = 0;
    std::int64_t lastFrame = 0;

    void fail(const QString& message)
    {
        options.deviceInfo(false).record(loggedTrace, false, "receiver_error", message.toStdString());
        std::cerr << message.toStdString() << std::endl;
        QCoreApplication::exit(run.finish(1));
    }

    void checkFrame()
    {
        if (const auto& image = desktop.current()) {
            if (!image->hardwareDecoded || !image->d3d11RgbaTexture
                || !lab::textureMatches(image->d3d11RgbaTexture.get(), options.adapters[options.decoder].luid)) {
                fail(tr("没有在指定显卡上取得硬解纹理，测试已停止。"));
                return;
            }
            if (!checked) options.deviceInfo(false).record(loggedTrace, false, "active");
            checked = true;
        }
    }

    void receive()
    {
        auto snapshot = session.takeUpdate();
        const auto previous = view.state;
        view = std::move(snapshot.status);
        if (!view.traceId.empty() && view.traceId != loggedTrace) {
            loggedTrace = view.traceId;
            checked = false;
            options.deviceInfo(false).record(loggedTrace, false, "selected");
        }
        if (view.state == SessionState::pairing && !paired) {
            paired = true;
            if (!options.peer.empty()) {
                std::cout << "PAIR " << view.pairingCode << std::endl;
                approve();
            } else {
                pairing = QString::fromStdString(view.pairingCode);
                emit statsChanged();
            }
        }
        if (view.state == SessionState::idle && previous != SessionState::idle) {
            fail(QString::fromStdWString(view.message));
            return;
        }
        if (view.state != SessionState::controlling) return;
        if (previous != view.state) presentation.resetVideo();
        if (presentation.ready() && snapshot.frame) {
            const auto& frame = *snapshot.frame;
            if (!frame.bytes.empty() && (frame.encoder != VideoEncoder::hardware || frame.codec != options.video.codec
                || frame.chroma444 != options.video.chroma444 || frame.frameRate != options.video.frameRate
                || DisplayResolution{frame.width, frame.height} != options.video.display)) {
                fail(tr("实收帧的硬编、格式、分辨率、色度或帧率与测试请求不符。"));
                return;
            }
            presentation.decodeDesktop(std::move(*snapshot.frame));
        }
    }

    void sample()
    {
        // Keep the synthetic performance test free of desktop duplication unless explicitly requested.
        presentation.sampleDesktopStats(qEnvironmentVariableIsSet("KIVOVIK_CURSOR_DXGI") ? "video_test" : "");
        const auto now = elapsed.elapsed();
        const auto swapped = session.controllerProgress().swappedFrame.load();
        if (checked && swapped > lastFrame) {
            if (firstSwap < 0) {
                firstSwap = now;
                std::cout << "READY " << devices().toStdString() << "  DXGI LUID ";
                if (!options.peer.empty()) std::cout << options.adapters[options.encoder].luid << " -> ";
                std::cout << options.adapters[options.decoder].luid << std::endl;
            }
            lastFrame = swapped;
            lastSwap = now;
            status = tr("硬编与硬解已确认   ·   已呈现帧号 %1").arg(swapped);
            emit statsChanged();
        }
        if (!pairing.isEmpty() || presentation.minimized()) return;
        if (firstSwap < 0 && now > 20000) {
            fail(tr("首帧超时。%1 %2 %3").arg(QString::fromStdWString(view.message),
                QString::fromStdWString(view.videoSettingsMessage), presentation.message()));
        } else if (firstSwap >= 0 && now - lastSwap > 8000) {
            fail(tr("超过 8 秒没有新画面。%1").arg(presentation.message()));
        } else if (firstSwap >= 0 && options.seconds && now - firstSwap >= options.seconds * 1000) {
            std::cout << stats().toStdString() << "\nSWAPPED " << lastFrame << std::endl;
            QCoreApplication::exit(run.finish(lastFrame > 1 && now - lastSwap < 4000 ? 0 : 1));
        }
    }
};

int runClient(const lab::Options& options)
{
    Client client(options);
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{"lab", QVariant::fromValue(static_cast<QObject*>(&client))}});
    engine.loadFromModule("VideoLab", "Receiver");
    if (engine.rootObjects().isEmpty()) return 1;
    client.open(qobject_cast<QQuickWindow*>(engine.rootObjects().front()));
    const int code = client.exitCode(QCoreApplication::exec());
    if (options.seconds && !code) std::cout << "COMPLETE" << std::endl;
    return code;
}

#include "client.moc"
