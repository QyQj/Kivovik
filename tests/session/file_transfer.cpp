module;
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <windows.h>
#include <winioctl.h>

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
    std::wstring visibleFolder;
    int hitX = 0, hitY = 0;
    const auto sessionThread = std::this_thread::get_id();
    bool separateLookup = false;
    auto lookupStarted = std::make_shared<std::atomic_bool>();
    std::promise<std::wstring> releaseLookup;
    Session host(L"files-host", [](InputEvent) { return true; }, AuthorizationPolicy::explicitApproval, {},
        [&, lookupStarted, held = releaseLookup.get_future().share()](int x, int y) {
            if (x == 999) {
                *lookupStarted = true;
                return held.wait_for(5s) == std::future_status::ready ? held.get() : std::wstring{};
            }
            separateLookup = std::this_thread::get_id() != sessionThread;
            hitX = x;
            hitY = y;
            return std::exchange(visibleFolder, path("other-tab"));
        });
    const auto port = freePort();
    require(host.setListening(true, port, ListenScope::loopback), "Listen only on loopback");
    host.setAudioSharing(false);
    connectAndAuthorize(controller, host, port, true);
    require(!host.startFiles({}), "Only the controlling endpoint can request files");
    require(host.status().directFiles && controller.status().directFiles, "Negotiate direct file transfer");
    const auto local = listLocalFiles(path("local"));
    require(local.entries.size() == 2 && local.entries.front().directory && local.entries.front().name == L"资料", "Local browsing lists ordinary directories first");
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
    require(!controller.startFiles({.operation = FileOperation::upload, .remoteDirectory = path("host"),
                                    .names = {path("local/empty")}, .includeLocations = true}),
            "Only listings may request shortcut paths");
    const auto desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation).toStdWString();
    bool readable = false;
    try {
        listLocalFiles(desktop);
        readable = true;
    } catch (const std::runtime_error& error) {
        std::cout << "File TLS: desktop unavailable, checking drive fallback: " << error.what() << '\n';
    }
    const auto firstLocal = listLocalFiles({}, true, true);
    require(firstLocal.path == (readable ? desktop : std::wstring{}), "Open the local desktop or show drives");
    require(controller.startFiles({.openDesktop = true, .includeLocations = true}), "Open the host desktop with shortcuts");
    finish();
    const auto initial = controller.fileProgress().listing;
    require(initial && initial->path == firstLocal.path && initial->desktop == firstLocal.desktop,
            "Report the desktop actually opened on the host");
    require(initial->home == QStandardPaths::writableLocation(QStandardPaths::HomeLocation).toStdWString()
            && initial->downloads == firstLocal.downloads && initial->documents == firstLocal.documents
            && initial->pictures == firstLocal.pictures && initial->drives == firstLocal.drives,
            "Receive the host's standard folders and drive roots");
    const auto drive = root.absolutePath().left(3).toStdWString();
    require(std::ranges::find(initial->drives, drive) != initial->drives.end(), "Offer the test volume as a shortcut");
    require(controller.startFiles({.remoteDirectory = initial->home, .includeLocations = true}), "Use the home shortcut");
    finish();
    require(controller.fileProgress().listing->path == firstLocal.home, "Open the selected host folder");
    require(controller.startFiles({.openDesktop = true}), "Request only the desktop with the original v21 response");
    finish();
    require(controller.fileProgress().listing->path == firstLocal.path && controller.fileProgress().listing->drives.empty(),
            "The desktop option works independently of shortcut negotiation");
    require(controller.startFiles({}), "Return to the drive list after opening the desktop");
    finish();
    const auto drives = controller.fileProgress().listing;
    const auto localDrives = listLocalFiles({}, false, true);
    require(drives && drives->path.empty() && localDrives.path.empty(), "Drive lists have no transfer target");
    const auto isTestDrive = [&](const FileEntry& entry) { return entry.directory && entry.name == drive; };
    require(std::ranges::any_of(drives->entries, isTestDrive) && std::ranges::any_of(localDrives.entries, isTestDrive),
            "List the drive containing the test directory on both sides");
    require(controller.startFiles({FileOperation::list, drive}), "Open a remote drive root");
    finish();
    require(!controller.startFiles({FileOperation::upload, {}, {}, {path("local/empty")}})
            && !controller.startFiles({FileOperation::download, {}, path("download"), {drive}}),
            "A drive list is neither a transfer target nor a selectable folder");
    FileRequest upload{FileOperation::upload, path("host"), {}, {path("local/资料"), path("local/empty")}};
    upload.limitMbps = 1001;
    require(!controller.startFiles(upload), "Reject a manual file limit above 1000 Mbps");
    upload.limitMbps = 0;
    require(controller.startFiles(upload), "Start unlimited multi-file upload");
    finish();
    same("host/资料/内容.bin", data);
    same("host/empty", "old");
    same("host/empty (2)", {});
    require(root.exists("host/资料/空目录"), "Empty folder survives upload");
    require(controller.startFiles({FileOperation::list, path("host")}), "List the upload destination");
    finish();
    require(controller.fileProgress().listing && controller.fileProgress().listing->path == path("host")
            && controller.fileProgress().listing->entries.size() == 3, "List the requested remote directory");
    require(controller.startFiles({FileOperation::download, path("host"), path("download"), {L"资料", L"empty"}}), "Download selected directory");
    finish();
    same("download/资料/内容.bin", data);
    same("download/empty", "old");
    {
        require(root.mkpath("paste"), "Prepare an independent paste destination");
        const auto hostSession = host.status().clipboardSession;
        const auto controllerSession = controller.status().clipboardSession;
        require(!controller.sendClipboard(controllerSession, {.format = ClipboardFormat::files,
                    .files = {path("local/empty")}}), "Do not disclose controller paths to the host");
        require(controller.sendClipboard(controllerSession, {.format = ClipboardFormat::files}),
                "Offer a controller selection without source paths");
        std::optional<ClipboardContent> item;
        waitFor(controller, host, [&] { item = host.takeClipboard(); return item.has_value(); }, "Get file marker");
        require(item->format == ClipboardFormat::files && item->files.empty() && item->bytes.empty(),
                "A local copy does not send file content or names");
        require(host.sendClipboard(hostSession, {.format = ClipboardFormat::files,
                    .files = {path("host/资料"), path("host/empty"), path("local/empty"), path("local/资料")}}),
                "Copy files and a directory from multiple folders");
        waitFor(controller, host, [&] { item = controller.takeClipboard(); return item.has_value(); }, "Get file list");
        require(item->files == std::vector<std::wstring>{L"资料", L"empty", L"empty", L"资料"} && item->bytes.empty()
                && !root.exists("paste/资料"), "Offer only base names until paste");
        FileRequest paste{.operation = FileOperation::download, .localDirectory = path("paste"),
                          .names = item->files, .clipboardRevision = item->revision};
        require(controller.startFiles(paste) && !controller.startFiles(paste), "Paste through the single file channel");
        finish();
        same("paste/资料/内容.bin", data);
        same("paste/empty", "old");
        same("paste/empty (2)", {});
        same("paste/资料 (2)/内容.bin", data);
        require(root.exists("paste/资料/空目录"), "Preserve empty subdirectories on paste");
        require(root.mkpath("other-tab") && root.mkpath("desktop") && root.mkpath("explorer"),
                "Create synthetic shell targets");
        auto foreground = paste;
        foreground.target = FileTarget::foreground;
        foreground.localDirectory.clear();
        require(!controller.startFiles(foreground), "Never fall back to a later foreground view");
        foreground.localDirectory = path("explorer");
        require(controller.startFiles(foreground), "Paste into the selected Explorer tab");
        foreground.localDirectory = path("other-tab");
        finish();
        same("explorer/资料/内容.bin", data);
        require(!root.exists("other-tab/资料"), "Queued download keeps its original directory");
        for (bool drop : {false, true}) {
            const auto folder = drop ? "desktop" : "explorer";
            visibleFolder = path(folder);
            FileRequest direct{.operation = FileOperation::upload, .names = {path("local/资料/内容.bin")},
                               .target = drop ? FileTarget::drop : FileTarget::foreground,
                               .dropX = drop ? 200 : -1, .dropY = drop ? 300 : -1};
            require(controller.startFiles(direct), "Start a direct upload");
            finish();
            require(separateLookup && hitX == direct.dropX && hitY == direct.dropY && visibleFolder == path("other-tab")
                    && !root.exists("other-tab/内容.bin"), "Resolve once at fileOpen before switching tabs");
            same(QString(folder) + "/内容.bin", data);
        }
        require(controller.startFiles({.operation = FileOperation::upload, .names = {path("local/empty")},
                .target = FileTarget::drop, .dropX = 999, .dropY = 200}), "Start a slow Explorer lookup");
        waitFor(controller, host, [&] { return lookupStarted->load(); }, "Start resolving on a worker");
        controller.cancelFiles();
        require(controller.startFiles({.remoteDirectory = path("host")}), "Browse while the old lookup is blocked");
        finish();
        releaseLookup.set_value(path("other-tab"));
        require(controller.fileProgress().listing->path == path("host"), "Ignore an obsolete Explorer result");
        visibleFolder.clear();
        require(controller.startFiles({.operation = FileOperation::upload, .names = {path("local/empty")},
                                       .target = FileTarget::foreground}), "Request an unavailable shell target");
        finish(false);
        require(!root.exists("other-tab/empty"), "Reject an unavailable view without a second lookup");
        require(controller.startFiles(paste), "Allow a second paste of the same selection");
        finish();
        same("paste/资料 (3)/内容.bin", data);
        require(host.sendClipboard(hostSession, {ClipboardFormat::text, "new"}), "Supersede copied files");
        waitFor(controller, host, [&] { return controller.takeClipboard().has_value(); }, "Observe new clipboard");
        require(!controller.startFiles(paste), "An old file clipboard cannot be pasted");
        require(!controller.startFiles({.operation = FileOperation::upload, .names = {path("local/empty")},
                    .target = FileTarget::drop, .dropX = 65536, .dropY = 0})
                && !controller.startFiles({.operation = FileOperation::upload, .remoteDirectory = path("host"),
                    .names = {path("local/empty")}, .target = FileTarget::foreground}),
                "Reject out-of-frame drops and ambiguous destinations");
    }
    require(root.mkpath("host/unusual"), "Create an isolated directory with mixed names");
    create("host/unusual/visible", "ok");
    const auto odd = LR"(\\?\)" + QDir::toNativeSeparators(root.filePath("host/unusual/trailing.")).toStdWString();
    const auto file = CreateFileW(odd.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(file != INVALID_HANDLE_VALUE, "Create a name with a trailing dot on the test volume");
    CloseHandle(file);
    require(controller.startFiles({FileOperation::list, path("host/unusual")}), "Browse mixed names");
    finish();
    const auto mixed = controller.fileProgress().listing;
    require(mixed && mixed->entries.size() == 1 && mixed->entries.front().name == L"visible",
        "A skipped name must not hide ordinary entries");
    require(controller.startFiles({FileOperation::download, path("host"), path("download"), {L"unusual"}}),
        "Do not silently omit invalid names from recursive copies");
    finish(false);
    require(DeleteFileW(odd.c_str()) && !root.exists("download/unusual"), "Refuse the whole invalid copy");
    require(controller.startFiles({FileOperation::upload, path("missing"), {}, {path("local/empty")}}),
        "Upload to an unavailable target");
    finish(false);
    const auto rejected = controller.fileProgress();
    require(!rejected.error.empty() && rejected.error == host.fileProgress().error && rejected.retainedKnown
        && !rejected.retained, "Preserve the host's specific error and receipt when the file socket closes");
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
    require(controller.fileProgress().listing && controller.fileProgress().listing->entries.empty(), "List an empty sibling");
    const auto emoji = QString::fromUtf8("🌍");
    const auto stem = QString(246, 'a') + emoji + "xyz";
    const auto longFile = stem + ".txt";
    const auto longExtension = "z." + QString(253, 'b');
    const auto longFolder = QString(255, 'd');
    for (const auto& name : {longFile, longExtension}) {
        create("local/" + name, "new");
        create("host/" + name, "original");
    }
    require(root.mkdir("local/" + longFolder) && root.mkdir("host/" + longFolder), "Create maximum-length folders");
    require(controller.startFiles({FileOperation::upload, path("host"), {},
        {path("local/" + longFile), path("local/" + longExtension), path("local/" + longFolder)}}),
        "Transfer colliding 255-unit names");
    finish();
    same("host/" + longFile, "original");
    same("host/" + QString(246, 'a') + " (2).txt", "new");
    same("host/z (2)." + QString(249, 'b'), "new");
    require(root.exists("host/" + QString(251, 'd') + " (2)"), "Reserve the collision suffix for a folder");

    upload.names = {path("local/资料/内容.bin")};
    upload.limitMbps = 2;
    const auto beforeUpload = std::chrono::steady_clock::now();
    require(controller.startFiles(upload), "Start transfer before target collision");
    // Until fileOpen arrives the host may still report bytes from the preceding transfer.
    const auto receivingUpload = [&] { return controller.fileProgress().done > 0 && host.fileProgress().done > 0; };
    waitFor(controller, host, receivingUpload, "Receive the first chunk");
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
    waitFor(controller, host, receivingUpload, "Wait for a complete source manifest");
    QFile changed(root.filePath("local/changed.bin"));
    require(changed.open(QIODevice::Append) && changed.write("new") == 3, "Change the second source");
    changed.close();
    finish(false);
    require(!root.exists("host/changed.bin") && clean("host"), "Reject a changed source before committing it");

    require(controller.fileProgress().retainedKnown && controller.fileProgress().retained == 1
            && host.fileProgress().retained == 1, "Report the first committed item after a second source changes");
    same("host/内容 (3).bin", data);
    require(controller.startFiles(upload), "Retry the entire changed selection");
    finish();
    same("host/内容 (3).bin", data);
    same("host/内容 (4).bin", data);
    same("host/changed.bin", "oldnew");

    upload.names = {path("local/changed.bin"), path("local/资料/内容.bin")};
    require(controller.startFiles(upload), "Cancel an upload after the first commit");
    waitFor(controller, host, [&] { return host.fileProgress().retained == 1; }, "Commit one file before cancellation");
    controller.cancelFiles();
    require(!controller.startFiles(upload), "Cancellation keeps the channel until the upload receipt arrives");
    finish(false);
    require(controller.fileProgress().state == FileState::cancelled && controller.fileProgress().retainedKnown
            && controller.fileProgress().retained == 1 && clean("host"), "Cancellation includes a receiver receipt");
    same("host/changed (2).bin", "oldnew");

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
    waitFor(controller, host, [&] { return clean("host/资料"); }, "Retired upload releases its temporary file");
    require(!root.exists("host/资料/内容 (2).bin"), "Revocation discards the unfinished upload");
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
    waitFor(controller, host, [&] { return clean("download"); }, "Retired download releases its temporary file");
    require(!root.exists("download/内容 (2).bin"), "Do not leave a half file on disconnect");
    require(!controller.startFiles({}), "A disconnected controller cannot browse");
    controller.connect({"127.0.0.1", port}, host.deviceId());
    waitFor(controller, host, [&] { return controller.status().state == SessionState::controlling; },
            "Reconnect for a blocked disk read");
    const auto blocked = CreateFileW(path("host/empty").c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    require(blocked != INVALID_HANDLE_VALUE, "Open the source for an exclusive oplock");
    OVERLAPPED pending{};
    pending.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD bytes = 0;
    const bool locked = !DeviceIoControl(blocked, FSCTL_REQUEST_OPLOCK_LEVEL_1, nullptr, 0,
        nullptr, 0, &bytes, &pending) && GetLastError() == ERROR_IO_PENDING;
    if (locked) {
        require(controller.startFiles({FileOperation::download, path("host"), path("download"), {L"empty"}}),
                "Read an oplocked file");
        waitFor(controller, host, [&] { return WaitForSingleObject(pending.hEvent, 0) == WAIT_OBJECT_0; },
                "Block the file worker in Windows until the oplock is released");
        std::jthread release([blocked] {
            std::this_thread::sleep_for(1500ms);
            CloseHandle(blocked);
        });
        const auto start = std::chrono::steady_clock::now();
        host.revoke(controller.deviceId());
        require(std::chrono::steady_clock::now() - start < 800ms && host.status().state == SessionState::idle,
                "Revocation must not wait for the blocked file worker");
        waitFor(controller, host, [&] { return controller.status().state == SessionState::idle; }, "Observe revocation");
        connectAndAuthorize(controller, host, port, false);
        require(controller.startFiles({FileOperation::list, path("other")}), "Browse during old worker cleanup");
        finish();
        release.join();
        require(controller.fileProgress().listing->path == path("other"), "The retired worker cannot publish into a new task");
    } else {
        CloseHandle(blocked);
        std::cout << "File TLS: oplocks unavailable on this volume.\n";
    }
    CloseHandle(pending.hEvent);
    host.forget(controller.deviceId());
    require(host.trustedDevices().empty(), "Forget the last paired device");
    std::cout << "File TLS: revocation, reconnect and disconnect cleanup passed.\n";
}
}
