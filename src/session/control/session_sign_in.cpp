module;
#include <QJsonObject>

module kivovik.session;

import :state;
import std;

namespace kivovik {
void session_detail::Context::updateDesktopMessage()
{
    view.directFiles = !view.signInDesktop && peerDirectFiles;
    view.fileDragAvailable = view.directFiles && peerFileDrag;
    if (view.signInDesktop) {
        view.message = incoming ? L"正在共享 Windows 登录画面，对端可控制键鼠。" : L"已连接。";
        return;
    }
    view.message = incoming ? L"正在共享主显示器，对端可控制键鼠并传输文件。" : L"已连接。";
    if (peerClipboard) view.message += L" 正在同步剪贴板文字和图片。";
}

void session_detail::Context::publishSignIn()
{
    if (!peerDesktopUpdates || !desktopStarted) return;
    sendControl({{"type", "desktopStatus"}, {"signIn", view.signInDesktop},
                 {"keepDesktopInput", keepDesktopInput}, {"pauseInput", sourcePending},
                 {"error", QString::fromStdWString(view.signInError)}});
}

void session_detail::Context::pauseDesktopSharing()
{
    receivedClipboard.reset();
    sendingClipboard.reset();
    clipboardSources.clear();
    clearFileDrag();
    // Keep consuming an already started item to preserve the ordered stream, even across an unlock.
    ignoreClipboardItem = true;
    if (transfer.busy()) {
        transfer.cancel();
        sendControl({{"type", "fileCancel"}, {"id", hexField(transfer.id)}});
    }
}

void session_detail::Context::updateSignIn()
{
    const bool required = signInRequired();
    if (view.signInDesktop == required) return;
    // A new source can receive input only after an independent frame is queued.
    if (peerDesktopUpdates) hostInputCaptured = false;
    view.signInDesktop = required;
    updateDesktopMessage();
    view.signInError.clear();
    lastCursorHandle = std::numeric_limits<std::uintptr_t>::max();
    if (required) {
        if (videoSender && !view.videoEncrypted) {
            videoSender->setEncrypted(true);
            view.videoEncrypted = true;
        }
        pauseDesktopSharing();
        stopAudio(false);
    }
    if (view.audioSupported && view.audioSharing)
        sendControl({{"type", "audioPermission"}, {"allowed", !required}});
    if (remoteCaptured && !sourcePending) {
        const auto pointer = required ? std::nullopt : desktopPointer();
        publishMode(required ? MouseMode::desktop : mouseModeForPointer(requestedMode, pointer, MouseMode::desktop), pointer);
    }
    publishSignIn();
}

void Session::reportSignInError(std::string_view error)
{
    if (impl->view.state != SessionState::hosting || !impl->view.signInDesktop) return;
    auto message = QString::fromUtf8(error.data(), error.size()).left(256).toStdWString();
    if (impl->view.signInError == message) return;
    impl->view.signInError = std::move(message);
    impl->publishSignIn();
}
}
