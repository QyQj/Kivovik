module;
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

module kivovik.tests;

import std;
import kivovik.session;

extern "C" void checkDesktopFiles() noexcept(false);

namespace kivovik::tests {
void checkFileDrag()
{
    checkDesktopFiles();
    QTemporaryDir scratch(QDir::current().filePath("kivovik-test-drag-XXXXXX"));
    QDir root(scratch.path());
    require(scratch.isValid() && root.mkpath("source/资料/空目录") && root.mkpath("other")
            && root.mkpath("local") && root.mkpath("host"), "Prepare file drag folders");
    const auto path = [&](const QString& name) { return root.filePath(name).toStdWString(); };
    const auto checkData = [&](const QString& name, QByteArray bytes, bool create = false) {
        QFile file(root.filePath(name));
        if (create) require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(bytes) == bytes.size(),
                            "Create file drag source");
        else require(file.open(QIODevice::ReadOnly) && file.readAll() == bytes, "Match dragged content");
    };
    const QByteArray payload(250000, 'a');
    checkData("source/资料/data.bin", payload, true);
    checkData("other/data.bin", "other", true);
    std::atomic_bool held = false;
    std::atomic_int lastX = 0;
    Session controller(L"drag-controller");
    Session host(L"drag-host", [&](InputEvent event) {
        if (event.kind == InputKind::absoluteMove) lastX = event.x;
        if (event.kind == InputKind::buttonDown) held = true;
        if (event.kind == InputKind::buttonUp) held = false;
        return true;
    }, AuthorizationPolicy::explicitApproval, {}, [&](int x, int y) {
        return x == 12345 && y == 65535 ? path("host") : std::wstring{};
    });
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen on loopback for drag tests");
    connectAndAuthorize(controller, host, port, true);
    const auto session = controller.status().clipboardSession;
    require(controller.status().fileDragAvailable && host.status().fileDragAvailable, "Negotiate two-way file drags");
    FileDrag preview{.x = 0, .y = 65535, .count = 2, .firstName = L"资料"};
    controller.previewFileDrag(session + 1, preview);
    controller.previewFileDrag(session, {.x = 0, .y = 1, .count = 1, .firstName = path("source/资料")});
    require(controller.status().fileDrag.id.empty(), "Reject stale sessions and full preview paths");
    controller.previewFileDrag(session, preview);
    waitFor(controller, host, [&] { return host.status().fileDrag.firstName == L"资料"; }, "Show a remote drag");
    const auto token = host.status().fileDrag.id;
    preview.x = 12345;
    controller.previewFileDrag(session, preview);
    waitFor(controller, host, [&] { return host.status().fileDrag.x == 12345; }, "Move the remote preview");
    require(host.status().fileDrag.id == token && host.status().fileDrag.count == 2
            && !host.fileProgress().busy() && !root.exists("host/资料"), "Hover does not transfer files");
    controller.previewFileDrag(session, {});
    waitFor(controller, host, [&] { return host.status().fileDrag.id.empty(); }, "Leave without uploading");
    require(controller.startFiles({.operation = FileOperation::upload, .names = {path("source/资料")},
                                   .target = FileTarget::drop, .dropX = 12345, .dropY = 65535}), "Drop at final point");
    const auto finish = [&] {
        waitFor(controller, host, [&] { return !controller.fileProgress().busy() && !host.fileProgress().busy(); },
                "Finish dragged file transfer");
        require(controller.fileProgress().state == FileState::complete, "Complete dragged file transfer");
    };
    finish();
    checkData("host/资料/data.bin", payload);
    const auto pull = [&] {
        controller.chooseMode(MouseMode::desktop);
        capture(controller, host);
        require(controller.pullFileDrag(session, 65535, 4100).empty(), "Do not pull without an active left gesture");
        controller.sendInput({InputKind::buttonDown, std::to_underlying(MouseButton::left)});
        waitFor(controller, host, [&] { return held.load(); }, "Press before crossing");
        lastX = 0;
        const auto id = controller.pullFileDrag(session, 65535, 4100);
        require(!id.empty(), "Start the handoff while captured");
        controller.releaseInput();
        waitFor(controller, host, [&] { return host.status().fileDrag.id == id; }, "Request the actual OLE selection");
        require(held && lastX == 65535 && !controller.fileProgress().busy(), "Hold until the host inspects the drag");
        return id;
    };
    const auto released = [&] {
        waitFor(controller, host, [&] { return !held && controller.status().capture == CaptureState::released; },
                "Complete deferred input release");
    };
    const auto empty = pull();
    host.offerFileDrag(empty, {});
    released();
    require(controller.status().fileDrag.id.empty(), "Ignore a non-file gesture");
    const auto interrupted = pull();
    controller.endFileDrag(interrupted);
    require(held && controller.status().capture == CaptureState::releasing && controller.status().fileDrag.id == interrupted,
            "A fast cancellation must wait for the host to intercept the original gesture");
    host.offerFileDrag(interrupted, {path("host/资料")});
    released();
    waitFor(controller, host, [&] { return host.status().fileDrag.id.empty(); }, "Discard a late offer after escape");
    require(controller.status().fileDrag.id.empty() && !root.exists("local/资料"), "Discard both ends after escape");
    const auto cancelled = pull();
    host.offerFileDrag(cancelled, {path("host/资料")});
    released();
    controller.endFileDrag(cancelled);
    waitFor(controller, host, [&] { return host.status().fileDrag.id.empty(); }, "Cancel the selection");
    require(!root.exists("local/资料"), "Cancel before writing a file");
    const auto id = pull();
    host.offerFileDrag(id, {path("host/资料"), path("other/data.bin"), path("source/资料/data.bin")});
    released();
    require(controller.status().fileDrag.firstName == L"资料" && controller.status().fileDrag.count == 3
            && !controller.status().clipboardRevision && !host.status().clipboardRevision, "Preview leaves clipboard alone");
    FileRequest download{.operation = FileOperation::download, .localDirectory = path("local"),
                         .target = FileTarget::drop, .dragId = cancelled};
    require(!controller.startFiles(download), "Do not reuse a cancelled selection");
    download.dragId = id;
    require(controller.startFiles(download), "Drag multiple files back to the local directory");
    finish();
    require(!controller.startFiles(download), "A drag may be consumed only once");
    require(root.exists("local/资料/空目录"), "Preserve empty subdirectories");
    checkData("local/资料/data.bin", payload);
    checkData("local/data.bin", "other");
    checkData("local/data (2).bin", payload);
    checkData("source/资料/data.bin", payload);
    checkData("host/资料/data.bin", payload);
    const auto expired = pull();
    released();
    waitFor(controller, host, [&] { return host.status().fileDrag.id.empty(); }, "Retire the expired handoff on the host");
    host.offerFileDrag(expired, {path("other/data.bin")});
    require(controller.status().fileDrag.id.empty(), "A missing offer must not keep a mouse button down");
    controller.disconnect();
}
}
