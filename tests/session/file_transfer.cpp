module;
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <windows.h>

module kivovik.tests;

import std;
import kivovik.session;

namespace kivovik::tests {
using namespace std::chrono_literals;

void checkFileTransfer()
{
    QTemporaryDir scratch(QDir::current().filePath("kivovik-test-files-XXXXXX"));
    QDir root(scratch.path());
    require(scratch.isValid() && root.mkpath("host") && root.mkpath("local/资料/空目录") && root.mkpath("download"),
            "Create isolated transfer directories");
    const auto path = [&](const QString& name) { return root.filePath(name).toStdWString(); };
    const auto create = [&](const QString& name, const QByteArray& contents) {
        QFile file(root.filePath(name));
        require(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(contents) == contents.size(), "Create source file");
    };
    const auto same = [&](const QString& name, const QByteArray& contents) {
        QFile file(root.filePath(name));
        require(file.open(QIODevice::ReadOnly) && file.readAll() == contents, "Compare received bytes without overwriting");
    };
    QByteArray data(230417, 'A');
    for (int i = 0; i < data.size(); ++i) data[i] = char(i % 251);
    create("local/资料/内容.bin", data);
    create("local/empty", {});
    create("host/empty", "old");
    Session controller(L"files-controller");
    Session host(L"files-host", [](InputEvent) { return true; }, AuthorizationPolicy::explicitApproval);
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen only on loopback");
    connectAndAuthorize(controller, host, port, true);
    require(!host.startFiles({}), "Only the controlling endpoint can request files");
    const auto local = listLocalFiles(path("local"));
    require(local.size() == 2 && local.front().directory && local.front().name == L"资料", "Local browsing lists ordinary directories first");
    auto finish = [&](bool success = true, const char* input = "") {
        waitFor(controller, host, [&] { return !controller.fileProgress().busy() && !host.fileProgress().busy(); },
                "Finish independent file TLS transfer");
        const auto report = controller.fileProgress();
        if ((report.state == FileState::complete) != success)
            std::cerr << "File transfer input: " << input << ", client: " << QString::fromStdWString(report.error).toStdString()
                      << " host: " << QString::fromStdWString(host.fileProgress().error).toStdString() << '\n';
        require((report.state == FileState::complete) == success, "Correct file transfer outcome");
    };
    require(!controller.startFiles({.operation = FileOperation::upload, .remoteDirectory = path("host"),
                                    .names = {path("local/empty")}, .openDesktop = true})
            && !controller.startFiles({.remoteDirectory = path("host"), .openDesktop = true}),
            "Only the initial empty directory listing can request the desktop");
    const auto desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation).toStdWString();
    bool readable = false;
    try {
        listLocalFiles(desktop);
        readable = true;
    } catch (const std::runtime_error& error) {
        std::cout << "File TLS: desktop unavailable, checking drive fallback: " << error.what() << '\n';
    }
    require(controller.startFiles({.openDesktop = true}), "Request the host desktop without configuring a path");
    finish();
    const auto initial = controller.fileProgress();
    require(initial.entries && initial.remoteDirectory == (readable ? desktop : std::wstring{}),
            "Report the directory actually opened on the host");
    std::cout << (readable ? "File TLS: opened the host desktop.\n" : "File TLS: opened the drive list.\n");
    require(controller.startFiles({}), "Return to the drive list after opening the desktop");
    finish();
    require(controller.fileProgress().remoteDirectory.empty(), "The drive list has no transfer target");
    const auto drives = controller.fileProgress().entries;
    const auto drive = root.absolutePath().left(3).toStdWString();
    require(drives && std::ranges::any_of(*drives, [&](const FileEntry& entry) {
        return entry.directory && entry.name == drive;
    }), "List the drive containing the test directory");
    require(controller.startFiles({FileOperation::list, drive}), "Open a remote drive root");
    finish();
    require(!controller.startFiles({FileOperation::upload, {}, {}, {path("local/empty")}})
            && !controller.startFiles({FileOperation::download, {}, path("download"), {drive}}),
            "A drive list is neither a transfer target nor a selectable folder");
    FileRequest upload{FileOperation::upload, path("host"), {}, {path("local/资料"), path("local/empty")}};
    require(controller.startFiles(upload), "Start multi-file upload");
    finish();
    same("host/资料/内容.bin", data);
    same("host/empty", "old");
    same("host/empty (2)", {});
    require(root.exists("host/资料/空目录"), "Empty folder survives upload");
    require(controller.startFiles({FileOperation::list, path("host")}), "List the upload destination");
    finish();
    require(controller.fileProgress().remoteDirectory == path("host") && controller.fileProgress().entries
            && controller.fileProgress().entries->size() == 3, "List the requested remote directory");
    require(controller.startFiles({FileOperation::download, path("host"), path("download"), {L"资料", L"empty"}}), "Download selected directory");
    finish();
    same("download/资料/内容.bin", data);
    same("download/empty", "old");
    require(CreateHardLinkW(path("host/linked.bin").c_str(), path("local/资料/内容.bin").c_str(), nullptr),
            "Create hard link inside isolated test directories");
    require(controller.startFiles({FileOperation::download, path("host"), path("download"), {L"linked.bin"}}), "Request hard link");
    finish(false);
    require(!root.exists("download/linked.bin") && QFile::remove(root.filePath("host/linked.bin")),
            "Deny hard links and remove only the test link");
    for (const auto invalid : {"../local", "资料", "C:relative", "/etc", "//server/share", "//?/C:/"}) {
        require(controller.startFiles({FileOperation::list, QString::fromUtf8(invalid).toStdWString()}), "Request non-local or relative path");
        finish(false, invalid);
    }
    for (const auto invalid : {"host/../local", "host/资料/..", "host/CON.bin", "host/资料.", "host/empty:stream", "missing"}) {
        require(controller.startFiles({FileOperation::list, path(invalid)}), "Request an invalid absolute path");
        finish(false, invalid);
    }
    const auto link = QDir::toNativeSeparators(root.filePath("host/link")).toStdWString();
    const auto target = QDir::toNativeSeparators(root.filePath("local/资料")).toStdWString();
    if (CreateSymbolicLinkW(link.c_str(), target.c_str(), SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        require(controller.startFiles({FileOperation::list, link}), "Try to list a directory link");
        finish(false);
        require(controller.startFiles({FileOperation::upload, link, {}, {path("local/empty")}}), "Try to write through the link");
        finish(false);
        require(!root.exists("local/资料/empty") && RemoveDirectoryW(link.c_str()), "Leave the linked directory untouched");
        std::cout << "File TLS: refused directory link listings and uploads.\n";
    } else {
        const auto error = GetLastError();
        require(error == ERROR_PRIVILEGE_NOT_HELD || error == ERROR_ACCESS_DENIED || error == ERROR_NOT_SUPPORTED,
                "Create a directory link in the isolated test folder");
        std::cout << "File TLS: directory link checks unavailable (Windows error " << error << ").\n";
    }
    require(root.mkdir("other"), "Create a second remote directory");
    require(controller.startFiles({FileOperation::list, path("other")}), "Open a sibling without changing permissions");
    finish();
    require(controller.fileProgress().entries && controller.fileProgress().entries->empty(), "List an empty sibling");
    upload.names = {path("local/资料/内容.bin")};
    upload.limitMbps = 2;
    const auto beforeUpload = std::chrono::steady_clock::now();
    require(controller.startFiles(upload), "Start transfer before target collision");
    waitFor(controller, host, [&] { return host.fileProgress().done > 0; }, "Receive the first chunk");
    require(controller.fileProgress().busy() && host.fileProgress().done < std::uint64_t(data.size()),
            "Expose the first chunk before the entire file is buffered");
    controller.pauseFiles(true);
    waitFor(controller, host, [&] { return host.fileProgress().state == FileState::paused; }, "Pause at both endpoints");
    create("host/内容.bin", "created during transfer");
    controller.pauseFiles(false);
    finish();
    require(std::chrono::steady_clock::now() - beforeUpload >= 800ms, "Obey the user transfer limit");
    same("host/内容.bin", "created during transfer");
    same("host/内容 (2).bin", data);

    require(controller.startFiles({FileOperation::download, path("host/资料"), path("download"), {L"内容.bin"}, 1}),
            "Download from a subdirectory");
    waitFor(controller, host, [&] { return controller.fileProgress().done > 0; }, "Read part of the download");
    controller.cancelFiles();
    finish(false);
    const auto clean = [&](const QString& directory) {
        return QDir(root.filePath(directory)).entryList({"*.part"}, QDir::Files | QDir::Hidden).isEmpty();
    };
    require(!root.exists("download/内容.bin") && clean("download"), "Cancel removes the current download only");
    require(controller.startFiles({FileOperation::download, path("host/资料"), path("download"), {L"内容.bin"}}),
            "Restart a cancelled transfer from offset zero");
    finish();
    same("download/内容.bin", data);

    create("local/changed.bin", "old");
    upload.names.push_back(path("local/changed.bin"));
    require(controller.startFiles(upload), "Queue two sources");
    waitFor(controller, host, [&] { return host.fileProgress().done > 0; }, "Wait for a complete source manifest");
    QFile changed(root.filePath("local/changed.bin"));
    require(changed.open(QIODevice::Append) && changed.write("new") == 3, "Change the second source");
    changed.close();
    finish(false);
    require(!root.exists("host/changed.bin") && clean("host"), "Reject a changed source before committing it");

    const auto batch = QStringLiteral("千项");
    require(root.mkpath("local/" + batch), "Prepare small files");
    for (int i = 0; i < 1000; ++i) create("local/" + batch + "/" + QString::number(i), QByteArray::number(i));
    require(controller.startFiles({FileOperation::upload, path("host"), {}, {path("local/" + batch)}, 1000}), "Upload 1000 files");
    finish();
    require(controller.startFiles({FileOperation::download, path("host"), path("download"), {batch.toStdWString()}, 1000}),
            "Download 1000 files");
    finish();
    for (int i = 0; i < 1000; ++i) {
        const auto relative = batch + "/" + QString::number(i);
        same("host/" + relative, QByteArray::number(i));
        same("download/" + relative, QByteArray::number(i));
    }
    std::cout << "File TLS: 1000 files each way, Unicode, collision, pause, cancel, restart and source change passed.\n";
    upload.remoteDirectory = path("host/资料");
    upload.limitMbps = 1;
    upload.names = {path("local/资料/内容.bin")};
    require(controller.startFiles(upload), "Start throttled upload");
    waitFor(controller, host, [&] { return host.fileProgress().state == FileState::running; }, "Receiving before revoke");
    controller.pauseFiles(true);
    capture(controller, host);
    require(controller.fileProgress().state == FileState::paused, "Pause file stream independently of input");
    host.revoke(controller.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; }, "Revoke control during upload");
    require(!controller.startFiles({}) && !controller.startFiles(upload), "Revocation ends file access");
    require(!root.exists("host/资料/内容 (2).bin") && clean("host/资料"), "Revocation discards the unfinished upload");
    same("host/资料/内容.bin", data);
    Session second(L"files-controller-second");
    connectAndAuthorize(second, host, port, true);
    require(second.startFiles({FileOperation::upload, path("other"), {}, {path("local/empty")}}),
            "A newly authorized controller can upload directly into another directory");
    waitFor(second, host, [&] { return !second.fileProgress().busy() && !host.fileProgress().busy(); }, "Finish the second upload");
    require(second.fileProgress().state == FileState::complete && !root.exists("host/empty (3)"),
            "Use the requested directory for each transfer");
    same("other/empty", {});
    second.disconnect();
    waitFor(second, host, [&] { return host.status().state == SessionState::idle; }, "Close the second session");
    host.forget(second.deviceId());
    require(host.trustedDevices().size() == 1, "Removing a peer retains the original pairing");
    connectAndAuthorize(controller, host, port, false);
    controller.disconnect();
    waitFor(controller, host, [&] { return host.status().state == SessionState::idle; }, "Disconnect after renewed approval");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] {
        return controller.status().state == SessionState::controlling;
    }, "Restore authorized control on paired reconnect");
    require(controller.startFiles({FileOperation::download, path("host/资料"), path("download"), {L"内容.bin"}, 1}),
            "Start a transfer before disconnecting");
    waitFor(controller, host, [&] { return controller.fileProgress().done > 0; }, "Receive before disconnect");
    host.disconnect();
    waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; }, "Discard in-flight file on disconnect");
    require(!root.exists("download/内容 (2).bin") && clean("download"), "Do not leave a half file on disconnect");
    require(!controller.startFiles({}), "A disconnected controller cannot browse");
    host.forget(controller.deviceId());
    require(host.trustedDevices().empty(), "Forget the last paired device");
    std::cout << "File TLS: revocation, reconnect and disconnect cleanup passed.\n";
}
}
