module;
#include <QJsonObject>
#include <QSslSocket>

module kivovik.session;

import :state;
import :reconnect_plan;
import :stream_log;
import :stream_process;
import std;

namespace kivovik {
using namespace std::chrono_literals;
using session_detail::ReconnectPlan;

void session_detail::Context::endByUser(std::wstring message)
{
    if (stream && stream->ending()) return;
    if (incoming && !view.traceId.empty()) stoppedTrace = view.traceId;
    if (stream) {
        view.message = std::move(message);
        stream->requestDisconnect();
        return;
    }
    if (transport && secureControl())
        sendControl({{"type", "deny"}, {"ended", true}});
    finish(std::move(message), true);
}

void session_detail::Context::startRecovery()
{
    if (reconnect) return;
    stopAudio(true);
    reconnect.emplace(remoteId.toStdString(), view.peerName, view.traceId, view.videoSettings,
                      requestedMode, lastControlRead, lastControlRead + 2 * controlTimeout);
    view.recovery = RecoveryStage::waiting;
    recordStreamEvent(false, view.traceId, {{"event", "control_wait"}});
}

void session_detail::Context::transportLost(std::wstring message, bool upgrading)
{
    // A fresh connection would show the physical desktop before privacy could be confirmed.
    const auto privateOutput = [](const VideoSettings& video) {
        return video.virtualDisplay && video.virtualDisplay->privacy;
    };
    if (!incoming && (privateOutput(view.videoSettings) || (requestedVideo && privateOutput(*requestedVideo)))) {
        finish(L"隐私连接中断，已停止自动重连。请重新连接并启用隐私模式。");
        return;
    }
    if (incoming || (!reconnect && view.state != SessionState::controlling)
        || (view.state == SessionState::controlling && !peerCanReconnect)) {
        finish(std::move(message));
        return;
    }
    startRecovery();
    if (upgrading && !reconnect->upgrade) {
        reconnect->upgrade = true;
        reconnect->started = Clock::now();
        reconnect->nextAttempt = reconnect->started + ReconnectPlan::retryInterval;
        recordStreamEvent(false, view.traceId, {{"event", "upgrade_wait"}});
    }
    closeConnection(std::move(message), upgrading);
    view.waitingForUpgrade = reconnect->upgrade;
    view.state = SessionState::connecting;
    view.peerName = reconnect->name;
    view.peerId = reconnect->device;
    view.reconnectAttempts = reconnect->attempts;
    const auto now = Clock::now();
    view.recoverySeconds = reconnect->remaining(now);
    view.recovery = reconnect->disconnectedStage(now);
}

void session_detail::Context::awaitRecoveryFrame(Clock::time_point now)
{
    view.waitingForUpgrade = false;
    view.recovery = RecoveryStage::restoring;
    reconnect->trace = view.traceId;
    reconnect->awaitFrameSince = now;
    requestedMode = reconnect->mode;
    if (requestedMode != MouseMode::automatic)
        sendInputProtocol({InputKind::chooseMode, std::to_underlying(requestedMode)});
}

void session_detail::Context::updateRecovery(Clock::time_point now)
{
    const auto silence = now - lastControlRead;
    if (incoming) {
        // A one-way control stall can leave the controller connected and still listening.
        if (sound && view.adaptiveAudio)
            sendControl({{"type", "audioRetry"}, {"id", int(audioSequence)}});
        stopAudio(!view.adaptiveAudio);
        if (silence >= 2 * controlTimeout) finish(L"会话连接超时。");
        else if (remoteCaptured) releaseRemoteInput(InputReleaseReason::transportFailed);
        return;
    }
    if (view.recovery == RecoveryStage::expired) return;
    if (!reconnect) {
        startRecovery();
        if (view.capture == CaptureState::captured || view.capture == CaptureState::acquiring)
            stopSendingInput();
    }
    const bool restoring = view.state == SessionState::controlling && view.recovery == RecoveryStage::restoring
        && silence < ReconnectPlan::wait;
    // A deliberately suspended display consumes neither the next outage's retry time nor frame time.
    if (restoring && videoPaused) reconnect->started = lastControlRead;
    view.recoverySeconds = reconnect->remaining(now);
    const bool frameTimedOut = restoring && !videoPaused && now - reconnect->awaitFrameSince >= 2 * controlTimeout;
    if (!view.recoverySeconds && (!restoring || frameTimedOut)) {
        closeConnection(reconnect->upgrade ? L"等待被控端升级超时。" : L"自动重连超时。", false);
        view.peerName = reconnect->name;
        view.peerId = reconnect->device;
        view.recovery = RecoveryStage::expired;
        view.reconnectAttempts = reconnect->attempts;
        return;
    }

    if (view.state == SessionState::controlling) {
        if (silence >= 2 * controlTimeout) {
            transportLost(L"会话连接超时。");
            if (!reconnect) return;
        } else if (silence >= ReconnectPlan::wait) {
            view.recovery = RecoveryStage::waiting;
        } else if (view.recovery != RecoveryStage::restoring) {
            awaitRecoveryFrame(now);
        } else if (frameTimedOut) {
            transportLost(L"等待恢复画面超时。");
            if (!reconnect) return;
        }
    }

    if (view.recovery == RecoveryStage::grace) view.recovery = reconnect->disconnectedStage(now);
    if (transport && view.recovery == RecoveryStage::reconnecting && now >= reconnect->nextAttempt)
        transportLost(L"重连握手超时。");
    if (transport || now < reconnect->nextAttempt) return;
    view.recovery = RecoveryStage::reconnecting;
    view.reconnectAttempts = ++reconnect->attempts;
    reconnect->nextAttempt = now + ReconnectPlan::retryInterval;
    expectedDevice = reconnect->device;
    initialVideo = reconnect->settings;
    dial();
}

void Session::retryConnection()
{
    if (impl->view.recovery != RecoveryStage::expired) return;
    const auto now = Clock::now();
    impl->reconnect->upgrade = false;
    impl->reconnect->started = now;
    impl->reconnect->nextAttempt = now;
    impl->reconnect->attempts = 0;
    impl->view.recovery = RecoveryStage::reconnecting;
    impl->updateRecovery(now);
}

void Session::confirmRecoveryFrame(std::string_view traceId, Clock::time_point receivedAt)
{
    auto& s = *impl;
    if (s.videoPaused || s.view.recovery != RecoveryStage::restoring || s.view.traceId != traceId
        || receivedAt < s.reconnect->awaitFrameSince || Clock::now() - s.lastControlRead >= ReconnectPlan::wait) return;
    recordStreamEvent(false, s.view.traceId, {{"event", "control_restored"}, {"attempts", s.view.reconnectAttempts}});
    s.reconnect.reset();
    s.view.recovery = RecoveryStage::none;
    s.view.recoverySeconds = s.view.reconnectAttempts = 0;
}
}
