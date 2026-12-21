module;
#include <winsock2.h>
#include <windows.h>
#include <timeapi.h>
#include <QHostAddress>
#include <QNetworkProxy>
#include <QSettings>
#include <QSslSocket>
#include <QTimer>

module kivovik.session;

import kivovik.settings;
import :state;
import :reconnect_plan;
import :identity;
import :file_channel;
import :listener;
import :stream_log;
import std;

namespace kivovik {

session_detail::Context::Context(std::wstring profile, Playback::Submit submit, AuthorizationPolicy policy)
    : store(openDeviceProfile(QString::fromStdWString(profile))),
      playback(std::move(submit)), authorizationPolicy(policy)
{
    if (QSslSocket::activeBackend() != "schannel" && !QSslSocket::setActiveBackend("schannel"))
        throw std::runtime_error("The Qt Schannel TLS backend is unavailable.");
    identity = loadIdentity(store);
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
    peerCanReconnect = false;
    stopAudio(false);
    audioSequence = 0;
    audioRetryDelay = {};
    peerAudioClock = false;
    audioRetryAt = {};
    peerClipboard = peerDirectFiles = false;
    clipboardSources.clear();
    sendingClipboard.reset();
    receivingClipboard.reset();
    receivedClipboard.reset();
    transfer.cancel();
    closeInput();
    if (!view.traceId.empty())
        recordStreamEvent(incoming, view.traceId, {{"event", "end"}, {"frame", frameNumber},
            {"frameAgeMs", streamElapsedMs(lastFrame, Clock::now())}, {"reason", QString::fromStdWString(message)}});
    if (udpTimings) udpTimings->add("end", udpTimings->us(Clock::now()));
    udpTimings.reset();
    initialVideo.reset();
    automaticCodecDecoders.reset();
    frameNumber = 0;
    lastFrame = {};
    hostSample = {};
    if (std::exchange(timerPeriodActive, false)) timeEndPeriod(1);
    if (std::exchange(desktopStarted, false) && incoming) setHostTimerResolution(false);
    remoteCaptured = false;
    releaseHeldInput();
    transfer.close();
    requestedVideoEncryption.reset();
    ++videoEpoch;
    videoSender.reset();
    videoReceiver.reset();
    congestionControl.reset();
    recoveryRequest.reset();
    ltrMarks = {};
    confirmedFrameId = 0;
    avgFrameWireBytes = 0;
    drsAtLowestTier = false;
    previousRxBytes = 0;
    previousSettled = previousLost = 0;
    lastFeedback = {};
    mediaRtt = {};
    videoReady = videoPaused = false;
    waitingForKey = requireIdr = true;
    decoderRefreshAt = {};
    peerVideoPort = 0;
    sentBps = 0;
    wireBps = 0;
    videoSetupDeadline = {};
    if (auto* closing = std::exchange(transport, nullptr)) {
        closing->disconnect(this);
        if (graceful && closing->state() == QAbstractSocket::ConnectedState) {
            QObject::connect(closing, &QSslSocket::disconnected, closing, &QObject::deleteLater);
            const auto abortClose = [closing] {
                closing->abort();
                closing->deleteLater();
            };
            QObject::connect(closing, &QSslSocket::errorOccurred, closing, abortClose, Qt::QueuedConnection);
            QTimer::singleShot(std::chrono::seconds(2), closing, abortClose);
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
    stableModeSamples = 0;
    pendingMode = MouseMode::desktop;
    requestedVideo.reset();
    videoSampleStart = {};
    receivedVideoBytes = 0;
    lastVideoPing = {};
    outstandingVideoPing = 0;
    peerDecoderFormats = codecBit(VideoCodec::h264);
    peerDecoder444 = 0;
    peerNativeHevc444 = false;
    peerRegional444Codecs = 0;
    revertingChroma = false;
    peerLocalCursor = recheckDecoder = false;
    hostUsingUnconfirmedNative = false;
    chromaConfirmationDeadline = {};
    chromaPresentation.reset();
}

void session_detail::Context::update()
{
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
    impl->soundDevices = std::move(devices);
    impl->uploadDirectory = std::move(uploadDirectory);
}
Session::~Session() = default;

const SessionStatus& Session::status() const { return impl->view; }
const std::wstring& Session::computerName() const { return impl->localName; }
const std::string& Session::deviceId() const { return impl->localId; }

std::vector<TrustedDevice> Session::trustedDevices() const
{
    std::vector<TrustedDevice> devices;
    auto& store = impl->store;
    store.beginGroup("peers");
    for (const auto& id : store.childGroups()) {
        const auto name = store.value(id + "/name").toString();
        if (!name.isEmpty())
            devices.push_back({id.toStdString(), name.toStdWString(), store.value(id + "/" + desktopPermission).toBool()});
    }
    store.endGroup();
    return devices;
}

bool Session::setListening(bool enabled, std::uint16_t port, ListenScope scope)
{
    if (impl->view.listenEnabled == enabled) return true;
    const auto address = scope == ListenScope::loopback ? QHostAddress::LocalHost : QHostAddress::AnyIPv4;
    if (enabled && !impl->listener.listen(address, port)) {
        impl->view.message = impl->listener.errorString().toStdWString();
        return false;
    }
    impl->view.listenEnabled = enabled;
    setAudioSharing(enabled);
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
    if (impl->transport || impl->reconnect) return;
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

void Session::confirmPairing(bool matches) { impl->confirmPairing(matches); }
void Session::authorize(bool allow) { impl->authorize(allow); }

static bool validPeerId(std::string_view id)
{
    return id.size() == 64 && id.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

void Session::revoke(std::string_view deviceId)
{
    if (!validPeerId(deviceId)) return;
    const QByteArray id(deviceId.data(), static_cast<qsizetype>(deviceId.size()));
    impl->store.setValue(impl->peerGroup(id) + desktopPermission, false);
    if (impl->incoming && !impl->remoteId.isEmpty() && impl->remoteId == id)
        impl->endByUser(L"已撤销该设备的控制权。");
    if (!impl->persist()) {
        setListening(false);
        impl->view.message = L"权限变更无法写入磁盘，已关闭入站控制。";
    }
}

void Session::forget(std::string_view deviceId)
{
    if (!validPeerId(deviceId)) return;
    const QByteArray id(deviceId.data(), static_cast<qsizetype>(deviceId.size()));
    impl->store.remove(impl->peerGroup(id).chopped(1));
    if (impl->remoteId == id || (impl->reconnect && impl->reconnect->device == deviceId))
        impl->endByUser(L"已取消配对。");
    if (!impl->persist()) {
        setListening(false);
        impl->view.message = L"配对变更无法写入磁盘，已关闭入站控制。";
    }
}

void Session::disconnect() { impl->endByUser(L"已断开。"); }

void Session::update()
{
    impl->update();
    if (impl->recheckDecoder && !impl->view.videoSettingsPending && impl->displayDecoders) {
        impl->recheckDecoder = false;
        setDecoderCapabilities(impl->decoderFormats, *impl->displayDecoders);
    }
}
}
