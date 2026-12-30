#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QTimer>

import std;
import video_lab.options;
import video_lab.source;
import video_lab.run_result;

using namespace kivovik;

class Host : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList adapters READ adapters CONSTANT)
    Q_PROPERTY(QString status MEMBER status NOTIFY changed)
    Q_PROPERTY(QString pairing MEMBER pairing NOTIFY changed)
    Q_PROPERTY(bool running READ running NOTIFY changed)
    Q_PROPERTY(bool automatic READ automatic CONSTANT)
    Q_PROPERTY(QString summary READ summary CONSTANT)
public:
    explicit Host(lab::Options options) : options(std::move(options))
    {
        connect(&timer, &QTimer::timeout, this, &Host::poll);
        connect(&client, &QProcess::readyReadStandardOutput, this, &Host::readClient);
        connect(&client, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) finish(client.errorString(), 1);
        });
        connect(&client, &QProcess::finished, this, [this](int code, QProcess::ExitStatus result) {
            if (!running()) return;
            readClient();
            const auto error = QString::fromUtf8(client.readAllStandardError()).trimmed();
            const int statusCode = run.childExit(result == QProcess::NormalExit, code);
            if (statusCode == 0) finish(tr("接收端已结束，已验证硬编和硬解。"), 0);
            else if (statusCode == lab::RunResult::cancelled) finish(tr("接收端已取消限时测试。"), statusCode);
            else finish(error.isEmpty() ? tr("接收端未完成硬件验证。") : error.right(450), 1);
        });
    }

    ~Host() override { stop(); }

    Q_INVOKABLE void closing() { run.close(); }
    int exitCode(int code) const { return run.exitCode(code); }

    QStringList adapters() const
    {
        QStringList names;
        for (const auto& gpu : options.adapters)
            names << QStringLiteral("%1    %2").arg(names.size()).arg(QString::fromStdWString(gpu.name));
        return names;
    }

    bool running() const { return session.has_value(); }
    bool manual() const { return options.hostOnly; }
    bool automatic() const { return options.autoStart; }
    QString summary() const
    {
        if (!automatic()) return {};
        const auto video = options.video;
        const auto label = video.codec == VideoCodec::h264 ? "H.264" : video.codec == VideoCodec::hevc ? "HEVC" : "AV1";
        return tr("%1   ·   %2   ·   %3×%4   ·   %5 FPS   ·   %6 Mbps %7   ·   %8")
            .arg(label).arg(video.chroma444 ? "4:4:4" : "4:2:0").arg(video.display.width)
            .arg(video.display.height).arg(video.frameRate).arg(video.bitrate / 1'000'000)
            .arg(options.fixedBitrate ? tr("固定") : tr("动态")).arg(options.gpuInput ? "GPU" : "CPU");
    }

    Q_INVOKABLE void start(int enc, int dec, const QString& codec, const QString& size, int fps, int mbps, bool paired, bool fixed, bool gpu)
    {
        if (running()) return;
        try {
            options.configure(enc, dec, codec, size, fps, mbps, paired, fixed, gpu);
            launch();
        } catch (const std::exception& e) {
            finish(QString::fromUtf8(e.what()), 1);
        }
    }

    void launch()
    {
        run = {options.seconds > 0 && !manual()};
        hosting = false;
        loggedTrace.clear();
        encoderVerified = false;
        peerCode.clear();
        auto source = std::make_shared<lab::Source>(options);
        session.emplace(L"video-lab-sender", [](InputEvent) { return false; },
            [source](VideoSettings settings, VideoCaptureRate rate) { return source->capture(settings, std::move(rate)); },
            source->capabilities());
        const auto view = session->call([this](Session& s) {
            s.setListening(true, static_cast<std::uint16_t>(options.port), ListenScope::loopback);
            s.setAudioSharing(false);
        });
        if (!view.listenEnabled) {
            finish(tr("无法监听本机端口 %1。%2").arg(options.port).arg(QString::fromStdWString(view.message)), 1);
            return;
        }
        status = tr("正在等待接收端连接 127.0.0.1:%1").arg(options.port);
        if (!manual()) {
            auto args = options.clientArguments(session->deviceId());
            if (options.video.chroma444) args << "--444";
            if (options.swapTiming) args << "--swap-timing";
            client.start(QCoreApplication::applicationFilePath(), args);
        }
        elapsed.start();
        timer.start(50);
        emit changed();
    }

    Q_INVOKABLE void approve()
    {
        if (!running() || pairing.isEmpty()) return;
        session->call([code = pairing.toStdString()](Session& s) { s.confirmPairing(s.status().pairingCode == code); });
        pairing.clear();
        emit changed();
    }

    Q_INVOKABLE void stop()
    {
        timer.stop();
        session.reset();
        if (client.state() != QProcess::NotRunning) {
            client.terminate();
            if (!client.waitForFinished(2000)) {
                client.kill();
                client.waitForFinished();
            }
        }
        pairing.clear();
        status = tr("已停止。可调整参数后重新测试。");
        emit changed();
    }

signals:
    void changed();

private:
    lab::Options options;
    std::optional<SessionService> session;
    QProcess client;
    QTimer timer;
    QElapsedTimer elapsed;
    QString status = tr("仅在本机传输模拟画面，不采集桌面。");
    QString pairing;
    QByteArray peerCode;
    lab::RunResult run{options.seconds > 0 && !manual()};
    bool hosting = false;
    std::string loggedTrace;
    bool encoderVerified = false;

    void readClient()
    {
        while (client.canReadLine()) {
            const auto line = client.readLine().trimmed();
            if (line.startsWith("PAIR ")) peerCode = line.mid(5);
            else {
                const auto text = line.toStdString();
                run.observe(text);
                std::cout << text << std::endl;
            }
        }
    }

    void finish(const QString& message, int code)
    {
        code = run.finish(code);
        stop();
        status = message;
        emit changed();
        if (code) std::cerr << message.toStdString() << std::endl;
        if (options.autoStart) QCoreApplication::exit(code);
    }

    void poll()
    {
        if (!running()) return;
        const auto snapshot = session->snapshot();
        const auto& view = snapshot.status;
        if (!view.traceId.empty() && loggedTrace != view.traceId) {
            loggedTrace = view.traceId;
            encoderVerified = false;
            options.deviceInfo(true).record(loggedTrace, true, "selected");
        }
        if (!encoderVerified && !loggedTrace.empty() && snapshot.videoEncoder == VideoEncoder::hardware) {
            options.deviceInfo(true).record(loggedTrace, true, "active");
            encoderVerified = true;
        }
        if (!snapshot.captureError.empty()) {
            options.deviceInfo(true).record(loggedTrace, true, "capture_error", snapshot.captureError);
            finish(QString::fromStdString(snapshot.captureError), 1);
            return;
        }
        if (!manual() && !hosting && elapsed.elapsed() > 20000) {
            finish(tr("连接超时，请检查本机端口和接收端。"), 1);
            return;
        }
        if (view.state == SessionState::pairing) {
            if (manual()) {
                const auto code = QString::fromStdString(view.pairingCode);
                if (code != pairing) {
                    pairing = code;
                    emit changed();
                }
            } else if (!peerCode.isEmpty()) {
                const bool match = peerCode.toStdString() == view.pairingCode;
                session->call([match](Session& s) { s.confirmPairing(match); });
                if (!match) finish(tr("配对码不匹配，已拒绝连接。"), 1);
            }
            return;
        }
        if (!pairing.isEmpty()) {
            pairing.clear();
            emit changed();
        }
        if (view.state == SessionState::hosting) {
            hosting = true;
            const auto& gpu = options.adapters[options.encoder];
            const auto message = tr("#%1 %2  ·  %3  ·  %4").arg(options.encoder).arg(QString::fromStdWString(gpu.name),
                QString::fromStdWString(gpu.encoder), snapshot.videoEncoder ? tr("正在发送") : tr("正在初始化"));
            if (status != message) {
                status = message;
                emit changed();
            }
        } else if (manual() && hosting) {
            finish(tr("连接已结束。"), 0);
        }
    }
};

int runHost(lab::Options options)
{
    const bool start = options.autoStart;
    Host host(std::move(options));
    QQmlApplicationEngine engine;
    engine.setInitialProperties({{"lab", QVariant::fromValue(static_cast<QObject*>(&host))}});
    engine.loadFromModule("VideoLab", "Sender");
    if (engine.rootObjects().isEmpty()) return 1;
    if (start) QTimer::singleShot(0, &host, [&host] {
        try { host.launch(); }
        catch (const std::exception& e) {
            std::cerr << e.what() << std::endl;
            QCoreApplication::exit(1);
        }
    });
    return host.exitCode(QCoreApplication::exec());
}

#include "host.moc"
