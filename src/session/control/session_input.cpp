module;
#include <QHostAddress>
#include <QJsonObject>
#include <QSslSocket>
#include <QtEndian>

module kivovik.session;

import :state;
import kivovik.pointer_mode;
import :mouse_packets;
import kivovik.sign_in;
import :identity;
import std;

namespace kivovik {

bool session_detail::Context::readCursor()
{
    if (incoming || view.state != SessionState::controlling || !desktopStarted || !peerLocalCursor) {
        finish(L"鼠标外观到达顺序无效。");
        return false;
    }
    const auto header = transport->peek(cursorHeaderBytes);
    if (header.size() < cursorHeaderBytes) return false;
    const auto width = qFromBigEndian<quint16>(header.constData() + 1);
    const auto height = qFromBigEndian<quint16>(header.constData() + 3);
    const auto hotX = qFromBigEndian<quint16>(header.constData() + 5);
    const auto hotY = qFromBigEndian<quint16>(header.constData() + 7);
    const bool hidden = width == 0 && height == 0 && hotX == 0 && hotY == 0;
    // A zero-size cursor with marker 1 selects the controller's native arrow.
    const bool systemArrow = width == 0 && height == 0 && hotX == 1 && hotY == 0;
    if (!hidden && !systemArrow && !validCursorGeometry(width, height, hotX, hotY)) {
        finish(L"收到无效的鼠标外观。");
        return false;
    }

    const qsizetype bytes = static_cast<qsizetype>(width) * height * sizeof(std::uint32_t);
    if (transport->bytesAvailable() < cursorHeaderBytes + bytes) return false;
    transport->skip(cursorHeaderBytes);
    if (hidden) {
        view.cursor.reset();
    } else if (systemArrow) {
        view.cursor = std::make_shared<CursorAppearance>(CursorAppearance{.systemArrow = true});
    } else {
        auto cursor = std::make_shared<CursorAppearance>(CursorAppearance{width, height, hotX, hotY});
        cursor->premultipliedArgb.resize(width * height);
        transport->read(reinterpret_cast<char*>(cursor->premultipliedArgb.data()), bytes);
        view.cursor = std::move(cursor);
    }
    return true;
}

quint16 session_detail::Context::openInput(const QByteArray& secret)
{
    InputMasterKey keys;
    std::memcpy(keys.data(), secret.constData(), keys.size());
    const auto port = input.open(localAddress().toString().toStdString(),
                                 peerAddress().toString().toStdString(), keys, incoming,
                                 traceMousePackets(incoming, view.traceId));
    if (port && incoming) {
        mouseTimings.emplace(view.traceId);
        input.setReceiveHandler([this, epoch = inputEpoch](ReceivedInput event) { applyHostInput(event, epoch); });
    } else if (port) {
        input.setReceiveHandler([](InputEvent) {}); // The controller consumes only ACKs.
    }
    return port;
}

void session_detail::Context::sendInputProtocol(InputEvent event, bool releaseAck)
{
    QJsonObject message{{"type", "input"}, {"kind", static_cast<int>(event.kind)}, {"x", event.x}, {"y", event.y},
                        {"generation", qint64(event.modeGeneration)}, {"releaseAck", releaseAck}};
    if (event.kind == InputKind::acquired) {
        message.insert("desktopPositions", true);
        message.insert("supportsCursorTurn", true);
        message.insert("supportsRawTurn", true);
        if (view.syncLockKeys) message.insert("lockKeys", true);
        if (peerDesktopLockKeys) message.insert("desktopLockKeys", true);
        message.insert("cursorTurnFences", hostTurn.has_value());
    }
    sendControl(message);
}

void session_detail::Context::publishMode(MouseMode mode, const std::optional<PointerState>& pointer)
{
    view.mode = mode;
    std::uint32_t generation;
    {
        std::lock_guard lock(playbackMutex);
        hostInputMode = mode;
        hostMouseBackend = InputBackend::unknown;
        view.mouseBackend = InputBackend::unknown;
        generation = ++hostInputGeneration;
    }
    const auto normalized = pointer ? pointer->layout.normalized(pointer->position) : std::nullopt;
    const auto position = normalized
        ? (static_cast<std::uint32_t>(normalized->x) << 16) | static_cast<std::uint32_t>(normalized->y) : 0u;
    sendInputProtocol({InputKind::modeChanged, std::to_underlying(mode),
                       std::bit_cast<std::int32_t>(position), generation});
}

void session_detail::Context::closeInput()
{
    {
        std::lock_guard lock(inputSendMutex);
        inputSendActive = false;
        view.keyboardRevision = 0;
        view.syncLockKeys = false;
        sentKeysDown.clear();
        sentButtonsDown.clear();
        lastKeyboardInput = lastMouseInput = {};
        view.keyboardActive = view.mouseActive = false;
        ++inputEpoch;
    }
    hostInputCaptured = false;
    peerMouseBackend = false;
    peerDesktopLockKeys = false;
    view.mouseBackend = InputBackend::unknown;
    detector.reset(Clock::now());
    pointerLayout.reset();
    if (desktopClient) desktopClient->stopPointer();
    input.close();
    mouseTimings.reset();
}

void session_detail::Context::releaseHeldInput()
{
    std::lock_guard lock(playbackMutex);
    keysNeedRelease = !playback.releaseAll();
}

void session_detail::Context::applyHostInput(ReceivedInput event, std::uint64_t epoch)
{
    {
        std::lock_guard lock(playbackMutex);
        if (!hostInputCaptured || event.modeGeneration < firstInputGeneration) return;
        const bool movement = event.kind == InputKind::absoluteMove || event.kind == InputKind::relativeMove;
        if (movement) {
            if (event.modeGeneration != hostInputGeneration
                || (event.kind == InputKind::relativeMove) != (hostInputMode == MouseMode::game)) return;
        }
        const auto start = Clock::now();
        const bool applied = playback.apply(event, hostTurn);
        const auto end = Clock::now();
        const auto elapsedUs = static_cast<int>((end - start) / std::chrono::microseconds(1));
        const auto& injection = playback.lastInjection();
        if (applied && !injection.skipped) {
            mouseTimings->noteBackend(injection.backend);
            if (movement && injection.sent && injection.sent == injection.count)
                hostMouseBackend.store(injection.backend, std::memory_order_relaxed);
        }
        if (event.kind == InputKind::relativeMove && injection.count)
            mouseTimings->add(injection, event, start, end);
        if (event.kind == InputKind::buttonUp && event.x == std::to_underlying(MouseButton::right))
            mouseTimings->flush();
        if (elapsedUs > maxInputPlaybackUs.load(std::memory_order_relaxed))
            maxInputPlaybackUs.store(elapsedUs, std::memory_order_relaxed);
        if (applied) return;
        hostInputCaptured = false;
    }
    QMetaObject::invokeMethod(this, [this, epoch] {
        if (inputEpoch == epoch) releaseRemoteInput(InputReleaseReason::playbackRejected);
    }, Qt::QueuedConnection);
}

void session_detail::Context::releaseRemoteInput(InputReleaseReason reason)
{
    closeInput();
    remoteCaptured = false;
    lastCursorHandle = 0;
    releaseHeldInput();
    const bool releaseAck = reason == InputReleaseReason::requested;
    if (keysNeedRelease) reason = InputReleaseReason::playbackRejected;
    const bool rejected = reason == InputReleaseReason::playbackRejected;
    const bool higherIntegrity = rejected && foregroundRequiresHigherIntegrity();
    if (rejected)
        view.inputMessage = higherIntegrity ? L"前台程序的权限高于 Kivovik，Windows 拒绝了键鼠输入。"
                                            : L"Windows 未能回放或释放远端键鼠。";
    sendInputProtocol({InputKind::released, std::to_underlying(reason), higherIntegrity ? 1 : 0}, releaseAck);
}

void session_detail::Context::receiveOnHost(InputEvent event)
{
    switch (event.kind) {
    case InputKind::release:
        releaseRemoteInput(InputReleaseReason::requested);
        return;
    case InputKind::chooseMode:
        if (event.x < std::to_underlying(MouseMode::automatic)
            || event.x > std::to_underlying(MouseMode::game))
            return;
        requestedMode = static_cast<MouseMode>(event.x);
        detector.reset(Clock::now());
        if (!view.signInDesktop && remoteCaptured && requestedMode != MouseMode::automatic && requestedMode != view.mode)
            publishMode(requestedMode, desktopPointer());
        return;
    default:
        return;
    }
}

void session_detail::Context::receiveOnController(InputEvent event, bool releaseAck)
{
    switch (event.kind) {
    case InputKind::acquired:
        if (view.capture == CaptureState::acquiring) {
            view.capture = CaptureState::captured;
            inputSendActive = !inputPaused;
        }
        break;
    case InputKind::released:
        if (event.x == std::to_underlying(InputReleaseReason::requested)) {
            if (view.capture == CaptureState::releasing) view.capture = CaptureState::released;
            break;
        }
        closeInput();
        if (releaseAck || view.capture != CaptureState::releasing) view.capture = CaptureState::released;
        if (event.x == std::to_underlying(InputReleaseReason::transportFailed)) {
            view.inputMessage = L"无法使用键鼠数据通道。";
        } else {
            view.inputMessage = event.y == 1
                ? L"被控端前台程序的权限高于 Kivovik，Windows 拒绝了键鼠输入。"
                : L"被控端未能回放键鼠，请检查前台程序是否接受 Windows 模拟输入。";
        }
        break;
    case InputKind::modeChanged: {
        if ((event.x != std::to_underlying(MouseMode::desktop) && event.x != std::to_underlying(MouseMode::game))
            || event.modeGeneration <= inputGeneration)
            return;
        view.mode = static_cast<MouseMode>(event.x);
        view.mouseBackend = InputBackend::unknown;
        inputGeneration = event.modeGeneration;
        break;
    }
    default:
        break;
    }
}

void session_detail::Context::sampleInputActivity(Clock::time_point now)
{
    constexpr auto hold = std::chrono::milliseconds(300);
    std::lock_guard lock(inputSendMutex);
    view.keyboardActive = !sentKeysDown.empty() || now - lastKeyboardInput < hold;
    view.mouseActive = !sentButtonsDown.empty() || now - lastMouseInput < hold;
}

std::optional<PointerState> session_detail::Context::desktopPointer(bool refreshDevices) const
{
    return desktopClient ? desktopClient->pointer(refreshDevices) : observePointer(refreshDevices);
}

void session_detail::Context::beginPointerMode()
{
    detector.reset(Clock::now());
    const auto pointer = view.signInDesktop ? std::nullopt : desktopPointer(true);
    pointerLayout = pointer ? std::optional(pointer->layout) : std::nullopt;
    if (desktopClient) {
        view.syncLockKeys = peerDesktopLockKeys && !view.signInDesktop && desktopClient->supportsLockKeys();
    } else {
        if (!pointerLayout && !view.signInDesktop) pointerLayout = desktopGeometry();
        const std::lock_guard lock(playbackMutex);
        playback.bindDesktop(pointerLayout);
    }
    const auto initial = PointerModeDetector::initial(requestedMode, view.signInDesktop);
    if (requestedMode == MouseMode::automatic && pointer && pointer->visible)
        detector.sample(initial, pointer, {}, Clock::now());
    publishMode(initial, pointer);
    view.keyboardRevision = hostInputGeneration.load();
}

void session_detail::Context::samplePointer(Clock::time_point now)
{
    if (!incoming || view.signInDesktop || !remoteCaptured || sourcePending) return;
    const auto elapsed = now - lastPointerSample;
    if (elapsed < std::chrono::milliseconds(16)) {
        if (elapsed < std::chrono::milliseconds(8) || requestedMode != MouseMode::automatic
            || view.mode != MouseMode::desktop
            || !detector.pollAfterPress(playback.activity(), lastPointerSample, now, bool(desktopClient))) return;
    }
    lastPointerSample = now;
    if (!desktopClient) {
        // A held HID key can keep repeating even when no new packets arrive.
        std::unique_lock lock(playbackMutex, std::try_to_lock);
        if (lock && !playback.activeDesktop()) {
            lock.unlock();
            return releaseRemoteInput(InputReleaseReason::playbackRejected);
        }
    }
    const auto pointer = desktopPointer();
    if (pointer) {
        if (pointerLayout && pointer->layout != *pointerLayout) {
            ++sourceRevision;
            resetSource();
            return;
        }
        if (!pointerLayout && !desktopClient) {
            const std::lock_guard lock(playbackMutex);
            playback.bindDesktop(pointer->layout);
        }
        pointerLayout = pointer->layout;
    }
    if (requestedMode == MouseMode::automatic) {
        const auto mode = detector.sample(view.mode, pointer, playback.activity(), Clock::now());
        if (mode != view.mode) return publishMode(mode, pointer);
    }

    // Coalesce movement on the session thread. Never write to the control channel from the input worker.
    if (!peerMouseBackend || !hostInputCaptured) return;
    const auto backend = hostMouseBackend.load(std::memory_order_relaxed);
    if (backend == view.mouseBackend || (backend != InputBackend::windows && backend != InputBackend::umdf)) return;
    view.mouseBackend = backend;
    sendControl({{"type", "mouseBackend"}, {"generation", qint64(hostInputGeneration.load())},
                 {"backend", backend == InputBackend::umdf ? "umdf2" : "SendInput"}});
}

void session_detail::Context::sampleCursor(Clock::time_point now)
{
    constexpr qint64 cursorWriteWindow = 64 * 1024;
    if (!remoteCaptured || sourcePending || view.signInDesktop || !view.videoSettings.localCursor
        || (requestedVideo && screenChanged(view.videoSettings, *requestedVideo))
        || now - lastCursorSample < std::chrono::milliseconds(16)
        || pendingControl() >= cursorWriteWindow)
        return;
    lastCursorSample = now;
    const auto cursor = desktopClient ? desktopClient->cursor(lastCursorHandle, peerSystemArrow)
                                      : cursorChange(lastCursorHandle, peerSystemArrow);
    if (!cursor) return;

    const auto pixels = std::as_bytes(std::span(cursor->premultipliedArgb));
    QByteArray packet(cursorHeaderBytes + pixels.size(), Qt::Uninitialized);
    packet[0] = 'C';
    qToBigEndian<quint16>(cursor->width, packet.data() + 1);
    qToBigEndian<quint16>(cursor->height, packet.data() + 3);
    qToBigEndian<quint16>(cursor->systemArrow ? 1 : cursor->hotX, packet.data() + 5);
    qToBigEndian<quint16>(cursor->hotY, packet.data() + 7);
    std::ranges::copy(pixels, reinterpret_cast<std::byte*>(packet.data() + cursorHeaderBytes));
    transport->write(packet);
    lastControlWrite = now;
}

bool session_detail::Context::handleInputControl(const QJsonObject& message)
{
    const int kind = message.value("kind").toInt(-1);
    const int port = message.value("port").toInt();
    if (kind < 1 || kind > std::to_underlying(InputKind::modeChanged)) return false;
    InputEvent event{static_cast<InputKind>(kind), message.value("x").toInt(), message.value("y").toInt(),
                     static_cast<std::uint32_t>(message.value("generation").toInteger())};
    if (incoming && event.kind == InputKind::acquire) {
        const auto secret = decodeHex(message, "keys", sizeof(InputMasterKey));
        if (remoteCaptured || port < 1 || port > 65535 || secret.isEmpty()) return false;
        const auto localPort = openInput(secret);
        if (!localPort) {
            releaseRemoteInput(InputReleaseReason::transportFailed);
            return true;
        }
        const bool fences = message.value("cursorTurnFences").toBool();
        if (message.value("cursorTurn").toBool()) hostTurn = GameTurnMode::controllerCurve;
        else if (fences && (message.value("rawTurn").toBool() || message.value("splitTurn").toBool()))
            hostTurn = GameTurnMode::raw;
        else hostTurn.reset();
        if (keysNeedRelease) {
            releaseRemoteInput(InputReleaseReason::playbackRejected);
            return true;
        }
        peerSystemArrow = message.value("systemArrow").toBool();
        peerMouseBackend = message.value("mouseBackend").toBool();
        view.inputMessage.clear();
        remoteCaptured = true;
        lastCursorHandle = std::numeric_limits<std::uintptr_t>::max();
        const bool locks = message.value("lockKeys").toBool();
        // A grant can survive a switch from the login desktop to a different worker.
        peerDesktopLockKeys = desktopClient && locks && message.value("desktopLockKeys").toBool();
        beginPointerMode();
        if (!desktopClient) view.syncLockKeys = locks && !view.signInDesktop && playback.supportsLockKeys();
        input.setPeerPort(static_cast<quint16>(port), false, fences && hostTurn.has_value(),
                          view.syncLockKeys || peerDesktopLockKeys);
        hostInputCaptured = !sourcePending;
        sendInputProtocol({InputKind::acquired, localPort});
        return true;
    } else if (!incoming && event.kind == InputKind::acquired) {
        if (event.x < 1 || event.x > 65535) return false;
        if (view.capture == CaptureState::acquiring) {
            view.cursorTurnAvailable = message.value("supportsCursorTurn").toBool();
            view.rawTurnAvailable = message.value("supportsRawTurn").toBool();
            view.keyboardRevision = inputGeneration.load();
            peerDesktopLockKeys = message.value("desktopLockKeys").toBool();
            view.syncLockKeys = !view.signInDesktop && message.value("lockKeys").toBool();
            input.setPeerPort(static_cast<quint16>(event.x), message.value("desktopPositions").toBool(),
                              message.value("cursorTurnFences").toBool(), view.syncLockKeys || peerDesktopLockKeys);
        }
    }
    if (incoming) receiveOnHost(event);
    else receiveOnController(event, message.value("releaseAck").toBool());
    return true;
}

void session_detail::Context::pauseControllerInput(bool pause, bool lockKeys)
{
    std::lock_guard lock(inputSendMutex);
    if (std::exchange(inputPaused, pause) == pause) return;
    inputSendActive = !pause && view.capture == CaptureState::captured;
    view.mouseBackend = InputBackend::unknown;
    if (peerDesktopLockKeys) view.syncLockKeys = inputSendActive && lockKeys;
    if (inputSendActive) view.keyboardRevision = inputGeneration.load();
    sentKeysDown.clear();
    sentButtonsDown.clear();
    lastKeyboardInput = lastMouseInput = {};
    view.keyboardActive = view.mouseActive = false;
    input.discardDesktopInput(inputGeneration);
}

void session_detail::Context::resumeDesktopInput()
{
    if (!sourcePending) return;
    sourcePending = false;
    if (remoteCaptured) {
        beginPointerMode();
        const std::lock_guard lock(playbackMutex);
        firstInputGeneration = hostInputGeneration.load();
        input.discardDesktopInput(firstInputGeneration);
        hostInputCaptured = true;
    }
    publishSignIn();
}

void session_detail::Context::stopSendingInput()
{
    closeInput();
    view.capture = CaptureState::releasing;
    sendInputProtocol({InputKind::release});
}

void Session::setSignInInput(Playback::Route route, std::function<bool()> required)
{
    std::lock_guard lock(impl->playbackMutex);
    impl->playback.setSignInRoute(std::move(route));
    impl->signInRequired = std::move(required);
}

void Session::acquireInput(GameTurnMode turnMode)
{
    if (impl->view.state != SessionState::controlling
        || impl->reconnect || impl->view.capture != CaptureState::released) return;
    impl->view.inputMessage.clear();
    impl->view.cursor.reset();
    const auto secret = secureRandom(sizeof(InputMasterKey));
    const auto port = secret.isEmpty() ? 0 : impl->openInput(secret);
    if (!port) {
        impl->closeInput();
        impl->view.inputMessage = L"无法建立键鼠数据通道。";
        return;
    }
    impl->view.capture = CaptureState::acquiring;
    impl->sendControl({{"type", "input"}, {"kind", static_cast<int>(InputKind::acquire)},
                       {"port", port}, {"keys", session_detail::Context::hexField(secret)},
                       {"systemArrow", true}, {"cursorTurnFences", true}, {"lockKeys", true},
                       {"desktopLockKeys", true}, {"mouseBackend", true},
                       {"cursorTurn", turnMode == GameTurnMode::controllerCurve},
                       {"rawTurn", turnMode == GameTurnMode::raw}});
}

void Session::releaseInput()
{
    if (impl->view.capture != CaptureState::captured && impl->view.capture != CaptureState::acquiring)
        return;
    impl->stopSendingInput();
}

void Session::chooseMode(MouseMode mode)
{
    if (impl->view.state != SessionState::controlling || impl->reconnect) return;
    impl->requestedMode = mode;
    impl->sendInputProtocol({InputKind::chooseMode, std::to_underlying(mode)});
}

void Session::sendInput(InputEvent event, RawMouseSample raw)
{
    auto& state = *impl;
    std::lock_guard lock(state.inputSendMutex);
    if (!state.inputSendActive) return;
    // The GUI can still be processing a key from the previous desktop when input resumes.
    const bool key = event.kind == InputKind::keyDown || event.kind == InputKind::keyUp;
    if (event.kind == InputKind::lockKeys && !state.view.syncLockKeys) return;
    if ((key || event.kind == InputKind::lockKeys) && event.modeGeneration
        && event.modeGeneration != state.view.keyboardRevision) return;
    event.modeGeneration = state.inputGeneration;
    if (state.input.send(event, raw)) {
        if (event.kind == InputKind::lockKeys) return;
        auto& pressed = key ? state.sentKeysDown : state.sentButtonsDown;
        if (event.kind == InputKind::keyDown || event.kind == InputKind::buttonDown) pressed.insert(event.x);
        if (event.kind == InputKind::keyUp || event.kind == InputKind::buttonUp) pressed.erase(event.x);
        (key ? state.lastKeyboardInput : state.lastMouseInput) = Clock::now();
        return;
    }
    state.inputSendActive = false;
    QMetaObject::invokeMethod(&state, [&state, epoch = state.inputEpoch] {
        if (state.inputEpoch != epoch) return;
        state.view.inputMessage = L"键鼠数据无法发送，已释放接管。";
        state.stopSendingInput();
    }, Qt::QueuedConnection);
}
}
