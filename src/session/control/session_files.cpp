module;
#include <QHostAddress>
#include <QJsonObject>
#include <QSslSocket>
#include <QThreadPool>

module kivovik.session;

import :state;
import :identity;
import :file_channel;
import :file_progress;
import :file_stream;
import :file_listing;
import :listener;
import kivovik.shell_folder;
import std;

namespace kivovik {
namespace {
bool validDrop(FileTarget target, int x, int y, bool dragDownload)
{
    if (dragDownload) return target == FileTarget::drop && x == -1 && y == -1;
    if (target == FileTarget::drop) return x >= 0 && x <= 65535 && y >= 0 && y <= 65535;
    return (target == FileTarget::directory || target == FileTarget::foreground) && x == -1 && y == -1;
}
}
FileListing listLocalFiles(const std::wstring& directory, bool openDesktop, bool includeLocations)
{
    const files::Progress progress(FileOperation::list);
    return files::browse(QString::fromStdWString(directory), openDesktop, includeLocations, progress);
}

bool Session::startFiles(FileRequest request)
{
    auto& s = *impl;
    const bool dragDownload = !request.dragId.empty();
    if (dragDownload) {
        const auto& drag = s.view.fileDrag;
        if (!s.view.fileDragAvailable || request.operation != FileOperation::download
            || request.clipboardRevision || request.localDirectory.empty() || drag.id != request.dragId
            || drag.x >= 0 || !drag.count || s.awaitingDrag) return false;
        request.names = {drag.firstName};
        request.dragCount = drag.count;
    }
    if (s.view.state != SessionState::controlling || s.view.signInDesktop || s.reconnect || s.transfer.busy()
        || request.operation > FileOperation::download || request.limitMbps < 1 || request.limitMbps > 1000
        || ((request.openDesktop || request.includeLocations) && request.operation != FileOperation::list)
        || (request.openDesktop && !request.remoteDirectory.empty())
        || request.names.size() > 50000 || !validDrop(request.target, request.dropX, request.dropY, dragDownload)
        || (request.operation != FileOperation::list && request.names.empty())) return false;
    const bool direct = request.target != FileTarget::directory || request.clipboardRevision;
    if (direct) {
        if (!s.view.directFiles || !s.view.clipboardSession || s.view.recovery != RecoveryStage::none
            || !request.remoteDirectory.empty() || request.operation == FileOperation::list) return false;
        if (request.operation == FileOperation::download && !dragDownload) {
            if (!request.clipboardRevision || request.clipboardRevision != s.view.clipboardRevision
                || request.target == FileTarget::drop) return false;
            if (request.target == FileTarget::foreground && request.localDirectory.empty()) return false;
        } else if (request.clipboardRevision) return false;
    } else if (request.operation != FileOperation::list && request.remoteDirectory.empty()) return false;
    const auto id = secureRandom(16);
    if (id.isEmpty()) return false;
    if (dragDownload) s.clearFileDrag();
    s.transfer.prepare(std::move(request), id);
    const auto& task = s.transfer.request;
    QJsonObject message{{"type", "fileOpen"}, {"id", s.hexField(id)}, {"op", int(task.operation)},
                        {"limit", int(task.limitMbps)}, {"desktop", task.openDesktop},
                        {"receipt", task.operation == FileOperation::upload}};
    if (task.includeLocations) message.insert("locations", true);
    if (direct) {
        message.insert("target", int(task.target));
        message.insert("x", task.dropX);
        message.insert("y", task.dropY);
        message.insert("selection", qint64(task.clipboardRevision));
        if (dragDownload) message.insert("drag", QString::fromStdString(task.dragId));
    }
    s.sendControl(std::move(message));
    return true;
}

void Session::pauseFiles(bool paused)
{
    auto& s = *impl;
    if (!s.transfer.busy() || s.transfer.progress->cancelled || s.view.state != SessionState::controlling) return;
    s.transfer.progress->paused = paused;
    s.sendControl({{"type", "filePause"}, {"id", s.hexField(s.transfer.id)}, {"paused", paused}});
}

void Session::cancelFiles()
{
    auto& s = *impl;
    if (!s.transfer.busy() || s.transfer.progress->cancelled) return;
    s.transfer.cancel();
    s.sendControl({{"type", "fileCancel"}, {"id", s.hexField(s.transfer.id)}});
}

FileProgress Session::fileProgress() const
{
    return impl->transfer.progress ? impl->transfer.progress->snapshot() : FileProgress{};
}

bool session_detail::Context::fileControl(const QString& type, const QJsonObject& message)
{
    const auto id = decodeHex(message, "id", 16);
    if (id.isEmpty()) return false;
    if (type == "fileDrag" || type == "fileDragOffer") return dragControl(type, message);
    if (type == "fileOpen" && incoming) {
        const int op = message.value("op").toInt(-1);
        const int limit = message.value("limit").toInt(-1);
        if (op < 0 || op > int(FileOperation::download) || limit < 1 || limit > 1000) return false;
        const auto operation = FileOperation(op);
        if (view.signInDesktop) {
            sendControl({{"type", "fileReject"}, {"id", hexField(id)}, {"reason", "请先完成 Windows 登录。"}});
            return true;
        }
        if (transfer.busy()) {
            sendControl({{"type", "fileReject"}, {"id", hexField(id)}});
            return true;
        }
        // Publish the completed task's receipt before a new id takes its place.
        if (transfer.progress && !transfer.reported) {
            transfer.nextSample = {};
            updateFiles(Clock::now());
            if (!transport) return true;
        }
        const bool desktop = operation == FileOperation::list && message.value("desktop").toBool();
        const bool locations = operation == FileOperation::list && message.value("locations").toBool();
        FileRequest request{.operation = operation, .limitMbps = unsigned(limit), .openDesktop = desktop,
                            .includeLocations = locations};
        if (message.contains("target")) {
            const auto target = FileTarget(message.value("target").toInt(-1));
            const auto x = message.value("x").toInt(-2), y = message.value("y").toInt(-2);
            const auto revision = message.value("selection").toInteger(-1);
            const bool dragDownload = message.contains("drag");
            if (!view.directFiles || !view.clipboardSession || !validDrop(target, x, y, dragDownload)
                || operation == FileOperation::list || revision < 0) return false;
            const auto reject = [&](const char* reason) {
                sendControl({{"type", "fileReject"}, {"id", hexField(id)}, {"reason", reason}, {"retained", 0}});
                return true;
            };
            if (view.recovery != RecoveryStage::none) return reject("正在恢复远控连接。");
            if (dragDownload) {
                if (!view.fileDragAvailable || operation != FileOperation::download || revision
                    || decodeHex(message, "drag", 16).isEmpty()) return false;
                if (dragSources.empty() || message.value("drag").toString().toStdString() != view.fileDrag.id)
                    return reject("拖动已结束，请重新拖动文件。");
                request.names = std::move(dragSources);
                request.dragId = view.fileDrag.id;
                request.target = target;
                clearFileDrag();
            } else if (operation == FileOperation::upload) {
                if (target == FileTarget::directory || revision) return false;
                request.target = target;
                request.dropX = x;
                request.dropY = y;
            } else {
                if (target == FileTarget::drop || !revision) return false;
                if (clipboardSources.empty() || std::uint64_t(revision) != view.clipboardRevision)
                    return reject("剪贴板已更新，请重新复制文件。");
                request.names = clipboardSources;
                request.clipboardRevision = revision;
            }
        }
        transfer.prepare(std::move(request), id);
        transfer.uploadReceipt = operation == FileOperation::upload && message.value("receipt").toBool();
        const auto& task = transfer.request;
        if (operation == FileOperation::upload && task.target != FileTarget::directory) {
            // Pin the visible child at fileOpen. Only the worker enters Explorer's COM apartment.
            const auto shell = uploadDirectory ? 0 : files::shellView(task.dropX, task.dropY);
            std::packaged_task<std::wstring()> lookup([resolve = uploadDirectory, shell, x = task.dropX, y = task.dropY] {
                return resolve ? resolve(x, y) : files::shellDirectory(shell);
            });
            transfer.destination = lookup.get_future();
            QThreadPool::globalInstance()->start(std::move(lookup));
        } else openFilePort();
        return true;
    }
    if (transfer.id != id) return true;
    if (type == "fileReject" && !incoming) {
        const int retained = message.value("retained").toInt(-1);
        if (retained > int(files::maxEntries)) return false;
        transfer.reject(message.value("reason").toString("对端正在处理其他文件任务。").left(256).toStdWString(), retained);
        return true;
    }
    if (!transfer.busy() || transfer.progress->cancelled) return true;
    if (type == "fileCancel") transfer.cancel();
    else if (type == "filePause" && incoming) transfer.progress->paused = message.value("paused").toBool();
    else if (type == "filePort" && !incoming && transfer.token.isEmpty()) {
        const auto port = message.value("port").toInt();
        transfer.token = decodeHex(message, "token", 32);
        if (port < 1 || port > 65535 || transfer.token.isEmpty()) return false;
        // Older v21 hosts only return entries for the requested path.
        transfer.request.openDesktop = transfer.request.openDesktop && message.value("desktop").toBool();
        transfer.request.includeLocations = transfer.request.includeLocations && message.value("locations").toBool();
        transfer.uploadReceipt = transfer.request.operation == FileOperation::upload && message.value("receipt").toBool();
        transfer.run(tls, peerAddress(), peerCertificate(), quint16(port));
    } else return false;
    return true;
}

void session_detail::Context::openFilePort()
{
    transfer.token = secureRandom(32);
    transfer.listener.acceptConnection = [this](Listener::AdoptSocket adopt) {
        transfer.listener.close();
        transfer.run(tls, peerAddress(), peerCertificate(), 0, std::move(adopt));
    };
    if (transfer.token.isEmpty() || !transfer.listener.listen(localAddress(), 0)) {
        transfer.progress->finish(FileState::failed, L"无法建立文件监听。");
        return;
    }
    sendControl({{"type", "filePort"}, {"id", hexField(transfer.id)}, {"port", transfer.listener.serverPort()},
                 {"token", hexField(transfer.token)}, {"desktop", transfer.request.openDesktop},
                 {"locations", transfer.request.includeLocations}, {"receipt", transfer.uploadReceipt}});
}

void session_detail::Context::updateFiles(Clock::time_point now)
{
    using namespace std::chrono_literals;
    if (dragDeadline != Clock::time_point{} && now >= dragDeadline) {
        if (incoming) clearFileDrag();
        else endControllerDrag();
        if (!transport) return;
    }
    if (!transfer.progress || transfer.reported) return;
    if (transfer.destination.valid() && now < transfer.deadline) {
        if (transfer.destination.wait_for(0s) != std::future_status::ready) return;
        try {
            transfer.request.remoteDirectory = transfer.destination.get();
        } catch (const std::exception& error) {
            transfer.progress->finish(FileState::failed, QString::fromUtf8(error.what()).toStdWString());
        }
        if (!transport || !incoming || !view.directFiles || view.recovery != RecoveryStage::none)
            transfer.cancel();
        else if (transfer.request.remoteDirectory.empty())
            transfer.progress->finish(FileState::failed, L"请将文件粘贴或拖到被控端桌面或资源管理器目录。");
        else {
            openFilePort();
            return;
        }
    }
    if (now < transfer.nextSample) return;
    transfer.nextSample = now + 250ms;
    if (transfer.deadline != Clock::time_point{} && now >= transfer.deadline) {
        transfer.listener.close();
        transfer.destination = {};
        transfer.progress->finish(FileState::failed, L"文件连接超时。");
    }
    const auto status = transfer.progress->snapshot();
    if (!status.busy()) {
        transfer.reported = true;
        if (incoming && (status.state == FileState::failed || (transfer.uploadReceipt && status.state == FileState::cancelled))) {
            QJsonObject rejection{{"type", "fileReject"}, {"id", hexField(transfer.id)},
                                  {"reason", QString::fromStdWString(status.error).left(256)}};
            if (transfer.uploadReceipt) rejection.insert("retained", int(status.retained));
            sendControl(std::move(rejection));
        }
        return;
    }
    auto& budget = transfer.progress->networkKbps;
    const bool networkBusy = (view.videoPacketLossPercent && *view.videoPacketLossPercent > 1)
        || (view.videoRoundTrip && *view.videoRoundTrip > 90ms)
        || (incoming && (hostSample.value("queueDelayUs").toInteger() > 25'000
                        || hostSample.value("pendingSendMs").toDouble() > 25))
        || (!incoming && view.hostActive && view.hostTargetBps < view.hostLimitBps * 0.75);
    if (networkBusy) budget = std::max(256u, budget.load() / 2);
    else if (!videoPaused && (incoming ? hostSample.value("sentWireBps").toInteger() > 0 : view.hostActive)) {
        const auto reserve = incoming
            ? std::max(0.0, hostSample.value("sustainablePacingBps").toDouble() - hostSample.value("sentWireBps").toDouble())
            : std::max(0.0, double(view.hostTargetBps) - double(view.receivedVideoBitsPerSecond.value_or(0)));
        budget = std::min(budget.load() + 512, std::clamp(unsigned(reserve / 4000), 512u, 16000u));
    } else budget = std::min(1'000'000u, budget.load() + 4000);
}
}
