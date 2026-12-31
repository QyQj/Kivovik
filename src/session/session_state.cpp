module;
#include <QHostAddress>
#include <QJsonObject>
#include <QIODevice>
#include <QSslCertificate>
#include <QSettings>
#include <QSslSocket>
#include <QUuid>

module kivovik.session:state;

import kivovik.session;
import kivovik.pointer_mode;
import kivovik.congestion;
import kivovik.session_display;
import kivovik.host_ipc;
import kivovik.desktop_exchange;
import kivovik.user_exchange;
import kivovik.sign_in;
import :host_panel;
import :stream_process;
import kivovik.transport;
import kivovik.stream_transport;
import kivovik.audio_transport;
import :identity;
import :reconnect_plan;
import :listener;
import :file_channel;
import :stream_log;
import :regional_rectangles;
import std;

namespace kivovik {

using Clock = std::chrono::steady_clock;
inline qint64 nextVideoFrameNumber(qint64 number)
{
    ++number;
    if (!static_cast<std::uint32_t>(number)) ++number;
    return number;
}

inline constexpr qsizetype maxMessageBytes = 4096;
inline constexpr qsizetype cursorHeaderBytes = 9;
inline constexpr auto desktopPermission = "allowDesktopControl";
inline constexpr auto connectionTimeout = std::chrono::seconds(8);
inline constexpr auto approvalTimeout = std::chrono::seconds(90);
inline constexpr auto keepAliveInterval = std::chrono::seconds(1);
inline constexpr auto controlTimeout = std::chrono::seconds(5);
inline constexpr auto closeTimeout = std::chrono::seconds(2);
inline constexpr int streamSessionVersion = 22;
inline constexpr qsizetype mediaKeyBytes = 32;
enum class Phase { hello, reveal, approval, authorization, offer, input, delegated };

enum class HostChange { enable, disable, start, grant, revoke, forget };
bool validPeerId(std::string_view id);
void changeHost(HostChange change, bool loopback, std::string_view peer = {});

namespace session_detail {
struct Context : QObject {
    QSettings store;
    Identity identity;
    QByteArray localFingerprint;
    std::wstring localName = machineName();
    std::string localId;
    Listener listener;
    files::Channel transfer;
    std::function<std::wstring(int, int)> uploadDirectory;
    std::optional<audio::Devices> soundDevices;
    std::optional<audio::Channel> sound;
    unsigned audioSequence{};
    QByteArray audioKey;
    Clock::time_point audioDeadline{};
    audio::Adaptation audioAdaptation;
    audio::Metrics audioMetrics;
    Clock::time_point audioRetryAt{};
    std::chrono::milliseconds audioRetryDelay{};
    bool peerAudioClock{};
    bool audioMuted{};
    Clock::time_point lastAudioMark{}, audioSampleAt{}, audioHealthySince{};
    std::uint64_t lastAudioBytes{};
    audio::Quality hostAudioTarget = audio::Quality::standard;
    bool peerClipboard = false;
    bool peerDirectFiles = false;
    bool peerFileDrag = false;
    std::vector<std::wstring> dragSources;
    Clock::time_point dragDeadline{};
    bool awaitingDrag = false;
    bool discardDrag = false;
    void endControllerDrag();
    bool dragControl(const QString& type, const QJsonObject& message);
    void clearFileDrag();
    bool holdFileDrag(const QJsonObject& message);
    std::vector<std::wstring> clipboardSources;
    std::uint64_t nextClipboardSession = 1;
    std::optional<ClipboardContent> sendingClipboard;
    std::size_t clipboardSent = 0;
    std::optional<ClipboardContent> receivingClipboard;
    std::size_t clipboardExpected = 0;
    bool ignoreClipboardItem = false;
    std::optional<ClipboardContent> receivedClipboard;
    QIODevice* transport{};
    QSslSocket* tls{};
    std::unique_ptr<StreamProcess> stream;
    std::unique_ptr<HostPanel> panel;
    Clock::time_point nextPanelCheck{}, nextPermissionCheck{};
    std::shared_ptr<host::ConnectionLink> link;
    std::shared_ptr<sign_in::SessionDisplay> sessionDisplay;
    sign_in::DesktopClient* desktopClient{};
    std::uint32_t generation{}, sourceRevision{}, nextTray{};
    std::shared_ptr<host::DesktopExchange> trayVideo;
    bool trayReady{};
    void updateTray(std::uint64_t now);
    void detachTray();
    std::shared_ptr<host::DesktopExchange> exchange;
    std::unique_ptr<host::UserExchange> userExchange;
    bool pendingDesktopRead{};
    QString desktopFile, desktopPull;
    void cancelDesktopFiles();
    host::UserData* trayChannel() const { return userExchange ? &userExchange->state() : nullptr; }
    void updateDesktop();
    static bool sendToWorker(host::UserData* channel, const QByteArray& bytes);
    bool forwardFile(host::UserData* channel, const QString& type, const QJsonObject& message);
    bool forwardClipboard(const QByteArray& record);
    bool writeControl(const QByteArray& bytes);
    void readWorker(host::UserData& data);
    std::optional<PointerState> desktopPointer(bool refreshDevices = false) const;
    void beginPointerMode();
    std::wstring ticket;
    bool peerSystemAudio = false;
    QHostAddress forwardedLocal, forwardedPeer;
    QSslCertificate forwardedCertificate;
    QHostAddress localAddress() const { return forwardedLocal.isNull() ? tls->localAddress() : forwardedLocal; }
    QHostAddress peerAddress() const { return forwardedPeer.isNull() ? tls->peerAddress() : forwardedPeer; }
    QSslCertificate peerCertificate() const
    {
        return forwardedCertificate.isNull() ? tls->peerCertificate() : forwardedCertificate;
    }
    bool secureControl() const { return inDesktop() || (tls ? tls->isEncrypted() : bool(transport)); }
    qint64 pendingControl() const;
    bool onService() const { return authorizationPolicy == AuthorizationPolicy::listener; }
    bool inStream() const { return authorizationPolicy == AuthorizationPolicy::stream; }
    bool inDesktop() const { return authorizationPolicy == AuthorizationPolicy::desktop; }
    bool uiAttached() const { return panel && !onService(); }
    bool showingHost() const { return uiAttached() && !transport && !reconnect && panel->status.state != SessionState::idle; }
    void configureTls(QSslSocket* socket);
    void launchStream();
    void updatePanel(Clock::time_point now);
    void updateHost();
    void updateStream();
    void beginHosting(bool signIn);
    void resetSource();
    void attachPanel();
    QJsonObject describePeer() const;
    bool readPeer(const QJsonObject& info);
    std::optional<UdpTimingLog> udpTimings;
    std::optional<stream::UdpGsoSender> videoSender;
    std::optional<stream::UdpReceiver> videoReceiver;
    std::optional<congestion::EjyCc> congestionControl;
    congestion::Config congestionConfig;
    congestion::RateDecision previousCongestionDecision;
    std::optional<stream::LossRecoverPayload> recoveryRequest;
    struct LtrMark { std::uint32_t frameId{}; std::uint64_t token{}; };
    std::array<LtrMark, 2> ltrMarks;
    std::uint32_t confirmedFrameId{};
    std::uint32_t unconfirmedVideoTail{};
    Clock::time_point videoDrainedAt{};
    double avgFrameWireBytes{};
    bool drsAtLowestTier = false;
    std::uint64_t previousSettled = 0, previousLost = 0;
    std::uint64_t previousRxBytes = 0;
    Clock::time_point lastFeedback{}, videoBackoffAt{};
    std::chrono::milliseconds mediaRtt{};
    quint16 peerVideoPort = 0;
    Clock::time_point videoSetupDeadline{};
    bool videoReady = false;
    bool videoPaused = false;
    bool waitingForKey = true;
    bool requireIdr = true;
    Clock::time_point decoderRefreshAt{};
    unsigned wireBps = 0;
    double sentBps = 0;
    std::optional<bool> requestedVideoEncryption;
    InputLink input;
    Playback playback;
    std::optional<MouseTimingLog> mouseTimings;
    std::mutex playbackMutex;
    std::atomic<int> maxInputPlaybackUs{-1};
    std::atomic<bool> hostInputCaptured{};
    std::atomic<MouseMode> hostInputMode{MouseMode::desktop};
    std::atomic<InputBackend> hostMouseBackend{InputBackend::unknown};
    bool peerMouseBackend = false;
    bool peerDesktopLockKeys = false;
    std::atomic<std::uint32_t> hostInputGeneration{};
    std::uint32_t firstInputGeneration{};
    bool keepDesktopInput{}, sourcePending{}, inputPaused{};
    void resumeDesktopInput();
    void pauseControllerInput(bool pause, bool lockKeys);
    std::mutex inputSendMutex;
    std::set<std::int32_t> sentKeysDown, sentButtonsDown;
    Clock::time_point lastKeyboardInput{}, lastMouseInput{};
    std::atomic<bool> inputSendActive{};
    std::atomic<std::uint32_t> inputGeneration{};
    std::uint64_t inputEpoch = 0;
    AuthorizationPolicy authorizationPolicy;
    bool managesBoot = false;
    bool loopback = false;
    bool bootListening() const;
    void enableBootListener();
    void disableBootListener();
    bool pairedControl() const;
    bool savePairing(const QByteArray& id);
    SessionStatus view;
    Phase phase = Phase::hello;
    bool incoming = false;
    bool localApproval = false;
    bool remoteApproval = false;
    bool remoteCaptured = false;
    bool keysNeedRelease = false;
    Endpoint target;
    std::optional<ReconnectPlan> reconnect;
    bool peerCanReconnect = false;
    bool peerUpgradeWait = false;
    bool awaitingUpgradeAck = false;
    bool peerHasPairing = false;
    std::string stoppedTrace;
    std::string expectedDevice;
    QByteArray remoteFingerprint;
    QByteArray remoteId;
    QByteArray localSecret;
    QByteArray remoteCommitment;
    Clock::time_point deadline{};
    Clock::time_point lastControlRead{};
    Clock::time_point lastControlWrite{};
    Clock::time_point lastPointerSample{};
    Clock::time_point lastCursorSample{};
    std::uintptr_t lastCursorHandle = 0;
    bool peerSystemArrow = false;
    std::optional<GameTurnMode> hostTurn; // Fixed for the lifetime of the current input worker.
    bool desktopStarted = false;
    bool peerDesktopUpdates = false;
    bool peerDesktopModes = false;
    bool peerScreenTabs = false;
    std::function<bool()> signInRequired;
    bool timerPeriodActive = false;
    std::optional<VideoSettings> initialVideo;
    std::optional<std::uint32_t> automaticCodecDecoders;
    qint64 frameNumber = 0;
    Clock::time_point lastFrame{};
    QJsonObject hostSample;
    std::uint64_t videoEpoch = 0;
    std::function<void()> frameReady;
    std::optional<VideoSettings> requestedVideo;
    Clock::time_point chromaConfirmationDeadline{};
    std::optional<std::wstring> chromaPresentation;
    bool revertingChroma = false;
    bool peerLocalCursor = false;
    bool explicitVideoRequest = false;
    std::optional<VideoSettings> initialNativeOffer;
    bool recheckDecoder = false;
    bool hostUsingUnconfirmedNative = false;
    Clock::time_point videoSampleStart{};
    std::uint64_t receivedVideoBytes = 0;
    Clock::time_point lastVideoPing{};
    qint64 outstandingVideoPing = 0;
    std::uint32_t decoderFormats = codecBit(VideoCodec::h264);
    std::uint32_t peerDecoderFormats = codecBit(VideoCodec::h264);
    std::optional<HardwareDecoderCapabilities> displayDecoders{HardwareDecoderCapabilities{}};
    HardwareDecoderCapabilities hardwareDecoders;
    std::uint32_t peerDecoder444 = 0;
    std::uint32_t peerNative444Codecs = 0;
    std::uint32_t peerRegional444Codecs = 0;
    std::uint32_t peerRegionalRects = 0;
    std::uint32_t advertisedRegionalRects = 0;
    RegionalRectangles regionalRects;
    MouseMode requestedMode = MouseMode::automatic;
    PointerModeDetector detector;
    std::optional<DesktopGeometry> pointerLayout;
    Context(std::wstring profile, Playback::Submit submit, AuthorizationPolicy policy);
    ~Context() override;

    QString peerGroup(QByteArray id) const { return "peers/" + QString::fromLatin1(id) + "/"; }
    QString peerGroup() const { return peerGroup(remoteId); }

    bool desktopStreamActive() const
    {
        return view.state == SessionState::hosting && desktopStarted && videoReady && !videoPaused && videoSender;
    }

    void applyAudioPermission(bool allowed);
    void audioControl(const QString& type, const QJsonObject& message);
    void updateAudio(Clock::time_point now);
    bool adjustAudio(Clock::time_point now);
    void sendAudioMark(const EncodedVideoFrame& frame, std::uint32_t number, Clock::time_point now);
    void sampleAudio(Clock::time_point now);
    void retryAudio(bool notify, const QString& reason);
    void restartAudio(audio::Quality quality);
    void stopAudio(bool notify, std::wstring message = {});
    bool fileControl(const QString& type, const QJsonObject& message);
    void openFilePort();
    void updateFiles(Clock::time_point now);
    bool persist();
    void finish(std::wstring message, bool graceful = false);
    void closeConnection(std::wstring message, bool graceful);
    void endByUser(std::wstring message);
    void dial();
    void startRecovery();
    void beginUpgrade();
    void transportLost(std::wstring message, bool upgrading = false);
    void updateRecovery(Clock::time_point now);
    void awaitRecoveryFrame(Clock::time_point now);
    void setup(QSslSocket* socket, bool accepting);
    void accept(Listener::AdoptSocket adopt);
    void encrypted();

    void sendControl(QJsonObject message);
    void readControl();
    bool readClipboard();
    void writeClipboard();
    bool handleControl(const QJsonObject& message);
    void deny(std::wstring message);
    void confirmPairing(bool matches);
    void checkApprovals();
    void authorize(bool allow);
    static QByteArray commitment(const QByteArray& fingerprint, const QByteArray& nonce);
    static QByteArray decodeHex(const QJsonObject& object, const char* field, qsizetype size);
    static QString hexField(const QByteArray& bytes);

    quint16 openInput(const QByteArray& secret);
    void sendInputProtocol(InputEvent event, bool releaseAck = false);
    void publishMode(MouseMode mode, const std::optional<PointerState>& pointer);
    void closeInput();
    void releaseHeldInput();
    void applyHostInput(ReceivedInput event, std::uint64_t epoch);
    void releaseRemoteInput(InputReleaseReason reason);
    void receiveOnHost(InputEvent event);
    void receiveOnController(InputEvent event, bool releaseAck);
    bool handleInputControl(const QJsonObject& message);
    void stopSendingInput();
    void sampleInputActivity(Clock::time_point now);
    void samplePointer(Clock::time_point now);
    void sampleCursor(Clock::time_point now);
    bool readCursor();

    void startActiveSession();
    void pauseDesktopSharing();
    void updateDesktopMessage();
    void updateSignIn();
    void publishSignIn();
    void startDesktop();
    bool handleVideoControl(const QString& type, const QJsonObject& message);
    static void setHostTimerResolution(bool hosting);
    void finishVideoSettings(bool applied, std::wstring reason = {});
    bool retryPaired444();
    void completeChromaSwitch();

    void configureCongestion(const VideoSettings& settings, Clock::time_point now);
    void applyCongestionDecision();
    congestion::Traffic videoTraffic() const;
    stream::UdpTransportConfig videoConfig(const QByteArray& key) const;
    stream::UdpPeer videoRemote(quint16 port) const;
    void readMediaReport(const stream::SenderFeedback& feedback);
    void onVideoLoss(stream::LossRecoverPayload loss);
    std::optional<EncodedVideoFrame> receiveFrame(stream::TransportFrame record);
    bool updateVideoTransport(Clock::time_point now);
    void sampleVideo(Clock::time_point now);

    void startTrace(const QUuid& id);
    void update();
};
}
}
