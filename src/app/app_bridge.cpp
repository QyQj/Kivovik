#include <QDesktopServices>
#include <QDir>
#include <QUrl>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QTimer>
#include <QVariant>

import std;
import kivovik.app;
import kivovik.clipboard_sync;
import kivovik.tray_desktop;
import kivovik.settings;
import kivovik.session;
import kivovik.sign_in;
import kivovik.startup;
import kivovik.desktop_item;
import kivovik.desktop_presentation;
import kivovik.video_preferences;
import kivovik.screen_tabs;
import kivovik.connection_metrics;
import kivovik.rate_guidance;
import kivovik.remote_input;
import kivovik.remote_title_bar;
import kivovik.window_mode;

using namespace kivovik;

class AppBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject* files READ files CONSTANT)
    Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList trustedDevices READ trustedDevices NOTIFY devicesChanged)
    Q_PROPERTY(QString computerName READ computerName CONSTANT)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString discoveryText READ discoveryText NOTIFY devicesChanged)
    Q_PROPERTY(QString peerName READ peerName NOTIFY statusChanged)
    Q_PROPERTY(QString peerId READ peerId NOTIFY statusChanged)
    Q_PROPERTY(bool connecting READ connecting NOTIFY statusChanged)
    Q_PROPERTY(QString approvalText READ approvalText NOTIFY statusChanged)
    Q_PROPERTY(bool previewAvailable READ previewAvailable NOTIFY previewAvailableChanged)
    Q_PROPERTY(QString statusPlacement READ statusPlacement WRITE setStatusPlacement NOTIFY statusPlacementChanged)
    Q_PROPERTY(int actionLabelMode READ actionLabelMode WRITE setActionLabelMode NOTIFY actionLabelModeChanged)
    Q_PROPERTY(QString pairingCode READ pairingCode NOTIFY statusChanged)
    Q_PROPERTY(bool listening READ listening NOTIFY statusChanged)
    Q_PROPERTY(bool startupEnabled READ startupEnabled NOTIFY statusChanged)
    Q_PROPERTY(bool unattendedEnabled READ unattendedEnabled NOTIFY statusChanged)
    Q_PROPERTY(bool startupPending READ startupPending NOTIFY statusChanged)
    Q_PROPERTY(bool audioPlaying READ audioPlaying NOTIFY activityChanged)
    Q_PROPERTY(bool mouseActive READ mouseActive NOTIFY activityChanged)
    Q_PROPERTY(bool keyboardActive READ keyboardActive NOTIFY activityChanged)
    Q_PROPERTY(bool audioAllowed READ audioAllowed NOTIFY statusChanged)
    Q_PROPERTY(bool audioRequested READ audioRequested NOTIFY statusChanged)
    Q_PROPERTY(QString audioStatus READ audioStatus NOTIFY statusChanged)
    Q_PROPERTY(bool adaptiveAudio READ adaptiveAudio NOTIFY statusChanged)
    Q_PROPERTY(int audioPreference READ audioPreference NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(bool pairing READ pairing NOTIFY statusChanged)
    Q_PROPERTY(bool authorizing READ authorizing NOTIFY statusChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY statusChanged)
    Q_PROPERTY(bool controlling READ controlAvailable NOTIFY statusChanged)
    Q_PROPERTY(QString recoveryStage READ recoveryStage NOTIFY statusChanged)
    Q_PROPERTY(int reconnectAttempts READ reconnectAttempts NOTIFY statusChanged)
    Q_PROPERTY(int recoverySeconds READ recoverySeconds NOTIFY statusChanged)
    Q_PROPERTY(bool fileDragAvailable READ fileDragAvailable NOTIFY statusChanged)
    Q_PROPERTY(bool capturing READ capturing NOTIFY statusChanged)
    Q_PROPERTY(bool inputEngaged READ inputEngaged NOTIFY statusChanged)
    Q_PROPERTY(QString inputNotice READ inputNotice NOTIFY statusChanged)
    Q_PROPERTY(bool gameMouse READ gameMouse NOTIFY statusChanged)
    Q_PROPERTY(QString mouseBackend READ mouseBackend NOTIFY statusChanged)
    Q_PROPERTY(int gameTurnMode READ gameTurnMode WRITE setGameTurnMode NOTIFY gameTurnModeChanged)
    Q_PROPERTY(bool cursorTurnAvailable READ cursorTurnAvailable NOTIFY statusChanged)
    Q_PROPERTY(bool rawTurnAvailable READ rawTurnAvailable NOTIFY statusChanged)
    Q_PROPERTY(int preferredMouseMode READ preferredMouseMode WRITE setPreferredMouseMode NOTIFY preferredMouseModeChanged)
    Q_PROPERTY(int gameMouseSpeedPercent READ gameMouseSpeedPercent WRITE setGameMouseSpeedPercent NOTIFY gameMouseSpeedChanged)
    Q_PROPERTY(int shortcutMode READ shortcutMode WRITE setShortcutMode NOTIFY shortcutModeChanged)
    Q_PROPERTY(int cursorRendering READ cursorRendering NOTIFY statusChanged)
    Q_PROPERTY(QString initialAddress READ initialAddress CONSTANT)
    Q_PROPERTY(QQuickItem* desktopItem READ desktopItem CONSTANT)
    Q_PROPERTY(QString desktopMessage READ desktopMessage NOTIFY desktopMessageChanged)
    Q_PROPERTY(QString desktopLoadingStage READ desktopLoadingStage NOTIFY statusChanged)
    Q_PROPERTY(QString streamDiagnostic READ streamDiagnostic NOTIFY streamDiagnosticChanged)
    Q_PROPERTY(QString desktopStats READ desktopStats NOTIFY desktopStatsChanged)
    Q_PROPERTY(QString displayedVideoFormat READ displayedVideoFormat NOTIFY desktopStatsChanged)
    Q_PROPERTY(int connectionSeconds READ connectionSeconds NOTIFY connectionMetricsChanged)
    Q_PROPERTY(double controlRttMs READ controlRttMs NOTIFY connectionMetricsChanged)
    Q_PROPERTY(double rttVariationMs READ rttVariationMs NOTIFY connectionMetricsChanged)
    Q_PROPERTY(double videoLossPercent READ videoLossPercent NOTIFY connectionMetricsChanged)
    Q_PROPERTY(int bandwidthDeficitPercent READ bandwidthDeficitPercent NOTIFY connectionMetricsChanged)
    Q_PROPERTY(double peakEncodeMs READ peakEncodeMs NOTIFY codecLoadChanged)
    Q_PROPERTY(double peakDecodeMs READ peakDecodeMs NOTIFY codecLoadChanged)
    Q_PROPERTY(int codecFrameRate READ codecFrameRate NOTIFY codecLoadChanged)
    Q_PROPERTY(bool allowDecodeSkipping READ allowDecodeSkipping WRITE setAllowDecodeSkipping NOTIFY frameSkippingChanged)
    Q_PROPERTY(bool allowRenderSkipping READ allowRenderSkipping WRITE setAllowRenderSkipping NOTIFY frameSkippingChanged)
    Q_PROPERTY(QVariantMap videoOptions READ videoOptions NOTIFY videoOptionsChanged)
    Q_PROPERTY(bool videoSettingsPending READ videoSettingsPending NOTIFY statusChanged)
    Q_PROPERTY(bool screenChangePending READ screenChangePending NOTIFY statusChanged)
    Q_PROPERTY(QString videoSettingsNotice READ videoSettingsNotice NOTIFY statusChanged)

public:
    AppBridge()
        : presentation(desktop, session, view, [this](DesktopEvent event) {
            switch (event) {
            case DesktopEvent::frame: break;
            case DesktopEvent::message: emit desktopMessageChanged(); break;
            case DesktopEvent::stats:
                updatePreview();
                emit desktopStatsChanged();
                break;
            case DesktopEvent::codecLoad: emit codecLoadChanged(); break;
            case DesktopEvent::diagnostics: emit streamDiagnosticChanged(); break;
            case DesktopEvent::status: refreshStatus(); break;
            case DesktopEvent::textureError:
            case DesktopEvent::releaseInput: release(); break;
            }
        }),
          input(session, view, presentation, localMessage, [this] { refreshStatus(); })
    {
        if (!loopback && !discovery.browse()) discoveryMessage = QStringLiteral("无法浏览附近设备。仍可手动输入 IPv4。");
        session.onUpdate([this] {
            const auto posted = std::chrono::steady_clock::now();
            QMetaObject::invokeMethod(this, [this, posted] {
                const auto wait = streamElapsedMs(posted, std::chrono::steady_clock::now());
                if (wait >= streamStallMs / 2 && controlling()) {
                    session.post([id = view.traceId, wait](Session& current) {
                        if (current.status().traceId == id)
                            current.reportPresentation(PresentationTiming{.guiPickupMs = wait}, "gui_dispatch");
                    });
                }
                sessionUpdated();
            }, Qt::QueuedConnection);
        });
        QObject::connect(&tick, &QTimer::timeout, this, [this] { updateDevicesAndStats(); });
        tick.start(300);
        QCoreApplication::instance()->installNativeEventFilter(input.eventFilter());
        if (!preferences.contains("host/allowControl")) {
            preferences.setValue("host/allowControl", false);
            syncPreferences();
        }
        presentation.setFrameSkipping(allowDecodeSkipping(), allowRenderSkipping());
        shortcutSetting = std::clamp(preferences.value("input/shortcutMode", 0).toInt(), 0, 2);
        input.setShortcutMode(shortcutSetting);
        input.setLocalActions([this] { emit inputReleased(); }, [this] { emit toggleFullScreenRequested(); },
                              [this] { return clipboard.pasteFiles(); });
        input.setGameTurnMode(readGameTurnMode(preferences));
        const int mode = preferences.value("input/mouseMode", 0).toInt();
        if (mode >= std::to_underlying(MouseMode::automatic) && mode <= std::to_underlying(MouseMode::game))
            mouseModePreference = static_cast<MouseMode>(mode);
        bool validSpeed = false;
        const int speedPercent = preferences.value("input/gameMouseSpeedPercent", 100).toInt(&validSpeed);
        if (validSpeed) input.setGameMouseSpeedPercent(speedPercent);
        if (unattended || preferences.value("host/allowControl").toBool()) setListening(true);
    }

    ~AppBridge() override
    {
        QCoreApplication::instance()->removeNativeEventFilter(input.eventFilter());
    }

    QObject* files() const { return filePanel; }
    QVariantList devices() const { return nearbyDevices; }
    QVariantList trustedDevices() const { return trusted; }
    QString computerName() const { return QString::fromStdWString(session.computerName()); }
    QString statusText() const
    {
        if (recovering()) {
            if (view.recovery == RecoveryStage::expired) return tr("重连超时，请在远程窗口重试或退出。");
            if (view.recovery == RecoveryStage::restoring) return tr("正在恢复远端画面…");
            if (view.waitingForUpgrade) return tr("被控端正在升级，等待重新连接…");
            return tr("正在等待连接恢复…");
        }
        if (!hostSettingError.isEmpty()) return hostSettingError;
        if (!localMessage.isEmpty()) return localMessage;
        if (view.state == SessionState::hosting) {
            if (!view.inputMessage.empty()) return QString::fromStdWString(view.inputMessage);
            if (!hostCaptureError.empty())
                return QStringLiteral("远端画面暂不可用。") + QString::fromStdString(hostCaptureError);
        }
        if (connected() || pairing() || authorizing()) return {};
        return QString::fromStdWString(view.message);
    }
    QString discoveryText() const { return discoveryMessage; }
    QString peerName() const { return QString::fromStdWString(view.peerName); }
    QString peerId() const { return QString::fromStdString(view.peerId); }
    bool connecting() const
    {
        return resolving || (!recovering() && (view.state == SessionState::connecting || view.state == SessionState::negotiating));
    }
    QString approvalText() const { return pairing() || authorizing() ? QString::fromStdWString(view.message) : QString{}; }
    bool previewAvailable() const { return previewReady; }
    QString pairingCode() const { return QString::fromStdString(view.pairingCode); }
    bool listening() const { return view.listenEnabled; }
    bool startupEnabled() const { return trayStartup; }
    bool unattendedEnabled() const { return unattended; }
    bool startupPending() const { return installing; }
    bool audioPlaying() const { return view.audioPlaying; }
    bool mouseActive() const { return view.mouseActive; }
    bool keyboardActive() const { return view.keyboardActive; }
    bool audioAllowed() const { return view.audioAllowed; }
    bool audioRequested() const { return view.audioRequested; }
    bool adaptiveAudio() const { return view.adaptiveAudio; }
    int audioPreference() const
    {
        return int(view.adaptiveAudio ? view.audioPreference : audio::Quality::standard);
    }
    QString audioStatus() const
    {
        if (!controlling()) return {};
        if (!view.audioMessage.empty()) return QString::fromStdWString(view.audioMessage);
        if (!view.audioSupported) return tr("对方不支持系统声音");
        if (!view.audioAllowed) return tr("对方未允许共享声音");
        if (!view.audioActive && view.audioRequested) return tr("正在连接声音…");
        const auto quality = view.audioActive ? view.audioQuality : audio::Quality(audioPreference());
        const auto name = quality == audio::Quality::smooth ? tr("流畅")
            : quality == audio::Quality::high ? tr("高品质") : tr("标准");
        const auto label = tr("%1 · %2 kbps").arg(name).arg(audio::profile(quality).bitrate / 1000);
        if (!view.audioActive) return label;
        return tr("播放中 · %1").arg(label);
    }
    bool busy() const { return installing || resolving || recovering() || view.state != SessionState::idle; }
    bool pairing() const { return view.state == SessionState::pairing; }
    bool authorizing() const { return view.state == SessionState::authorizing; }
    bool recovering() const { return view.recovery != RecoveryStage::none; }
    bool connected() const { return recovering() || controlling() || view.state == SessionState::hosting; }
    bool controlAvailable() const { return controlling() && !recovering(); }
    QString recoveryStage() const
    {
        if (view.waitingForUpgrade) return QStringLiteral("upgrading");
        switch (view.recovery) {
        case RecoveryStage::grace: return QStringLiteral("grace");
        case RecoveryStage::waiting: return QStringLiteral("waiting");
        case RecoveryStage::reconnecting: return QStringLiteral("reconnecting");
        case RecoveryStage::restoring: return QStringLiteral("restoring");
        case RecoveryStage::expired: return QStringLiteral("expired");
        default: return {};
        }
    }
    int reconnectAttempts() const { return view.reconnectAttempts; }
    int recoverySeconds() const { return view.recoverySeconds; }
    bool controlling() const { return view.state == SessionState::controlling; }
    bool fileDragAvailable() const { return view.fileDragAvailable; }
    bool capturing() const { return input.capturing(); }
    bool inputEngaged() const { return input.engaged(); }
    QString inputNotice() const
    {
        if (!localMessage.isEmpty()) return localMessage;
        return QString::fromStdWString(view.inputMessage);
    }
    bool gameMouse() const { return input.gameMouse(); }
    QString mouseBackend() const
    {
        if (view.mouseBackend == InputBackend::umdf) return QStringLiteral("umdf2");
        if (view.mouseBackend == InputBackend::windows) return QStringLiteral("SendInput");
        return {};
    }
    bool cursorTurnAvailable() const { return view.cursorTurnAvailable; }
    bool rawTurnAvailable() const { return view.rawTurnAvailable; }
    int gameTurnMode() const { return std::to_underlying(input.gameTurnMode()); }
    void setGameTurnMode(int mode)
    {
        if (!controlAvailable() || !cursorTurnAvailable() || mode == gameTurnMode()
            || (mode != std::to_underlying(GameTurnMode::controllerCurve) && mode != std::to_underlying(GameTurnMode::raw))
            || (mode == std::to_underlying(GameTurnMode::raw) && !rawTurnAvailable())) return;
        input.setGameTurnMode(static_cast<GameTurnMode>(mode));
        preferences.setValue("input/gameTurnMode", mode);
        syncPreferences();
        emit gameTurnModeChanged();
    }
    int preferredMouseMode() const { return std::to_underlying(mouseModePreference); }
    void setPreferredMouseMode(int mode)
    {
        if (!controlAvailable() || mode == preferredMouseMode()
            || mode < std::to_underlying(MouseMode::automatic) || mode > std::to_underlying(MouseMode::game)) return;
        mouseModePreference = static_cast<MouseMode>(mode);
        applyMouseMode();
        preferences.setValue("input/mouseMode", mode);
        syncPreferences();
        emit preferredMouseModeChanged();
    }
    int gameMouseSpeedPercent() const { return input.gameMouseSpeedPercent(); }
    void setGameMouseSpeedPercent(int percent)
    {
        const int before = input.gameMouseSpeedPercent();
        input.setGameMouseSpeedPercent(percent);
        if (input.gameMouseSpeedPercent() == before) return;
        preferences.setValue("input/gameMouseSpeedPercent", input.gameMouseSpeedPercent());
        syncPreferences();
        emit gameMouseSpeedChanged();
        refreshStatus();
    }
    QString statusPlacement() const
    {
        const auto placement = preferences.value("window/statusPlacement").toString();
        return placement == "floating" || placement == "bottom" ? placement : QStringLiteral("title");
    }
    void setStatusPlacement(const QString& placement)
    {
        if ((placement != "title" && placement != "floating" && placement != "bottom") || placement == statusPlacement()) return;
        preferences.setValue("window/statusPlacement", placement);
        syncPreferences();
        emit statusPlacementChanged();
        if (preferences.status() != QSettings::NoError) emit statusChanged();
    }
    int actionLabelMode() const
    {
        const int mode = preferences.value("window/actionLabelMode").toInt();
        return mode >= 0 && mode <= 2 ? mode : 0;
    }
    void setActionLabelMode(int mode)
    {
        if (mode < 0 || mode > 2 || mode == actionLabelMode()) return;
        preferences.setValue("window/actionLabelMode", mode);
        syncPreferences();
        emit actionLabelModeChanged();
        if (preferences.status() != QSettings::NoError) emit statusChanged();
    }
    int shortcutMode() const { return shortcutSetting; }
    void setShortcutMode(int mode)
    {
        if (mode < 0 || mode > 2 || mode == shortcutSetting) return;
        shortcutSetting = mode;
        input.setShortcutMode(mode);
        preferences.setValue("input/shortcutMode", mode);
        syncPreferences();
        emit shortcutModeChanged();
    }
    Q_INVOKABLE void fitRemoteWindow(QQuickWindow* window, int titleHeight)
    {
        auto size = presentation.sourceSize();
        if (size.isEmpty()) {
            auto display = view.videoSettings.display;
            if (display == DisplayResolution{} && view.videoCapabilities)
                display = view.videoCapabilities->display;
            size = QSize(display.width, display.height);
        }
        if (size.isEmpty()) size = QSize(1120, 630);
        WindowMode::fitToDesktop(window, size, titleHeight);
    }

    Q_INVOKABLE void toggleFullScreen(QQuickWindow* window) { windowMode.toggle(window); }
    int cursorRendering() const { return view.videoSettings.localCursor ? 1 : 0; }
    QString initialAddress() const { return savedAddress; }
    QString desktopMessage() const
    {
        return view.signInError.empty() ? presentation.message() : QString::fromStdWString(view.signInError);
    }
    QString desktopLoadingStage() const { return presentation.loadingStage(); }
    QString streamDiagnostic() const { return presentation.diagnostics(); }
    Q_INVOKABLE void openStreamLogs()
    {
        const auto directory = QString::fromStdWString(streamLogDirectory());
        if (!QDir().mkpath(directory) || !QDesktopServices::openUrl(QUrl::fromLocalFile(directory)))
            qWarning() << "Cannot open stream log folder" << directory;
    }
    QString desktopStats() const { return presentation.stats(); }
    QString displayedVideoFormat() const { return presentation.displayedVideoFormat(); }
    int connectionSeconds() const { return metrics.seconds; }
    double controlRttMs() const { return metrics.rttMs; }
    double rttVariationMs() const { return metrics.variationMs; }
    double videoLossPercent() const { return metrics.lossPercent; }
    int bandwidthDeficitPercent() const { return metrics.bandwidthDeficitPercent; }
    double peakEncodeMs() const { return presentation.codecLoad().peakEncodeMs; }
    double peakDecodeMs() const { return presentation.codecLoad().peakDecodeMs; }
    int codecFrameRate() const { return presentation.codecLoad().frameRate; }
    bool allowDecodeSkipping() const { return preferences.value("video/allowDecodeSkipping", true).toBool(); }
    bool allowRenderSkipping() const { return preferences.value("video/allowRenderSkipping", true).toBool(); }
    void setAllowDecodeSkipping(bool enabled)
    {
        if (allowDecodeSkipping() == enabled) return;
        preferences.setValue("video/allowDecodeSkipping", enabled);
        applyFrameSkipping();
    }
    void setAllowRenderSkipping(bool enabled)
    {
        if (allowRenderSkipping() == enabled) return;
        preferences.setValue("video/allowRenderSkipping", enabled);
        applyFrameSkipping();
    }
    QVariantMap videoOptions() const
    {
        auto options = videoOptionsFor(view);
        options.insert("automaticCodec", !savedVideoCodec(preferences));
        options.insert("customMbps", customBitrateMbps(preferences, view.videoSettings));
        return options;
    }
    bool videoSettingsPending() const { return view.videoSettingsPending || switchingScreen; }
    bool screenChangePending() const { return switchingScreen; }
    QString videoSettingsNotice() const { return QString::fromStdWString(view.videoSettingsMessage); }
    QQuickItem* desktopItem() const { return desktop.item(); }

    Q_INVOKABLE void selectAudioQuality(int quality)
    {
        if (quality < 0 || quality > int(audio::Quality::high)) return;
        runSession([quality](Session& current) { current.selectAudioQuality(audio::Quality(quality)); });
    }

    Q_INVOKABLE void requestAudio(bool enabled)
    {
        runSession([enabled](Session& current) { current.requestAudio(enabled); });
    }

    Q_INVOKABLE void setListening(bool enabled)
    {
        if (!installing) configureHost(HostSetting::listening, enabled);
    }

    Q_INVOKABLE void setStartup(bool enabled)
    {
        if (enabled == trayStartup || installing) return;
        localMessage.clear();
        try {
            startup::setTrayStartup(enabled);
        } catch (const std::exception& error) {
            localMessage = QString::fromUtf8(error.what());
        }
        trayStartup = startup::trayStartupEnabled();
        refreshStatus();
    }

    Q_INVOKABLE void setUnattended(bool enabled)
    {
        if (!installing && enabled != unattended && (!enabled || (!busy() && listening())))
            configureHost(HostSetting::unattended, enabled);
    }

    Q_INVOKABLE void connectAddress(QString ipv4)
    {
        if (busy()) return;
        localMessage.clear();
        ipv4 = ipv4.trimmed();
        view = session.call([address = ipv4.toStdString(), initial = readVideoPreferences(preferences)](Session& current) {
            current.connect({address}, {}, initial.settings, initial.automaticCodec);
        });
        if (view.state != SessionState::idle) {
            preferences.setValue("connection/address", ipv4);
            syncPreferences();
        }
        refreshStatus();
    }

    Q_INVOKABLE void connectDevice(QString serviceName)
    {
        if (busy()) return;
        resolveDevice(serviceName.toStdWString(), {});
    }

    Q_INVOKABLE void connectPairedDevice(const QString& id)
    {
        if (busy() || id.isEmpty()) return;
        const auto devices = discovery.nearby();
        const auto peer = std::ranges::find(devices, id.toStdString(), &NearbyDevice::deviceId);
        if (peer == devices.end() || !paired(id)) {
            localMessage = tr("未发现此配对设备，请检查网络或使用 IPv4 连接。");
            refreshStatus();
            return;
        }
        resolveDevice(peer->serviceName, peer->deviceId);
    }

    Q_INVOKABLE void confirmPairing(bool matches)
    {
        runSession([matches](Session& current) { current.confirmPairing(matches); });
    }
    Q_INVOKABLE void authorize(bool allow)
    {
        runSession([allow](Session& current) { current.authorize(allow); });
    }

    Q_INVOKABLE void revoke(QString id)
    {
        view = session.call([device = id.toStdString()](Session& current) { current.revoke(device); });
        if (!view.listenEnabled) discovery.unpublish();
        refreshStatus();
        refreshDevices();
    }

    Q_INVOKABLE void forget(QString id)
    {
        if (resolving && !resolveTarget.empty() && resolveTarget == id.toStdString()) cancelResolve();
        view = session.call([device = id.toStdString()](Session& current) { current.forget(device); });
        if (!view.listenEnabled) discovery.unpublish();
        refreshStatus();
        refreshDevices();
    }

    Q_INVOKABLE void retryConnection()
    {
        session.post([](Session& current) { current.retryConnection(); });
    }

    bool resumeAfterUpgrade = false;

    Q_INVOKABLE void prepareUpgrade()
    {
        if (!startup::upgradeRequested()) return;
        session.call([this](Session& current) { resumeAfterUpgrade = current.prepareUpgrade(); });
    }

    Q_INVOKABLE void disconnectSession()
    {
        cancelResolve();
        localMessage.clear();
        input.reset();
        session.post([](Session& current) { current.disconnect(); });
        refreshStatus();
    }

    Q_INVOKABLE void enterSurface() { if (!switchingScreen) input.enterSurface(); }
    Q_INVOKABLE void release() { input.release(); }

    Q_INVOKABLE void observeDisplay(QQuickWindow* window, QQuickItem* area,
                                   QQuickItem* dragRegion, QQuickItem* maximizeButton)
    {
        installRemoteTitleBar(window, dragRegion, maximizeButton);
        input.setSurface(area);
        presentation.observeWindow(window);
    }

    Q_INVOKABLE void setRemoteMinimized(bool minimized)
    {
        if (!presentation.setMinimized(minimized)) return;
        updatePreview();
        if (minimized && controlling()) release();
    }

    Q_INVOKABLE void changeCursorRendering(bool local)
    {
        auto settings = view.videoSettings;
        settings.localCursor = local;
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void changeVideoEncryption(bool enabled)
    {
        runSession([enabled](Session& current) { current.requestVideoEncryption(enabled); });
    }

    Q_INVOKABLE void changeEncodeSkipping(bool allow)
    {
        auto settings = view.videoSettings;
        settings.allowEncodeSkipping = allow;
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void changeCaptureBackend(int value)
    {
        if (value < 0 || value > std::to_underlying(CaptureBackend::dxgi)) return;
        auto settings = view.videoSettings;
        settings.capture = static_cast<CaptureBackend>(value);
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void selectRemoteScreen(int number, int slot)
    {
        requestScreenSettings(ScreenTabs(view).select(number, slot));
    }

    Q_INVOKABLE void replacePhysicalScreen() { requestScreenSettings(ScreenTabs(view).replace()); }
    Q_INVOKABLE void removeVirtualDisplay() { requestScreenSettings(ScreenTabs(view).remove()); }

    Q_INVOKABLE void addVirtualDisplay(int width, int height, int refreshMilliHz, int bitsPerChannel,
                                      bool hdr, bool privacy)
    {
        requestScreenSettings(ScreenTabs(view).configure({width, height},
            {refreshMilliHz, bitsPerChannel, hdr, privacy}, true));
    }

    Q_INVOKABLE void changeVirtualDisplay(int width, int height, int refreshMilliHz, int bitsPerChannel,
                                         bool hdr, bool privacy)
    {
        requestScreenSettings(ScreenTabs(view).configure({width, height},
            {refreshMilliHz, bitsPerChannel, hdr, privacy}, false));
    }

    Q_INVOKABLE void changeVideoResolution(int width, int height)
    {
        auto settings = view.videoSettings;
        if (!width && !height && settings.hasVirtualOutputs()) {
            settings.outputs = {};
            settings.selectScreen({});
            requestScreenSettings(settings);
        } else if (ScreenTabs(view).canChangeResolution()) {
            settings.display = {width, height};
            requestVideoSettings(settings);
        }
    }

    Q_INVOKABLE void changeVideoBitrate(int megabitsPerSecond, bool custom)
    {
        if (megabitsPerSecond < 1 || megabitsPerSecond > 100 || view.videoSettingsPending || !controlling()) return;
        rateGuidance.cancelSelection();
        preferences.setValue("video/firstStream", true);
        auto settings = view.videoSettings;
        settings.bitrate = static_cast<std::uint32_t>(megabitsPerSecond) * 1'000'000;
        if (settings.bitrate == view.videoSettings.bitrate) {
            preferences.setValue("video/bitrate", settings.bitrate);
            if (custom) preferences.setValue("video/customMbps", megabitsPerSecond);
            syncPreferences();
            emit videoOptionsChanged();
            return;
        }
        syncPreferences();
        requestVideoSettings(settings, custom ? VideoPreferenceChange::customBitrate : VideoPreferenceChange::settings);
    }

    Q_INVOKABLE void changeVideoRoi(bool roiEnabled)
    {
        auto settings = view.videoSettings;
        settings.roiEnabled = roiEnabled;
        if (!roiEnabled && !settings.chroma444) {
            settings.preference = EncoderPreference::automatic;
            settings = preferredEncoderSettings(settings);
        }
        if (roiEnabled) {
            settings.preference = EncoderPreference::hardware;
            settings.chroma444 = false;
        }
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void changeVideoFrameRate(int framesPerSecond)
    {
        auto settings = view.videoSettings;
        settings.frameRate = framesPerSecond;
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void changeVideoChroma(bool chroma444)
    {
        auto settings = view.videoSettings;
        settings.chroma444 = chroma444;
        if (!chroma444) {
            settings.preference = EncoderPreference::automatic;
            settings = preferredEncoderSettings(settings);
        }
        if (chroma444) {
            settings.roiEnabled = false;
            settings.preference = EncoderPreference::hardware;
        }
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void changeVideoCodec(int codec)
    {
        if (!controlling() || view.videoSettingsPending || !view.videoCapabilities
            || codec < -1 || codec > std::to_underlying(VideoCodec::av1)) return;
        auto settings = view.videoSettings;
        const auto change = codec == -1 ? VideoPreferenceChange::automaticCodec : VideoPreferenceChange::codec;
        if (codec == -1) {
            settings = selectEncoderMode(settings, *view.videoCapabilities, {});
        } else {
            settings.codec = static_cast<VideoCodec>(codec);
            if (settings.roiEnabled && !view.videoCapabilities->supportsAmfRoi(settings.codec)) {
                settings.roiEnabled = false;
                settings.preference = EncoderPreference::automatic;
            }
        }
        if (settings == view.videoSettings) {
            saveVideoPreferences(settings, change);
            emit videoOptionsChanged();
            return;
        }
        requestVideoSettings(settings, change);
    }

    Q_INVOKABLE void changeVideoEncoder(int preference)
    {
        if (preference < 0 || preference > std::to_underlying(EncoderPreference::software)) return;
        auto settings = view.videoSettings;
        if (preference == int(EncoderPreference::automatic) && (settings.roiEnabled || settings.chroma444)) return;
        settings.preference = static_cast<EncoderPreference>(preference);
        if (settings.preference != EncoderPreference::hardware) settings.roiEnabled = false;
        settings = preferredEncoderSettings(settings);
        if (settings.preference == EncoderPreference::automatic && view.videoSettings == settings) {
            runSession([settings](Session& current) { current.requestVideoSettings(settings, true); });
            return;
        }
        requestVideoSettings(settings);
    }

    Q_INVOKABLE void pointer(double x, double y) { input.pointer(x, y); }
    Q_INVOKABLE void button(int value, bool down) { input.button(value, down); }
    Q_INVOKABLE void wheel(int vertical, int horizontal) { input.wheel(vertical, horizontal); }

signals:
    void statusChanged();
    void previewAvailableChanged();
    void statusPlacementChanged();
    void actionLabelModeChanged();
    void shortcutModeChanged();
    void inputReleased();
    void toggleFullScreenRequested();
    void devicesChanged();
    void desktopMessageChanged();
    void desktopStatsChanged();
    void activityChanged();
    void connectionMetricsChanged();
    void codecLoadChanged();
    void streamDiagnosticChanged();
    void frameSkippingChanged();
    void videoOptionsChanged();
    void gameTurnModeChanged();
    void preferredMouseModeChanged();
    void gameMouseSpeedChanged();
    void rateWarning(double targetMbps, int limitMbps);

private:
    MouseMode mouseModePreference = MouseMode::automatic;
    int shortcutSetting = 0;
    WindowMode windowMode;
    ConnectionMetrics metrics;
    RateGuidance rateGuidance;
    bool trustedRefreshPending = false;
    SessionService session;
    SessionStatus view;
    ClipboardSync clipboard{session, [this](FileRequest request) { startDirectTransfer(filePanel, std::move(request)); }};
    QObject* filePanel = createFilePanel(session, view, this);
    std::string hostCaptureError;
    std::optional<VideoCapabilities> previousVideoCapabilities;
    VideoSettings previousVideoSettings;
    bool previousVideoEncrypted = true;
    bool previousSignInDesktop = false;
    std::wstring previousSignInError;
    std::optional<std::pair<VideoSettings, VideoPreferenceChange>> pendingPreferences;
    bool applyInitialPreferences = false;
    bool switchingScreen = false;
    const bool loopback = sign_in::bootOwner() && sign_in::localConnectionsOnly();
    bool trayStartup = startup::trayStartupEnabled();
    bool unattended = sign_in::bootOwner() && sign_in::bootEnabled();
    bool installing = false;
    QSettings preferences = openClientPreferences();
    const QString savedAddress = preferences.value("connection/address").toString();

    SessionState videoState = SessionState::idle;
    std::string videoTraceId;
    RecoveryStage lastRecovery = RecoveryStage::none;
    Discovery discovery{session.computerName(), session.deviceId()};
    QTimer tick;
    bool resolving = false;
    std::string resolveTarget;
    bool previewReady = false;
    QVariantList nearbyDevices;
    QVariantList trusted;
    QString localMessage;
    QString hostSettingError;
    QString discoveryMessage;
    QVariantList previousStatus;
    std::array<bool, 3> previousActivity{};
    std::optional<TrayDesktop> trayDesktop;
    DesktopItem desktop;
    DesktopPresentation presentation;
    RemoteInput input;

    void applyFrameSkipping()
    {
        presentation.setFrameSkipping(allowDecodeSkipping(), allowRenderSkipping());
        syncPreferences();
        emit frameSkippingChanged();
    }

    void applyMouseMode()
    {
        session.post([mode = mouseModePreference](Session& current) { current.chooseMode(mode); });
    }

    void runSession(SessionService::Command command)
    {
        view = session.call(std::move(command));
        refreshStatus();
    }

    VideoSettings preferredEncoderSettings(VideoSettings settings) const
    {
        if (!view.videoCapabilities) return settings;
        return selectEncoderMode(settings, *view.videoCapabilities, savedVideoCodec(preferences));
    }

    void requestScreenSettings(const VideoSettings& settings)
    {
        if (!controlAvailable() || videoSettingsPending() || !view.videoCapabilities
            || settings == view.videoSettings || !supportedVideoSettings(*view.videoCapabilities, settings)) return;
        release();
        view = session.call([settings](Session& current) { current.requestVideoSettings(settings); });
        switchingScreen = view.videoSettingsPending;
        refreshStatus();
    }

    void requestVideoSettings(VideoSettings settings, VideoPreferenceChange change = VideoPreferenceChange::settings)
    {
        if (videoSettingsPending()) return;
        if (view.videoCapabilities) settings.selectChromaPath(*view.videoCapabilities);
        if (settings.roiEnabled && !validVideoSettings(settings)) settings.roiEnabled = false;
        const auto before = view.videoSettings;
        view = session.call([settings](Session& current) { current.requestVideoSettings(settings); });
        if (view.videoSettingsPending) pendingPreferences.emplace(before, change);
        refreshStatus();
    }

    enum class HostSetting { listening, unattended };

    void configureHost(HostSetting setting, bool enabled)
    {
        installing = true;
        hostSettingError.clear();
        localMessage.clear();
        // Withdraw the desktop announcement before the service takes over the same DNS-SD name.
        if (setting == HostSetting::unattended && enabled) discovery.unpublish();
        refreshStatus();
        const auto scope = loopback ? ListenScope::loopback : ListenScope::lan;
        session.post([this, setting, enabled, scope](Session& current) {
            const bool applied = setting == HostSetting::unattended
                ? current.setUnattended(enabled)
                : current.setListening(enabled, sessionPort, scope);
            const bool active = current.unattendedEnabled();
            const bool accepting = current.status().listenEnabled;
            const auto message = QString::fromStdWString(current.hostSettingMessage());
            QMetaObject::invokeMethod(this, [this, applied, active, accepting, message] {
                installing = false;
                unattended = active;
                view.listenEnabled = accepting;
                if (!applied && (view.state == SessionState::hosting || view.state == SessionState::pairing))
                    hostSettingError = message;
                else
                    localMessage = message;
                if (applied && preferences.value("host/allowControl").toBool() != accepting) {
                    preferences.setValue("host/allowControl", accepting);
                    syncPreferences();
                }
                if (!accepting || unattended) {
                    discovery.unpublish();
                    discoveryMessage.clear();
                } else if (!loopback && !discovery.publish(sessionPort)) {
                    discoveryMessage = QStringLiteral("无法发布附近设备公告。仍可用 IPv4 地址连接。");
                }
                refreshStatus();
                refreshDevices();
                emit devicesChanged();
            }, Qt::QueuedConnection);
        });
    }

    void syncPreferences()
    {
        preferences.sync();
        if (preferences.status() != QSettings::NoError)
            localMessage = QStringLiteral("无法保存客户端设置到 %1。").arg(preferences.fileName());
    }

    void saveVideoPreferences(const VideoSettings& before, VideoPreferenceChange change)
    {
        writeVideoPreferences(preferences, before, view.videoSettings, change);
        syncPreferences();
    }

    void refreshConnectionMetrics()
    {
        if (metrics.update(view, std::chrono::steady_clock::now(), presentation.minimized())) emit connectionMetricsChanged();
    }

    void updatePreview()
    {
        const bool ready = controlAvailable() && !switchingScreen && !view.peerId.empty() && !view.signInDesktop
            && view.signInError.empty() && presentation.hasUserFrame();
        if (std::exchange(previewReady, ready) != ready) emit previewAvailableChanged();
    }

    bool paired(const QString& id) const
    {
        return std::ranges::any_of(trusted, [&id](const QVariant& item) { return item.toMap().value("id").toString() == id; });
    }

    void resolveDevice(const std::wstring& service, std::string target)
    {
        resolving = discovery.resolve(service);
        if (resolving) {
            resolveTarget = std::move(target);
            tick.setInterval(15);
        }
        localMessage = resolving ? tr("正在解析附近设备…") : tr("无法解析该设备。");
        refreshStatus();
    }

    void cancelResolve()
    {
        if (!resolving) return;
        discovery.cancelResolve();
        resolveTarget.clear();
        resolving = false;
        tick.setInterval(300);
        localMessage.clear();
    }

    void refreshStatus()
    {
        if (trayDesktop && trayDesktop->channel != view.trayChannel) trayDesktop.reset();
        if (!trayDesktop && !view.trayChannel.empty()) {
            try {
                trayDesktop.emplace(view.trayChannel);
            } catch (const std::exception& error) {
                qWarning("Cannot attach tray desktop: %s", error.what());
            }
        }
        if (view.state != SessionState::idle || recovering()) cancelResolve();
        clipboard.setSession(view);
        const auto state = view.state;
        if (state == SessionState::hosting || state == SessionState::pairing) localMessage.clear();
        else hostSettingError.clear();
        const auto role = view.recovery == RecoveryStage::grace ? videoState
            : state == SessionState::controlling ? state : SessionState::idle;
        const bool restoring = view.recovery == RecoveryStage::restoring && lastRecovery != view.recovery;
        const bool videoChanged = role != videoState || (controlling() && view.traceId != videoTraceId);
        // A synchronous session call may have consumed the desktop change before the queued update.
        const bool desktopChanged = std::exchange(previousSignInDesktop, view.signInDesktop) != view.signInDesktop;
        const bool messageChanged = previousSignInError != view.signInError;
        if (messageChanged) previousSignInError = view.signInError;
        if (videoChanged || (recovering() && lastRecovery == RecoveryStage::none)) input.reset();
        lastRecovery = view.recovery;
        if (videoChanged || restoring) {
            videoState = role;
            videoTraceId = view.traceId;
            // Queue the preference before the first capture. Reconnect restores it in Session.
            if (controlAvailable() && mouseModePreference != MouseMode::automatic) applyMouseMode();
            rateGuidance = {};
            presentation.resetVideo();
            if (restoring && presentation.minimized())
                session.post([](Session& current) { current.setVideoPaused(true); });
        } else if (controlling() && ((desktopChanged && view.signInDesktop) || (messageChanged && !view.signInError.empty()))) {
            presentation.resetVideo();
        }
        if (messageChanged) emit desktopMessageChanged();
        input.updateState();
        if (capturing() && gameMouse() && !input.canReadRawInput()) {
            localMessage = QStringLiteral("Windows 未能读取鼠标的原始移动量。");
            release();
        }

        if (switchingScreen && (!controlAvailable() || !view.videoSettingsPending)) {
            // The acknowledgement can arrive before the new screen is visible.
            const auto swapped = std::uint32_t(session.controllerProgress().swappedFrame.load(std::memory_order_relaxed));
            switchingScreen = controlAvailable() && view.videoSettingsMessage.empty() && view.screenFirstFrame
                && (!swapped || std::int32_t(swapped - view.screenFirstFrame) < 0);
        }
        if (!view.videoSettingsPending && pendingPreferences) {
            const auto [before, change] = *std::exchange(pendingPreferences, {});
            if (controlling() && view.videoSettingsMessage.empty() && before != view.videoSettings)
                saveVideoPreferences(before, change);
        }
        if (!controlling() || !view.videoCapabilities) applyInitialPreferences = false;
        else if (!previousVideoCapabilities) applyInitialPreferences = !view.initialVideoNegotiated;
        if (applyInitialPreferences && !view.videoSettingsPending) {
            applyInitialPreferences = false;
            const auto initial = readVideoPreferences(preferences);
            const auto settings = selectVideoPreferences(initial.settings, *view.videoCapabilities, initial.automaticCodec);
            if (settings != view.videoSettings)
                view = session.call([settings](Session& current) { current.requestVideoSettings(settings); });
        }

        updatePreview();
        const std::array activity{audioPlaying(), mouseActive(), keyboardActive()};
        if (std::exchange(previousActivity, activity) != activity) emit activityChanged();
        QVariantList current{statusText(), peerName(), peerId(), pairingCode(), approvalText(), connecting(),
                             listening(), trayStartup, unattended, installing, busy(), pairing(),
                             authorizing(), connected(), controlAvailable(), fileDragAvailable(), capturing(), inputEngaged(),
                             audioAllowed(), audioRequested(), audioStatus(),
                             adaptiveAudio(), audioPreference(),
                             recoveryStage(), reconnectAttempts(), recoverySeconds(), desktopLoadingStage(),
                             gameMouse(), mouseBackend(), cursorTurnAvailable(), rawTurnAvailable(), cursorRendering(), inputNotice(),
                             videoSettingsPending(), switchingScreen, videoSettingsNotice()};
        if (desktopChanged || previousVideoCapabilities != view.videoCapabilities || previousVideoSettings != view.videoSettings
            || previousVideoEncrypted != view.videoEncrypted) {
            previousVideoEncrypted = view.videoEncrypted;
            previousVideoCapabilities = view.videoCapabilities;
            previousVideoSettings = view.videoSettings;
            if (presentation.hasFrame()) presentation.refreshDesktopStats();
            emit videoOptionsChanged();
        }
        if (current != previousStatus) {
            refreshConnectionMetrics();
            previousStatus = std::move(current);
            emit statusChanged();
        }
        input.takeInputWhenReady();
    }

    void refreshDevices()
    {
        QVariantList nextNearby;
        for (const auto& device : discovery.nearby())
            nextNearby.append(QVariantMap{{"name", QString::fromStdWString(device.displayName)},
                                          {"service", QString::fromStdWString(device.serviceName)},
                                          {"id", QString::fromStdString(device.deviceId)}});
        if (!trustedRefreshPending) {
            trustedRefreshPending = true;
            session.post([this](Session& current) {
                auto registered = current.trustedDevices();
                QMetaObject::invokeMethod(this, [this, registered = std::move(registered)] {
                    trustedRefreshPending = false;
                    QVariantList next;
                    for (const auto& device : registered)
                        next.append(QVariantMap{{"name", QString::fromStdWString(device.name)}, {"id", QString::fromStdString(device.id)},
                                                {"allowed", device.allowsControl}});
                    if (next != trusted) {
                        trusted = std::move(next);
                        emit devicesChanged();
                    }
                }, Qt::QueuedConnection);
            });
        }
        const auto discoveryError = discovery.takeError();
        if (!discoveryError.empty()) discoveryMessage = QString::fromStdString(discoveryError);
        if (nextNearby != nearbyDevices || !discoveryError.empty()) {
            nearbyDevices = std::move(nextNearby);
            emit devicesChanged();
        }
    }

    void sessionUpdated()
    {
        auto snapshot = session.takeUpdate();
        const bool newSample = view.hostSampleReceived != snapshot.status.hostSampleReceived
            || view.videoRoundTrip != snapshot.status.videoRoundTrip
            || view.videoPacketLossPercent != snapshot.status.videoPacketLossPercent;
        const bool targetChanged = view.hostTargetBps != snapshot.status.hostTargetBps;
        view = std::move(snapshot.status);
        if (newSample) refreshConnectionMetrics();
        if ((newSample || targetChanged) && controlling() && presentation.hasFrame())
            presentation.refreshDesktopStats();
        hostCaptureError = std::move(snapshot.captureError);
        refreshStatus();
        if (snapshot.clipboard) clipboard.receive(std::move(*snapshot.clipboard));
        if (controlling() && presentation.ready() && snapshot.frame) presentation.decodeDesktop(std::move(*snapshot.frame));
    }

    void updateDevicesAndStats()
    {
        if (auto resolved = discovery.takeResolved(); resolved && resolving) {
            const auto target = std::move(resolveTarget);
            cancelResolve();
            if (*resolved && view.state == SessionState::idle) {
                auto& device = resolved->value();
                bool changedPeer = false;
                view = session.call([&device, &target, &changedPeer, initial = readVideoPreferences(preferences)](Session& current) {
                    if (!target.empty() && (device.deviceId != target
                        || !std::ranges::contains(current.trustedDevices(), target, &TrustedDevice::id))) {
                        changedPeer = true;
                        return;
                    }
                    current.connect(std::move(device.endpoint), std::move(device.deviceId),
                                    initial.settings, initial.automaticCodec);
                });
                if (changedPeer) localMessage = tr("设备身份或配对状态已改变，已取消连接。");
            } else if (!*resolved) {
                localMessage = QString::fromStdString(resolved->error());
            }
            refreshStatus();
        }
        if (!resolving) {
            if (switchingScreen && !view.videoSettingsPending) refreshStatus();
            input.takeInputWhenReady();
            refreshConnectionMetrics();
            presentation.sampleDesktopStats(input.surfaceCursorStyle());
            if (controlAvailable() && !view.signInDesktop && presentation.hasFrame() && view.videoCapabilities) {
                const auto now = std::chrono::steady_clock::now();
                if (!rateGuidance.running()) {
                    const bool fresh = !preferences.contains("video/bitrate") && !preferences.value("video/firstStream").toBool();
                    rateGuidance.start(now, fresh);
                    if (fresh) {
                        preferences.setValue("video/firstStream", true);
                        syncPreferences();
                    }
                }
                if (rateGuidance.observe(view))
                    emit rateWarning(view.hostTargetBps / 1e6, qRound(view.videoSettings.bitrate / 1e6));
                if (!videoSettingsPending()) {
                    if (const auto mbps = rateGuidance.choose(now)) {
                        auto selected = view.videoSettings;
                        selected.bitrate = *mbps * 1'000'000;
                        requestVideoSettings(selected);
                    }
                }
            }
            refreshDevices();
        }
    }
};

int runInterface(bool background)
{
    AppBridge bridge;
    QQmlApplicationEngine engine;
    // The QML grabToImage callback needs a context on the C++-owned video item.
    QQmlEngine::setContextForObject(bridge.desktopItem(), engine.rootContext());
    auto* tray = createSystemTray(&bridge);
    engine.setInitialProperties({
        {"visible", !background || !tray->property("available").toBool()},
        {"appBridge", QVariant::fromValue(static_cast<QObject*>(&bridge))},
        {"systemTray", QVariant::fromValue(tray)}
    });
    engine.loadFromModule(QStringLiteral("Kivovik"), QStringLiteral("Main"));
    if (engine.rootObjects().isEmpty()) return 1;
    const auto result = QCoreApplication::exec();
    // Only a tray that owned an active host asks setup to restore its background listener.
    return result == 0 && bridge.resumeAfterUpgrade ? 0x4B56 : result;
}

#include "app_bridge.moc"
