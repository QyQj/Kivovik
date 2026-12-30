module;
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslConfiguration>
#include <QSslSocket>

module kivovik.session;

import :state;
import :file_progress;
import kivovik.user_exchange;
import :host_panel;
import :stream_process;
import :listener;
import :reconnect_plan;
import :identity;
import :stream_log;
import std;

namespace kivovik {

QByteArray session_detail::Context::decodeHex(const QJsonObject& object, const char* field, qsizetype size)
{
    const auto text = object.value(QLatin1StringView(field)).toString().toLatin1();
    if (text.size() != 2 * size) return {};
    const auto decoded = QByteArray::fromHex(text);
    return decoded.toHex() == text ? decoded : QByteArray{};
}

QString session_detail::Context::hexField(const QByteArray& bytes) { return QString::fromLatin1(bytes.toHex()); }

static QByteArray controlLine(const QJsonObject& message)
{
    return QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
}

void session_detail::Context::sendControl(QJsonObject message)
{
    if (!writeControl(controlLine(message))) return finish(L"本地控制通道已关闭。");
    lastControlWrite = Clock::now();
}

void session_detail::Context::deny(std::wstring message)
{
    sendControl({{"type", "deny"}});
    finish(std::move(message), true);
}

void session_detail::Context::configureTls(QSslSocket* socket)
{
    auto options = QSslConfiguration::defaultConfiguration();
    options.setProtocol(QSsl::TlsV1_2OrLater);
    options.setLocalCertificate(identity.certificate);
    options.setPrivateKey(identity.key);
    options.setPeerVerifyMode(QSslSocket::VerifyPeer);
    socket->setSslConfiguration(options);
    socket->setReadBufferSize(2 * maxMessageBytes);
    QObject::connect(socket, &QSslSocket::sslErrors, this, [socket](const QList<QSslError>& errors) {
        // Self-issued peers are authenticated by the stored fingerprint or the two-screen code.
        if (std::ranges::all_of(errors, [](const auto& error) {
            switch (error.error()) {
            case QSslError::SelfSignedCertificate:
            case QSslError::CertificateUntrusted:
            case QSslError::UnableToGetLocalIssuerCertificate:
            case QSslError::UnableToVerifyFirstCertificate:
            case QSslError::HostNameMismatch:
                return true;
            default:
                return false;
            }
        })) socket->ignoreSslErrors(errors);
    });
}

void session_detail::Context::setup(QSslSocket* socket, bool accepting)
{
    transport = tls = socket;
    incoming = accepting;
    view.state = SessionState::connecting;
    view.message = L"正在建立加密连接…";
    deadline = Clock::now() + connectionTimeout;
    configureTls(socket);
    QObject::connect(socket, &QSslSocket::encrypted, this, [this] { encrypted(); });
    QObject::connect(socket, &QSslSocket::readyRead, this, [this] { readControl(); });
    QObject::connect(socket, &QSslSocket::errorOccurred, this, [this, socket](QAbstractSocket::SocketError error) {
        if (transport != socket || (awaitingUpgradeAck && error == QAbstractSocket::SocketTimeoutError)) return;
        if (error == QAbstractSocket::SslHandshakeFailedError || error == QAbstractSocket::SslInvalidUserDataError
            || error == QAbstractSocket::SslInternalError)
            finish(socket->errorString().toStdWString());
        else transportLost(socket->errorString().toStdWString());
    });
    QObject::connect(socket, &QSslSocket::disconnected, this, [this, socket] {
        if (transport == socket) transportLost(L"对端已断开。");
    });
}

void session_detail::Context::accept(Listener::AdoptSocket adopt)
{
    if (transport || reconnect || !view.listenEnabled) return;
    auto* socket = new QSslSocket(this);
    if (!adopt(*socket)) {
        socket->deleteLater();
        return;
    }
    setup(socket, true);
    socket->startServerEncryption();
}

void session_detail::Context::encrypted()
{
    tls->setSocketOption(QAbstractSocket::LowDelayOption, 1);
    const auto peer = tls->peerCertificate();
    if (peer.isNull() || !peer.isSelfSigned()) {
        finish(L"对端没有提供可核验的设备证书。");
        return;
    }
    remoteFingerprint = sha256(peer.toDer());
    remoteId = remoteFingerprint.toHex();
    if (remoteFingerprint == localFingerprint
        || (!expectedDevice.empty() && expectedDevice != remoteId.toStdString())) {
        finish(L"实际设备身份与连接目标不符。");
        return;
    }
    if (onService()) {
        store.sync();
        ++panel->request;
        if (!incoming || (!pairedControl() && (!panel->canPair() || store.contains(peerGroup() + desktopPermission)))) {
            deny(L"设备尚未配对或控制权已撤销。");
            return;
        }
    }
    localSecret = secureRandom(32);
    if (localSecret.isEmpty()) {
        finish(L"无法生成配对随机数。");
        return;
    }
    lastControlRead = Clock::now();
    QJsonObject hello{{"type", "hello"}, {"version", streamSessionVersion},
                      {"name", QString::fromStdWString(localName)}, {"canReconnect", true},
                      {"commit", hexField(commitment(localFingerprint, localSecret))}};
    hello.insert("upgradeWait", true);
    hello.insert("paired", store.contains(peerGroup() + "name"));
    hello.insert("clipboard", 1);
    hello.insert("directFiles", 1);
    hello.insert("fileDrag", 1);
    if (soundDevices) {
        hello.insert("systemAudio", 1);
        hello.insert("audioRecovery", 1);
        hello.insert("audioClock", 1);
    }
    if (reconnect) hello.insert("resume", QString::fromStdString(reconnect->trace));
    sendControl(std::move(hello));
}

QByteArray session_detail::Context::commitment(const QByteArray& fingerprint, const QByteArray& nonce)
{
    // 配对承诺和显示码的前缀均属于协议，改名时保持不变。
    return sha256("EjyRDP pairing commitment v1" + fingerprint + nonce);
}

void session_detail::Context::readControl()
{
    while (transport && transport->bytesAvailable() > 0) {
        if (stream) {
            stream->readControl();
            return;
        }
        if (inStream() && userExchange && userExchange->state().toUser.pending() >= 120) {
            pendingDesktopRead = true;
            return;
        }
        const auto record = transport->peek(1);
        if (record == "C") {
            if (!readCursor()) return;
        } else if (record == "B") {
            if (!readClipboard()) return;
        } else {
            if (!transport->canReadLine() && transport->bytesAvailable() < maxMessageBytes) return;
            const auto line = transport->readLine(maxMessageBytes + 1);
            if (!line.endsWith('\n') || !secureControl()) {
                finish(L"收到无效的会话消息。");
                return;
            }
            const auto document = QJsonDocument::fromJson(line);
            if (!document.isObject() || !handleControl(document.object())) {
                if (transport) finish(L"收到无效或顺序错误的会话消息。");
                return;
            }
        }
        lastControlRead = Clock::now();
    }
}

bool session_detail::Context::handleControl(const QJsonObject& message)
{
    const auto type = message.value("type").toString();
    if (type == "deny") {
        finish(message.value("ended").toBool() ? L"对端已结束会话。" : L"对端取消了配对或拒绝了控制请求。");
        return true;
    }
    // While setup waits for the receipt, don't let an in-flight command take input again.
    if (awaitingUpgradeAck && type != "upgradeAck") return true;
    if (type == "hostUpgrading" || type == "upgradeAck") {
        if (!peerUpgradeWait || phase != Phase::input || view.traceId.empty()
            || message.value("trace").toString() != QString::fromStdString(view.traceId)) return false;
        if (type == "upgradeAck") {
            if (!incoming || !awaitingUpgradeAck) return false;
            // No command following the receipt may reacquire input on the old connection.
            finish(L"被控端正在升级。", true);
            return true;
        }
        if (incoming || view.state != SessionState::controlling) return false;
        // Setup may already have closed its socket. A failed receipt must not erase
        // the authenticated notice or convert the interruption into a normal outage.
        transport->disconnect(this);
        if (!writeControl(controlLine({{"type", "upgradeAck"}, {"trace", message.value("trace")}})))
            recordStreamEvent(false, view.traceId, {{"event", "upgrade_ack_write_failed"}});
        transportLost(L"被控端正在升级，等待重新连接。", true);
        return true;
    }
    if (type == "ping") {
        if (phase != Phase::input) return false;
        if (!incoming && videoReceiver && !videoPaused) {
            const auto tail = message.value("videoTail").toInteger();
            if (tail > 0 && tail <= std::numeric_limits<std::uint32_t>::max())
                videoReceiver->noteVideoTail(static_cast<std::uint32_t>(tail));
        }
        if (const auto probe = message.value("probe").toInteger(); incoming && probe > 0) {
            QJsonObject pong{{"type", "pong"}, {"probe", probe}};
            const auto now = Clock::now();
            // A congestion decision may last only one tick. Report it once without synchronizing clocks.
            const auto backoff = std::exchange(videoBackoffAt, {});
            if (!videoPaused && backoff != Clock::time_point{} && now - backoff < 2 * keepAliveInterval)
                pong.insert("videoBackoffMs", int(std::chrono::duration_cast<std::chrono::milliseconds>(now - backoff).count()));
            if (!hostSample.isEmpty()) pong.insert("stream", hostSample);
            if (udpTimings) {
                pong.insert("udpReceiveUs", udpTimings->us(now));
                pong.insert("udpReplyUs", udpTimings->us(Clock::now()));
            }
            sendControl(std::move(pong));
        }
        return true;
    }
    if (type == "pong" && !incoming && phase == Phase::input) {
        const auto probe = message.value("probe").toInteger();
        if (probe > 0 && probe == outstandingVideoPing) {
            const auto receivedAt = Clock::now();
            view.videoRoundTrip = std::chrono::duration_cast<std::chrono::microseconds>(receivedAt - lastVideoPing);
            const auto hostReceive = message.value("udpReceiveUs").toInteger(-1);
            const auto hostReply = message.value("udpReplyUs").toInteger(-1);
            if (udpTimings && hostReceive >= 0 && hostReply >= hostReceive)
                udpTimings->add("clock", udpTimings->us(lastVideoPing), hostReceive, hostReply, udpTimings->us(receivedAt));
            outstandingVideoPing = 0;
            if (transfer.progress && !transfer.reported) {
                const auto age = std::chrono::milliseconds(message.value("videoBackoffMs").toInt(-1));
                const auto backoff = age.count() >= 0 && age < 2 * keepAliveInterval
                    ? lastVideoPing - age : Clock::time_point{};
                transfer.progress->videoFeedback(backoff, videoPaused);
            }
            const auto sample = message.value("stream").toObject();
            const auto state = sample.value("state").toString();
            if (desktopStarted && (state == "packet_pacing" || state == "capturing"
                || state == "no_encoded_frame" || state == "encoder_pending" || state == "scheduled")) {
                view.hostPhase = state.toStdString();
                view.hostSampleReceived = receivedAt;
                const int target = sample.value("targetBitrate").toInt();
                const int limit = sample.value("bitrateLimit").toInt();
                view.hostTargetBps = std::clamp(target, 0, int(maxVideoBitrate));
                view.hostLimitBps = std::clamp(limit, 0, int(maxVideoBitrate));
                view.hostAudioReservedBps = std::clamp(sample.value("audioReservedBps").toInt(), 0, int(maxVideoBitrate));
                const auto age = sample.value("frameAgeMs").toInt(-1);
                view.hostActive = !sample.value("appLimited").toBool(true) && age >= 0 && age < 300
                    && sample.value("frame").toInteger() > 0;
                if (videoReceiver) {
                    const auto hostRttMs = sample.value("srttMs").toInteger(sample.value("mediaRttMs").toInteger(-1));
                    if (hostRttMs > 0 && hostRttMs <= 5000)
                        videoReceiver->updateRtt(std::chrono::milliseconds(hostRttMs));
                }
                recordStreamEvent(false, view.traceId, {{"event", "peer_sample"}, {"state", state},
                    {"frame", sample.value("frame").toInteger()}, {"frameAgeMs", sample.value("frameAgeMs").toInt()},
                    {"captureAgeMs", sample.value("captureAgeMs").toInt()}, {"emptyCaptures", sample.value("emptyCaptures").toInt()},
                    {"loopGapMs", sample.value("loopGapMs").toInt()},
                    {"targetBitrate", sample.value("targetBitrate").toInteger()}, {"controlRttMs", view.videoRoundTrip->count() / 1000}});
            }
        }
        return true;
    }
    if (type == "streamStall" && incoming && desktopStarted && view.state == SessionState::hosting) {
        const auto number = message.value("frame").toInteger(-1);
        if (number <= 0 || number > frameNumber) return false;
        QJsonObject event{{"event", "peer_stall"}, {"frame", number}};
        for (const auto key : {"bytes", "width", "height", "keyFrame", "hardwareEncode", "hardwareDecode", "sendGapMs", "captureWorkMs", "sendQueueWaitMs",
             "emptyCaptures", "imagesWithoutOutput", "sourceGapMs", "outputGapBeyondSourceMs", "skippedOutputFrames",
             "pacingSkipped", "pacingBacklogMs", "presentationWaitMs", "socketQueueBytes", "encodeMs", "arrivalGapMs", "assembleMs", "receiverQueueMs", "guiPickupMs", "decoderQueueMs",
             "decodeWorkMs", "uiWaitMs", "outputGapMs", "swapWaitMs", "controlRttMs", "fpsLimit", "encrypted"})
            if (message.contains(key)) event.insert(key, message.value(key).toInteger(-1));
        const auto stage = message.value("stage").toString();
        for (const auto known : {"ui_dispatch", "decode", "gui_pickup", "presentation_queue", "receiver_queue", "decoder_queue", "receive_payload", "encode", "capture",
             "packet_pacing", "delivery_gap", "source_update_gap", "host_output_gap", "encoder_pending", "receive_gap", "output_gap", "window_swap"})
            if (stage == known) event.insert("stage", stage);
        recordStreamEvent(true, view.traceId, std::move(event));
        return true;
    }
    if (type == "hello" && phase == Phase::hello) {
        const auto name = message.value("name").toString().trimmed();
        remoteCommitment = decodeHex(message, "commit", 32);
        if (message.value("version").toInt() != streamSessionVersion) {
            finish(L"两端版本不一致，请在两台电脑上使用相同版本的 Kivovik。");
            return true;
        }
        if (remoteCommitment.isEmpty() || name.isEmpty() || name.size() > 63 || localSecret.isEmpty())
            return false;
        peerCanReconnect = message.value("canReconnect").toBool();
        peerUpgradeWait = peerCanReconnect && message.value("upgradeWait").toBool();
        // Older peers did not send this hint. Only a local saved identity can authorize automatic approval.
        peerHasPairing = message.value("paired").toBool(true);
        peerClipboard = message.value("clipboard").toInt() == 1;
        peerDirectFiles = peerClipboard && message.value("directFiles").toInt() == 1;
        peerFileDrag = peerDirectFiles && message.value("fileDrag").toInt() == 1;
        peerSystemAudio = message.value("systemAudio").toInt() == 1;
        view.audioSupported = soundDevices && peerSystemAudio;
        view.adaptiveAudio = view.audioSupported && message.value("audioRecovery").toInt() == 1;
        peerAudioClock = view.adaptiveAudio && message.value("audioClock").toInt() == 1;
        if (incoming && message.contains("resume")) {
            const auto resume = message.value("resume").toString().toStdString();
            if (resume.empty() || resume == stoppedTrace || !peerHasPairing || !pairedControl()
                || !store.contains(peerGroup() + "name")) {
                deny(L"上次会话已结束或控制权已撤销。");
                return true;
            }
        }
        if (reconnect && (!peerCanReconnect || !peerHasPairing || !store.contains(peerGroup() + "name"))) {
            deny(L"重连需要双方支持并保留配对。");
            return true;
        }
        view.peerName = name.toStdWString();
        phase = Phase::reveal;
        sendControl({{"type", "reveal"}, {"secret", hexField(localSecret)}});
        return true;
    }
    if (type == "reveal" && phase == Phase::reveal) {
        const auto secret = decodeHex(message, "secret", 32);
        if (secret.isEmpty() || commitment(remoteFingerprint, secret) != remoteCommitment)
            return false;
        if (incoming && (!peerHasPairing || !pairedControl())
            && ((signInRequired && signInRequired()) || (onService() && !panel->canPair()))) {
            deny(L"Windows 已锁定，请先解锁被控机并完成配对。");
            return true;
        }
        const auto transcript = incoming ? remoteFingerprint + localFingerprint + secret + localSecret
                                         : localFingerprint + remoteFingerprint + localSecret + secret;
        view.pairingCode = sha256("EjyRDP pairing display v1" + transcript).toHex().left(8).toUpper().toStdString();
        phase = Phase::approval;
        deadline = Clock::now() + approvalTimeout;
        view.state = SessionState::pairing;
        view.message = incoming ? L"请核对配对码。允许远控后，对端可控制键鼠、浏览本机固定磁盘并传输文件。"
                                : L"请在两台电脑上核对本次配对码。";
        if (peerClipboard) view.message += L" 远控期间会双向同步新复制的文字和图片。";
        if (peerDirectFiles) view.message += L" 复制文件会共享选择信息，粘贴时传输。";
        if (peerHasPairing && store.contains(peerGroup() + "name")) confirmPairing(true);
        return true;
    }
    if (type == "approved" && phase == Phase::approval && !remoteApproval) {
        remoteApproval = true;
        checkApprovals();
        return true;
    }
    if (type == "offer" && !incoming && phase == Phase::offer) {
        view.signInDesktop = message.value("signIn").toBool();
        applyAudioPermission(view.audioSupported && message.value("audioAllowed").toBool());
        phase = Phase::input;
        tls->setReadBufferSize(maxCursorDimension * maxCursorDimension * 4 + cursorHeaderBytes + maxMessageBytes);
        startActiveSession();
        if (reconnect && transport) awaitRecoveryFrame(Clock::now());
        return true;
    }
    if (type == "desktopStatus" && !incoming && phase == Phase::input && desktopStarted
        && message.value("signIn").isBool() && message.value("error").isString()) {
        const bool signIn = message.value("signIn").toBool();
        const bool stable = message.value("keepDesktopInput").toBool();
        if (stable) pauseControllerInput(message.value("pauseInput").toBool());
        if (view.signInDesktop != signIn) {
            if (!stable && (view.capture == CaptureState::captured || view.capture == CaptureState::acquiring))
                stopSendingInput();
            view.cursor.reset();
            if (signIn) {
                view.videoEncrypted = true;
                pauseDesktopSharing();
            }
        }
        view.signInDesktop = signIn;
        updateDesktopMessage();
        view.signInError = signIn ? message.value("error").toString().left(256).toStdWString() : std::wstring{};
        return true;
    }
    if (type == "mouseBackend" && !incoming && phase == Phase::input) {
        if (view.capture != CaptureState::captured || inputPaused || view.signInDesktop
            || message.value("generation").toInteger(-1) != inputGeneration.load()) return true;
        const auto backend = message.value("backend").toString();
        if (backend == "umdf2") view.mouseBackend = InputBackend::umdf;
        else if (backend == "SendInput") view.mouseBackend = InputBackend::windows;
        return true;
    }
    if (type == "input" && phase == Phase::input) return handleInputControl(message);
    if (phase == Phase::input && type.startsWith("audio")) {
        if (view.audioSupported) audioControl(type, message);
        return true;
    }
    if (phase == Phase::input && type.startsWith("file"))
        return inStream() ? forwardFile(trayChannel(), type, message) : fileControl(type, message);
    return handleVideoControl(type, message);
}

void session_detail::Context::confirmPairing(bool matches)
{
    if (phase != Phase::approval || localApproval) return;
    if (!matches) {
        deny(L"已取消配对。");
        return;
    }
    localApproval = true;
    view.state = SessionState::negotiating;
    view.pairingCode.clear();
    view.message = L"等待对端确认身份…";
    sendControl({{"type", "approved"}});
    checkApprovals();
}

void session_detail::Context::checkApprovals()
{
    if (!localApproval || !remoteApproval) return;
    const auto grant = store.value(peerGroup() + desktopPermission);
    const bool revoked = incoming && grant.isValid() && !grant.toBool();
    if (revoked && (authorizationPolicy == AuthorizationPolicy::automatic || onService())) {
        deny(L"本机已撤销该设备的控制权。");
        return;
    }
    if (onService() && !grant.toBool()) {
        if (!panel->canPair()) return deny(L"请在已登录的被控机完成配对。");
        panel->needsGrant = true;
        return;
    }
    if (!revoked && !onService()) {
        const bool known = store.contains(peerGroup() + "name");
        store.setValue(peerGroup() + "name", QString::fromStdWString(view.peerName));
        if (!(known ? persist() : savePairing(remoteId))) {
            if (!known) store.remove(peerGroup().chopped(1));
            deny(L"无法保存配对设备。");
            return;
        }
    }
    deadline = Clock::now() + approvalTimeout;
    if (!incoming) {
        phase = Phase::offer;
        view.message = L"正在协商远程会话…";
        return;
    }
    phase = Phase::authorization;
    view.state = SessionState::authorizing;
    view.message = L"对端请求查看主显示器、控制键鼠并传输文件。";
    if (peerClipboard) view.message += L" 双方新复制的文字和图片会自动同步。";
    if (peerDirectFiles) view.message += L" 复制文件会共享选择信息，粘贴时传输。";
    if (grant.toBool() || authorizationPolicy == AuthorizationPolicy::automatic) authorize(true);
}

void session_detail::Context::authorize(bool allow)
{
    if (!incoming || phase != Phase::authorization) return;
    if (!allow || !view.listenEnabled) {
        deny(L"已拒绝控制请求。");
        return;
    }
    const bool signIn = signInRequired && signInRequired();
    if (signIn && !pairedControl()) {
        deny(L"Windows 已锁定，无法授予新的远控权限。");
        return;
    }
    if (onService()) {
        if (!pairedControl()) return deny(L"设备尚未配对或控制权已撤销。");
        launchStream();
        return;
    }
    {
        store.setValue(peerGroup() + "name", QString::fromStdWString(view.peerName));
        store.setValue(peerGroup() + desktopPermission, true);
        if (!persist()) {
            store.remove(peerGroup() + desktopPermission);
            deny(L"无法保存本机授予的权限。");
            return;
        }
    }
    beginHosting(signIn);
}

void session_detail::Context::beginHosting(bool signIn)
{
    view.signInDesktop = signIn;
    QJsonObject offer{{"type", "offer"}, {"signIn", view.signInDesktop}};
    if (view.audioSupported) offer.insert("audioAllowed", view.audioSharing && !view.signInDesktop);
    sendControl(std::move(offer));
    phase = Phase::input;
    lastControlRead = Clock::now();
    startActiveSession();
}
}
