module;
#include <winsock2.h>
#include <windows.h>
#include <timeapi.h>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSettings>
#include <QSslSocket>
#include <QTimer>

module kivovik.session;

import kivovik.settings;
import kivovik.startup;
import :state;
import :reconnect_plan;
import :identity;
import :file_channel;
import :listener;
import :stream_log;
import std;
import kivovik.session_display;
import kivovik.sign_in;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
import kivovik.user_exchange;
import :host_panel;
import :stream_process;

namespace kivovik {

static QSettings sessionProfile(const std::wstring& profile, AuthorizationPolicy policy)
{
    if (policy == AuthorizationPolicy::listener) return QSettings(bootProfilePath(), QSettings::NativeFormat);
    return openDeviceProfile(policy == AuthorizationPolicy::desktop || policy == AuthorizationPolicy::stream
        ? QStringLiteral("default") : QString::fromStdWString(profile));
}

session_detail::Context::Context(std::wstring profile, Playback::Submit submit, AuthorizationPolicy policy)
    : store(sessionProfile(profile, policy)),
      playback(std::move(submit)), authorizationPolicy(policy)
{
    if (QSslSocket::activeBackend() != "schannel" && !QSslSocket::setActiveBackend("schannel"))
        throw std::runtime_error("The Qt Schannel TLS backend is unavailable.");
    if (inStream() || inDesktop()) ticket = std::move(profile);
    if (inStream()) return;
    managesBoot = !onService() && !inDesktop() && profile == L"default";
    if (onService()) {
        if (!host::serviceRunning(GetCurrentProcessId()))
            throw std::runtime_error("远程访问只能由 Windows 服务启动。");
        panel = std::make_unique<HostPanel>(true);
        store.setFallbacksEnabled(false);
        if (!sign_in::bootEnabled())
            throw std::runtime_error("开机访问已关闭。");
    }
    identity = loadIdentity(store, onService());
    localFingerprint = sha256(identity.certificate.toDer());
    localId = localFingerprint.toHex().toStdString();
    listener.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    listener.acceptConnection = [this](Listener::AdoptSocket adopt) { accept(std::move(adopt)); };
}

session_detail::Context::~Context() { finish({}); }

bool session_detail::Context::persist()
{
    store.sync();
    return store.status() == QSettings::NoError;
}

void session_detail::Context::finish(std::wstring message, bool graceful)
{
    reconnect.reset();
    closeConnection(std::move(message), graceful);
}

void session_detail::Context::closeConnection(std::wstring message, bool graceful)
{
    const auto drain = stream && stream->ending() ? stream->deadline()
        : QDeadlineTimer(awaitingUpgradeAck ? deadline : Clock::now() + closeTimeout, Qt::PreciseTimer);
    peerCanReconnect = peerUpgradeWait = awaitingUpgradeAck = false;
    peerHasPairing = false;
    peerSystemAudio = false;
    if (onService()) panel->needsGrant = false;
    closeInput();
    remoteCaptured = false;
    releaseHeldInput();
    stream.reset();
    if (exchange) exchange->close();
    if (trayVideo) trayVideo->close();
    if (userExchange) userExchange->state().closing = true;
    if (sessionDisplay) {
        sessionDisplay->cancel();
        sessionDisplay.reset();
    }
    desktopFile.clear();
    desktopPull.clear();
    forwardedLocal.clear();
    forwardedPeer.clear();
    forwardedCertificate = QSslCertificate();
    peerDesktopUpdates = peerDesktopModes = peerScreenTabs = false;
    keepDesktopInput = sourcePending = inputPaused = false;
    stopAudio(false);
    audioSequence = 0;
    audioRetryDelay = {};
    peerAudioClock = false;
    audioRetryAt = {};
    peerClipboard = peerDirectFiles = peerFileDrag = false;
    awaitingDrag = false;
    clearFileDrag();
    clipboardSources.clear();
    sendingClipboard.reset();
    receivingClipboard.reset();
    receivedClipboard.reset();
    transfer.cancel();
    firstInputGeneration = 0;
    if (!view.traceId.empty())
        recordStreamEvent(incoming, view.traceId, {{"event", "end"}, {"frame", frameNumber},
            {"frameAgeMs", streamElapsedMs(lastFrame, Clock::now())}, {"reason", QString::fromStdWString(message)}});
    if (udpTimings) udpTimings->add("end", udpTimings->us(Clock::now()));
    udpTimings.reset();
    initialVideo.reset();
    initialNativeOffer.reset();
    automaticCodecDecoders.reset();
    frameNumber = 0;
    lastFrame = {};
    hostSample = {};
    if (std::exchange(timerPeriodActive, false)) timeEndPeriod(1);
    if (std::exchange(desktopStarted, false) && incoming) setHostTimerResolution(false);
    transfer.close();
    requestedVideoEncryption.reset();
    ++videoEpoch;
    videoSender.reset();
    videoReceiver.reset();
    congestionControl.reset();
    recoveryRequest.reset();
    ltrMarks = {};
    confirmedFrameId = unconfirmedVideoTail = 0;
    videoDrainedAt = {};
    avgFrameWireBytes = 0;
    drsAtLowestTier = false;
    previousRxBytes = 0;
    previousSettled = previousLost = 0;
    lastFeedback = videoBackoffAt = {};
    mediaRtt = {};
    videoReady = videoPaused = false;
    waitingForKey = requireIdr = true;
    decoderRefreshAt = {};
    peerVideoPort = 0;
    sentBps = 0;
    wireBps = 0;
    videoSetupDeadline = {};
    if (transport) {
        transport->disconnect(this);
        if (graceful && !inDesktop()) {
            // The owner may stop its event loop as soon as this call returns.
            if (tls) tls->flush();
            while (pendingControl() && !drain.hasExpired()) {
                if (!transport->waitForBytesWritten(static_cast<int>(drain.remainingTime()))) break;
            }
        }
    }
    if (auto* local = std::exchange(transport, nullptr); local && local != tls) {
        local->close();
        local->deleteLater();
    }
    if (auto* closing = std::exchange(tls, nullptr)) {
        closing->disconnect(this);
        if (graceful && closing->state() == QAbstractSocket::ConnectedState) {
            QObject::connect(closing, &QSslSocket::disconnected, closing, &QObject::deleteLater);
            const auto abortClose = [closing] {
                closing->abort();
                closing->deleteLater();
            };
            QObject::connect(closing, &QSslSocket::errorOccurred, closing, abortClose, Qt::QueuedConnection);
            QTimer::singleShot(static_cast<int>(drain.remainingTime()), closing, abortClose);
            closing->disconnectFromHost();
        } else {
            closing->abort();
            closing->deleteLater();
        }
    }
    auto listening = view.listenEnabled;
    const bool shared = view.audioSharing;
    const auto preference = view.audioPreference;
    if (!reconnect) audioMuted = false;
    view = {};
    view.audioSharing = shared;
    view.audioPreference = preference;
    view.audioQuality = preference;
    view.listenEnabled = listening;
    view.message = keysNeedRelease ? L"Windows 未能释放部分远端输入。正在重试。" : std::move(message);
    remoteId.clear();
    remoteFingerprint.clear();
    expectedDevice.clear();
    localApproval = false;
    remoteApproval = false;
    localSecret.clear();
    remoteCommitment.clear();
    phase = Phase::hello;
    inputGeneration = 0;
    hostInputGeneration = 0;
    requestedMode = MouseMode::automatic;
    lastCursorHandle = 0;
    detector.reset(Clock::now());
    pointerLayout.reset();
    requestedVideo.reset();
    videoSampleStart = {};
    receivedVideoBytes = 0;
    lastVideoPing = {};
    outstandingVideoPing = 0;
    peerDecoderFormats = codecBit(VideoCodec::h264);
    peerDecoder444 = 0;
    peerNative444Codecs = 0;
    peerRegional444Codecs = 0;
    peerRegionalRects = advertisedRegionalRects = 0;
    revertingChroma = false;
    peerLocalCursor = recheckDecoder = explicitVideoRequest = false;
    hostUsingUnconfirmedNative = false;
    chromaConfirmationDeadline = {};
    chromaPresentation.reset();
}

void session_detail::Context::update()
{
    if (panel) updatePanel(Clock::now());
    if (stream) return;
    if (inStream() && transport) updateStream();
    if (inDesktop()) return updateDesktop();
    if (!videoPaused && chromaConfirmationDeadline != Clock::time_point{} && Clock::now() >= chromaConfirmationDeadline) {
        chromaPresentation = L"等待首个完整画面超时。";
        completeChromaSwitch();
    }
    if (keysNeedRelease) releaseHeldInput();
    const auto now = Clock::now();
    if (reconnect || (phase == Phase::input && now - lastControlRead >= session_detail::ReconnectPlan::wait))
        updateRecovery(now);
    if (!transport) return;
    if (view.state != SessionState::hosting && view.state != SessionState::controlling && now >= deadline) {
        transportLost(L"连接或确认超时。");
        return;
    }
    if (phase != Phase::input) return;
    if (incoming && signInRequired) updateSignIn();
    if (!transport) return;
    if (view.state == SessionState::controlling && !desktopStarted && now >= videoSetupDeadline) {
        startDesktop();
        if (!transport) return;
    }
    updateFiles(now);
    if (!transport) return;
    if (sendingClipboard) {
        writeClipboard();
        if (!transport) return;
    }
    if (udpTimings) udpTimings->tick(now);
    if (!updateVideoTransport(now)) return;
    updateAudio(now);
    if (now - lastControlWrite >= keepAliveInterval) sendControl({{"type", "ping"}});
    if (input.hasFailed()) {
        if (incoming) releaseRemoteInput(InputReleaseReason::transportFailed);
        else {
            view.inputMessage = L"键鼠数据无法发送，已释放接管。";
            stopSendingInput();
        }
    }
    if (view.state == SessionState::controlling) sampleVideo(now);
    if (inputSendActive) sampleInputActivity(now);
    samplePointer(now);
    sampleCursor(now);
}

Session::Session(std::wstring profile, Playback::Submit submit, AuthorizationPolicy policy,
                 std::optional<audio::Devices> devices, std::function<std::wstring(int, int)> uploadDirectory)
    : impl(std::make_unique<session_detail::Context>(std::move(profile), std::move(submit), policy))
{
    if (policy != AuthorizationPolicy::desktop) impl->soundDevices = std::move(devices);
    impl->uploadDirectory = std::move(uploadDirectory);
}
Session::~Session() = default;

const SessionStatus& Session::status() const { return impl->showingHost() ? impl->panel->status : impl->view; }
const std::wstring& Session::hostSettingMessage() const { return impl->view.message; }
bool Session::usesHostService() const { return impl->showingHost(); }
const std::wstring& Session::computerName() const { return impl->localName; }
const std::string& Session::deviceId() const { return impl->localId; }

bool Session::setListening(bool enabled, std::uint16_t port, ListenScope scope)
{
    if (impl->inStream() || impl->inDesktop()) return false;
    // A detached UI can still own an active machine listener.
    const bool stopService = !enabled && impl->bootListening();
    if (!stopService && impl->view.listenEnabled == enabled) return true;
    impl->loopback = scope == ListenScope::loopback;
    const auto address = impl->loopback ? QHostAddress::LocalHost : QHostAddress::AnyIPv4;
    try {
        if (stopService) {
            impl->disableBootListener();
        } else if (enabled && port == sessionPort && unattendedEnabled()) {
            impl->enableBootListener();
        } else if (enabled && !impl->listener.listen(address, port)) {
            impl->view.message = impl->listener.errorString().toStdWString();
            return false;
        }
    } catch (const std::exception& error) {
        impl->view.message = QString::fromUtf8(error.what()).toStdWString();
        return false;
    }
    if (impl->view.state == SessionState::idle) impl->view.message.clear();
    impl->view.listenEnabled = enabled;
    if (impl->stream) impl->view.audioSharing = enabled;
    else setAudioSharing(enabled);
    if (!enabled) {
        impl->listener.close();
        if (impl->incoming && impl->transport) impl->endByUser(L"已停止接受本机控制。");
    }
    return true;
}

void Session::connect(Endpoint endpoint, std::string expectedDevice)
{
    connect(std::move(endpoint), std::move(expectedDevice), {}, true);
}

void Session::connect(Endpoint endpoint, std::string expectedDevice, VideoSettings initialSettings, bool automaticCodec)
{
    if (impl->transport || impl->reconnect || impl->showingHost() || impl->onService() || impl->inStream() || impl->inDesktop()) return;
    QHostAddress address;
    if (!address.setAddress(QString::fromStdString(endpoint.ipv4))
        || address.protocol() != QAbstractSocket::IPv4Protocol || !endpoint.port
        || address.isMulticast() || address == QHostAddress::AnyIPv4 || address == QHostAddress::Broadcast) {
        impl->view.message = L"请输入有效的单播 IPv4 地址。";
        return;
    }
    if (validVideoSettings(initialSettings)) {
        impl->initialVideo = initialSettings;
        if (automaticCodec) impl->automaticCodecDecoders = 0;
    }
    impl->expectedDevice = std::move(expectedDevice);
    impl->target = std::move(endpoint);
    impl->dial();
}

void session_detail::Context::dial()
{
    auto* socket = new QSslSocket(this);
    socket->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    setup(socket, false);
    socket->connectToHostEncrypted(QString::fromStdString(target.ipv4), target.port);
}

void Session::confirmPairing(bool matches)
{
    if (impl->showingHost() && status().state == SessionState::pairing) {
        auto& panel = *impl->panel;
        if (matches) panel.approved = panel.remote.request;
        panel.send(matches ? session_detail::HostCommand::approve : session_detail::HostCommand::reject);
    } else impl->confirmPairing(matches);
}
void Session::authorize(bool allow) { impl->authorize(allow); }

void Session::disconnect()
{
    if (impl->showingHost()) impl->panel->send(session_detail::HostCommand::disconnect);
    else if (impl->transport || impl->reconnect) impl->endByUser(L"已断开。");
}

void Session::update()
{
    impl->update();
    if (impl->recheckDecoder && !impl->view.videoSettingsPending && impl->displayDecoders) {
        impl->recheckDecoder = false;
        setDecoderCapabilities(impl->decoderFormats, *impl->displayDecoders);
    }
}
}
