module;
#include <QBuffer>
#include <QJsonDocument>
#include <QJsonObject>

module kivovik.session;

import :state;
import :file_progress;
import kivovik.user_exchange;
import std;

extern "C" void checkDesktopFiles() noexcept(false)
{
    using namespace kivovik;
    auto channel = std::make_unique<host::UserData>();
    bool closeOnMove = true;
    session_detail::Context stream(L"desktop-files", [&](InputEvent event) {
        if (closeOnMove && event.kind == InputKind::absoluteMove) channel->closing = true;
        return true;
    }, AuthorizationPolicy::stream);
    auto* output = new QBuffer(&stream);
    if (!output->open(QIODevice::WriteOnly)) throw std::runtime_error("Open file control replies");
    stream.transport = output;
    stream.peerFileDrag = stream.view.fileDragAvailable = true;
    const QString id(32, QLatin1Char('a'));
    const QJsonObject pull{{"type", "fileDrag"}, {"id", id}, {"pull", true}, {"x", 1}, {"y", 2}};
    const auto readReply = [&] {
        const auto document = QJsonDocument::fromJson(output->data());
        if (!document.isObject()) throw std::runtime_error("Expected exactly one JSON reply");
        output->buffer().clear();
        output->seek(0);
        return document.object();
    };
    const auto expectEmpty = [&] {
        const auto reply = readReply();
        if (reply.value("type") != "fileDragOffer" || reply.value("id") != id || reply.value("count").toInt(-1) != 0)
            throw std::runtime_error("Release a file pull immediately when the tray cannot reply");
    };
    using namespace std::chrono_literals;
    stream.phase = Phase::input;
    stream.transfer.prepare({.operation = FileOperation::download}, QByteArray(16, 'a'));
    const auto& job = stream.transfer.progress;
    job->begin(4'000'000, true);
    const auto sample = [&] {
        stream.incoming = true;
        stream.lastVideoPing = Clock::now();
        if (!stream.handleControl({{"type", "ping"}, {"probe", 1}}))
            throw std::runtime_error("Host must accept a video probe");
        stream.incoming = false;
        stream.outstandingVideoPing = 1;
        if (!stream.handleControl(readReply())) throw std::runtime_error("Controller must accept the video report");
        return job->networkKbps.load();
    };
    stream.view.hostActive = true;
    stream.view.hostLimitBps = 30'000'000;
    stream.view.hostTargetBps = 4'000'000;
    stream.view.videoPacketLossPercent = 2;
    stream.view.videoRoundTrip = 120ms;
    stream.updateFiles(Clock::now());
    if (FileRequest{}.limitMbps || job->networkKbps || sample())
        throw std::runtime_error("An active low-bitrate picture or isolated loss must not cap file transfers");
    stream.videoBackoffAt = Clock::now();
    sample();
    std::this_thread::sleep_for(360ms);
    job->advance(1'000'000);
    const auto reduced = job->networkKbps.load();
    if (!reduced || reduced != job->snapshot().bytesPerSecond / 250)
        throw std::runtime_error("Apply an early congestion event once the first speed sample is available");
    stream.videoBackoffAt = Clock::now();
    const auto furtherReduced = sample();
    if (furtherReduced != reduced / 2 || sample() != furtherReduced * 2 || sample())
        throw std::runtime_error("Consume each video reduction once, then recover the original file speed");
    stream.videoBackoffAt = Clock::now() - 1500ms;
    if (sample()) throw std::runtime_error("Discard congestion that predates this transfer");
    stream.videoBackoffAt = Clock::now();
    if (!sample()) throw std::runtime_error("A new reduction still applies after recovery");
    stream.videoPaused = true;
    stream.videoBackoffAt = Clock::now();
    if (sample()) throw std::runtime_error("A paused picture does not need bandwidth protection");
    stream.videoPaused = false;
    stream.transfer.close();

    if (stream.forwardFile(nullptr, "fileDrag", {}) || stream.forwardFile(nullptr, "unknown", pull))
        throw std::runtime_error("Invalid messages are still protocol errors");
    if (!stream.forwardFile(nullptr, "fileDrag", pull)) throw std::runtime_error("Tray absence must preserve the session");
    expectEmpty();

    stream.remoteCaptured = true;
    stream.hostInputCaptured = true;
    if (!stream.playback.apply({InputKind::buttonDown, std::to_underlying(MouseButton::left)})
        || !stream.forwardFile(channel.get(), "fileDrag", pull) || !channel->closing || channel->toUser.pending())
        throw std::runtime_error("Closing the tray while applying the final move must preserve the session");
    expectEmpty();

    closeOnMove = false;
    channel->closing = false;
    const auto start = [&] {
        stream.hostInputCaptured = true;
        if (!stream.forwardFile(channel.get(), "fileDrag", pull) || stream.desktopPull != id || !output->data().isEmpty())
            throw std::runtime_error("Wait for an attached tray to resolve a file pull");
    };
    start();
    stream.cancelDesktopFiles();
    stream.cancelDesktopFiles();
    expectEmpty();

    start();
    const auto offer = [&](const QString& token) {
        host::DesktopRecord record = {};
        const auto bytes = QJsonDocument(QJsonObject{{"type", "fileDragOffer"}, {"id", token}, {"count", 0}})
                               .toJson(QJsonDocument::Compact);
        record.size = std::uint32_t(bytes.size());
        std::memcpy(record.data.data(), bytes.constData(), bytes.size());
        if (!channel->toStream.push(record)) throw std::runtime_error("Queue a tray reply");
        stream.readWorker(*channel);
    };
    offer(QString(32, QLatin1Char('b')));
    if (stream.desktopPull != id || !output->data().isEmpty()) throw std::runtime_error("Ignore stale tray results");
    offer(id);
    stream.cancelDesktopFiles();
    expectEmpty();

    const QJsonObject open{{"type", "fileOpen"}, {"id", id}};
    if (!stream.forwardFile(channel.get(), "fileOpen", open) || stream.desktopFile != id)
        throw std::runtime_error("Track a file open only after delivery to the tray");
    stream.cancelDesktopFiles();
    const auto cancelled = readReply();
    if (cancelled.value("type") != "fileCancel" || cancelled.value("id") != id)
        throw std::runtime_error("Cancel a pending file when detaching the tray");

    while (channel->toUser.push({})) {}
    stream.hostInputCaptured = true;
    if (!stream.forwardFile(channel.get(), "fileDrag", pull) || !stream.desktopPull.isEmpty())
        throw std::runtime_error("A full local queue cannot invalidate the remote file pull");
    expectEmpty();
    if (!stream.forwardFile(channel.get(), "fileOpen", open) || !stream.desktopFile.isEmpty()
        || readReply().value("type") != "fileReject")
        throw std::runtime_error("Reject a file open when the tray queue is full");
    channel->closing = true;
    if (!stream.forwardFile(channel.get(), "fileOpen", open) || !stream.desktopFile.isEmpty()
        || readReply().value("type") != "fileReject")
        throw std::runtime_error("Reject a file open without leaving a pending transfer");
}
