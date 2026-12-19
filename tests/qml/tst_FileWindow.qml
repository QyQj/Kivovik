import QtQuick
import QtQuick.Controls
import QtTest

Item {
    id: root
    width: 960
    height: 600

    QtObject {
        id: model
        property string localPath: "C:/example"
        property string remotePath: ""
        property var local: [{name: "本地.txt", folder: false, size: "2 B"}]
        readonly property var remote: !remotePath ? [{name: "D:/", folder: true, size: ""}]
            : [{name: "远端.txt", folder: false, size: "4 B"}, {name: "资料", folder: true, size: ""}]
        property string requestedPath: ""
        property bool busy: false
        property int limitMbps: 8
        property var task: ({})
        property string error: ""
        property var sent: []
        signal externalFiles(var paths)
        signal uploaded()
        function listLocal(path) {}
        function listRemote(path) {
            requestedPath = path
            busy = path !== remotePath
        }
        function reset() { task = ({}); remotePath = ""; requestedPath = ""; sent = [] }
        function observeDrop(window, item) {}
        function transfer(upload, names, limit, external) { sent = [upload, names[0], limit, external] }
    }
    QtObject {
        id: bridge
        property QtObject files: model
        property string peerName: "loopback"
        property bool controlling: true
    }
    TestCase {
        name: "FileWindow"
        when: windowShown
        property var panel
        function init() {
            model.reset()
            model.busy = false
            model.remotePath = "D:/已重定向/桌面"
            bridge.controlling = true
            const comp = Qt.createComponent(Qt.resolvedUrl("../../qml/remote/FileWindow.qml"))
            verify(comp.status === Component.Ready, comp.errorString())
            panel = comp.createObject(null, { bridge: bridge })
            verify(!!panel, "Component exists")
            panel.show()
            tryCompare(panel, "visible", true)
            tryCompare(panel, "firstFramePending", false)
            comp.destroy()
        }
        function cleanup() { if (panel) panel.destroy() }
        function test_retryNotice() {
            const notice = findChild(panel, "retainedNotice")
            verify(notice)
            model.task = { name: "文件", retry: true, retained: 2 }
            tryCompare(notice, "visible", true)
            verify(notice.text.includes("已保留 2 项") && notice.text.includes("全部内容"))
            model.task = { name: "文件", retry: true, retained: -1 }
            verify(notice.text.includes("可能已保留"))
            model.task = { name: "文件", running: true }
            tryCompare(notice, "visible", false)
        }
        function test_externalDropRequiresApproval() {
            const dialog = findChild(panel, "confirmUpload")
            verify(!!dialog, "Object exists")
            model.externalFiles(["C:/example/文件.bin"])
            tryCompare(dialog, "opened", true)
            compare(model.sent.length, 0)
            mouseClick(findChild(dialog, "confirmFiles"))
            tryCompare(model, "sent", [true, "C:/example/文件.bin", 8, true])
        }
        function test_longDestinationAndMultipleFiles() {
            panel.height = panel.minimumHeight
            panel.width = panel.minimumWidth
            tryCompare(panel, "height", panel.minimumHeight)
            tryCompare(panel, "width", panel.minimumWidth)
            model.remotePath = "D:/" + "部门资料归档目录/".repeat(48) + "资料"
            const dialog = findChild(panel, "confirmUpload")
            const paths = Array.from({length: 12}, (_, index) => "C:/example/" + index + ".txt")
            model.externalFiles(paths)
            tryCompare(dialog, "opened", true)
            verify(dialog.y >= 0 && dialog.y + dialog.height <= panel.height, "Keep confirmation within the file window")
            for (const child of dialog.contentItem.children)
                verify(child.y + child.height <= dialog.contentItem.height, "Keep the paths above the confirmation buttons")
            const destination = findChild(dialog, "sharedPathView")
            verify(!!destination, "Upload destination")
            verify(destination.text.includes(model.remotePath))
            verify(destination.contentHeight > destination.height)
            mouseWheel(destination.contentItem, 40, 20, 0, -240)
            tryVerify(() => destination.contentItem.contentY > 0)
            mouseClick(findChild(dialog, "confirmFiles"))
            tryCompare(model, "sent", [true, paths[0], 8, true])
            tryCompare(panel, "incoming", [])
            model.externalFiles(paths)
            tryCompare(dialog, "opened", true)
            compare(destination.contentItem.contentY, 0, "A new upload shows the device before the rest of the path")
            dialog.reject()
        }
        function test_disconnectDiscardsPendingUpload() {
            const dialog = findChild(panel, "confirmUpload")
            model.externalFiles(["C:/example/文件.bin"])
            tryCompare(dialog, "opened", true)
            bridge.controlling = false
            tryCompare(panel, "visible", false)
            compare(model.remotePath, "")
            verify(!panel.canUpload && !panel.canDownload)
            tryCompare(dialog, "visible", false)
            compare(panel.incoming.length, 0)
            compare(model.sent.length, 0)
        }
        function test_busyAndDismissedDrop() {
            const dialog = findChild(panel, "confirmUpload")
            model.busy = true
            model.externalFiles(["C:/example/busy.bin"])
            compare(panel.incoming.length, 0)
            model.busy = false
            model.externalFiles(["C:/example/a.bin", "C:/example/另一个目录"])
            tryCompare(dialog, "opened", true)
            model.externalFiles(["C:/example/replacement.bin"])
            compare(panel.incoming, ["C:/example/a.bin", "C:/example/另一个目录"])
            dialog.reject()
            tryCompare(panel, "incoming", [])
            compare(model.sent.length, 0)
        }
        function test_desktopToDrivesAndReopen() {
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane")
            const drives = findChild(pane, "chooseDirectory")
            verify(!!drives, "Drive picker")
            compare(drives.text, "此电脑")
            compare(pane.path, "D:/已重定向/桌面")
            verify(panel.canUpload && panel.canDownload)
            mouseClick(drives)
            tryCompare(model, "requestedPath", "")
            model.remotePath = ""
            model.busy = false
            verify(!drives.enabled && !panel.canUpload && !panel.canDownload)
            model.remotePath = "D:/资料"
            panel.close()
            tryCompare(panel, "visible", false)
            panel.show()
            tryCompare(model, "requestedPath", "D:/资料")
        }
        function test_driveListAndParentNavigation() {
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane")
            const up = findChild(pane, "parentDirectory")
            verify(!!up, "Parent button")
            model.remotePath = "D:/资料/照片"
            mouseClick(up)
            tryCompare(model, "requestedPath", "D:/资料")
            model.remotePath = model.requestedPath
            model.busy = false
            mouseClick(up)
            tryCompare(model, "requestedPath", "D:/")
            model.remotePath = model.requestedPath
            model.busy = false
            mouseClick(up)
            tryCompare(model, "requestedPath", "")
            model.remotePath = ""
            model.busy = false
            verify(!up.enabled && !panel.canUpload && !panel.canDownload)
            model.externalFiles(["C:/example/文件.bin"])
            compare(panel.incoming.length, 0)
            tryVerify(() => !!findChild(pane, "remoteRow0"))
            const drive = findChild(pane, "remoteRow0")
            verify(!!drive, "Remote drive row")
            mouseDoubleClickSequence(drive, 100, 20)
            tryCompare(model, "requestedPath", "D:/")
            compare(pane.selection.length, 0)
            model.remotePath = model.requestedPath
            model.busy = false
            verify(panel.canUpload && panel.canDownload)
        }
        function dragBetween(source, target) {
            tryVerify(() => !!findChild(panel.contentItem, source))
            const item = findChild(panel.contentItem, source)
            const pane = findChild(panel.contentItem, target)
            verify(!!item, "Object exists")
            verify(!!pane, "Object exists")
            const pos = pane.mapToItem(item, pane.width / 2, pane.height / 2)
            mouseDrag(item, 90, 20, pos.x - 90, pos.y - 20)
        }
        function test_doubleClickFolder() {
            failOnWarning(/verticalOffset|StyleImage/)
            tryVerify(() => !!findChild(panel.contentItem, "remoteRow1"))
            const row = findChild(panel.contentItem, "remoteRow1")
            mouseDoubleClickSequence(row, 140, 20)
            tryCompare(model, "requestedPath", "D:/已重定向/桌面/资料")
            compare(panel.canUpload, false)
            compare(panel.canDownload, false)
            model.busy = false
        }
        function test_upload() {
            dragBetween("localRow0", "remotePane")
            tryCompare(model, "sent", [true, "本地.txt", 8, false])
        }
        function test_download() {
            dragBetween("remoteRow0", "localPane")
            tryCompare(model, "sent", [false, "远端.txt", 8, false])
        }
    }
}
