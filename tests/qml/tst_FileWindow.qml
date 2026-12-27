import QtQuick
import QtQuick.Controls
import QtTest

Item {
    id: root
    width: 960
    height: 600

    QtObject {
        id: model
        readonly property var localLocations: ({
            desktop: "C:/本机桌面", home: "C:/Users/Me", downloads: "E:/本机下载",
            documents: "C:/文档", pictures: "C:/图片", drives: ["C:/", "E:/"]
        })
        readonly property var hostFolders: ({
            desktop: "D:/已重定向/桌面", home: "D:/Users/Host", downloads: "D:/接收",
            documents: "D:/资料", pictures: "D:/照片", drives: ["D:/", "F:/"]
        })
        property var remoteLocations: hostFolders
        property string localPath: "C:/example"
        property string remotePath: ""
        readonly property var local: localPath ? [{name: "本地.txt", folder: false, size: "2 B"}]
                                               : [{name: "C:/", folder: true, size: ""}]
        readonly property var remote: !remotePath ? [{name: "D:/", folder: true, size: ""}]
            : [{name: "远端.txt", folder: false, size: "4 B"}, {name: "资料", folder: true, size: ""}]
        property string requestedPath: ""
        property bool refuseNavigation: false
        function localName(url) { return url.toString().startsWith("file:///") ? url.toString().slice(8) : "" }
        property bool busy: false
        property int limitMbps: 0
        property var task: ({})
        property string error: ""
        property var sent: []
        signal externalFiles(var paths)
        signal uploaded()
        function listLocal(path) { localPath = path }
        function listRemote(path) {
            requestedPath = path
            busy = !refuseNavigation && path !== remotePath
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
            model.limitMbps = 0
            model.refuseNavigation = false
            model.remoteLocations = model.hostFolders
            model.localPath = "C:/example"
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
        function test_transferLimit() {
            const limit = findChild(panel.contentItem, "limit")
            verify(!!limit, "Object exists")
            compare(limit.displayText, qsTr("不限速"))
            compare(model.limitMbps, 0)
            mouseClick(limit.up.indicator)
            tryCompare(model, "limitMbps", 1)
            model.busy = true
            tryCompare(limit, "enabled", false)
            model.busy = false
            tryCompare(limit, "enabled", true)
            dragBetween("localRow0", "remotePane")
            tryCompare(model, "sent", [true, "本地.txt", 1, false])
            mouseClick(limit.down.indicator)
            tryCompare(model, "limitMbps", 0)
            tryCompare(limit, "displayText", qsTr("不限速"))
        }
        function test_editTransferLimit() {
            const limit = findChild(panel.contentItem, "limit")
            verify(!!limit, "Object exists")
            panel.requestActivate()
            tryCompare(panel, "active", true)
            mouseClick(limit.contentItem)
            tryCompare(limit.contentItem, "selectedText", qsTr("不限速"))
            for (const mbps of [1000, 0]) {
                limit.contentItem.forceActiveFocus()
                limit.contentItem.text = String(mbps)
                keyClick(Qt.Key_Return)
                tryCompare(model, "limitMbps", mbps)
            }
            tryCompare(limit, "displayText", qsTr("不限速"))
        }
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
        function test_dropUrlFiltering() {
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Object exists")
            const web = "https://example.invalid/document"
            verify(!pane.acceptUrls([web]))
            compare(panel.incoming, [])
            verify(pane.acceptUrls([web, "file:///C:/docs/file.txt"]))
            compare(panel.incoming, ["C:/docs/file.txt"])
            verify(!pane.acceptUrls(["file:///C:/docs/other.txt"]))
            compare(model.sent.length, 0)
        }
        function test_externalDropRequiresApproval() {
            const dialog = findChild(panel, "confirmUpload")
            verify(!!dialog, "Object exists")
            model.externalFiles(["C:/example/文件.bin"])
            tryCompare(dialog, "opened", true)
            compare(model.sent.length, 0)
            mouseClick(findChild(dialog, "confirmFiles"))
            tryCompare(model, "sent", [true, "C:/example/文件.bin", 0, true])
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
            tryCompare(model, "sent", [true, paths[0], 0, true])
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
        function selectLocation(pane, key, arrow = false) {
            const box = findChild(pane, "pathSelector")
            verify(!!box && box.enabled, "Location selector")
            mouseClick(box, arrow ? box.width - 15 : 40, box.height / 2)
            tryCompare(box.popup, "opened", true)
            const item = findChild(box.popup.contentItem, "location-" + key)
            verify(!!item, "Location " + key)
            mouseClick(item)
            tryCompare(box.popup, "visible", false)
        }
        function test_rejectedNavigation() {
            const remote = findChild(panel.contentItem, "remotePane")
            verify(!!remote, "Object exists")
            model.refuseNavigation = true
            selectLocation(remote, "downloads")
            tryCompare(model, "requestedPath", model.hostFolders.downloads)
            const box = findChild(remote, "pathSelector")
            verify(!!box, "Object exists")
            tryCompare(box, "currentValue", model.remotePath)
        }
        function test_shortcutsUseTheirOwnPane() {
            const local = findChild(panel.contentItem, "localPane")
            const remote = findChild(panel.contentItem, "remotePane")
            verify(!!local && !!remote, "Both file panes exist")
            for (const name of ["home", "desktop", "downloads"]) {
                selectLocation(local, name)
                tryCompare(model, "localPath", model.localLocations[name])
                selectLocation(remote, name, true)
                tryCompare(model, "requestedPath", model.remoteLocations[name])
                compare(model.localPath, model.localLocations[name])
                model.remotePath = model.requestedPath
                model.busy = false
            }
            model.busy = true
            verify(!findChild(local, "pathSelector").enabled && !findChild(remote, "pathSelector").enabled)
        }
        function test_localRootAndDrives() {
            const pane = findChild(panel.contentItem, "localPane")
            verify(!!pane, "Local pane exists")
            selectLocation(pane, "E")
            tryCompare(model, "localPath", "E:/")
            mouseClick(findChild(pane, "parentDirectory"))
            tryCompare(model, "localPath", "")
            verify(!panel.canDownload && !findChild(pane, "parentDirectory").enabled)
            panel.refresh()
            compare(model.localPath, "")
            tryVerify(() => !!findChild(pane, "localRow0"))
            mouseDoubleClickSequence(findChild(pane, "localRow0"), 100, 20)
            tryCompare(model, "localPath", "C:/")
            compare(pane.selection.length, 0)
            verify(panel.canDownload)
        }
        function test_locationsFollowHostListing() {
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane exists")
            const box = findChild(pane, "pathSelector")
            verify(!!box, "Host path")
            model.remoteLocations = {}
            tryCompare(box, "count", 1)
            model.remoteLocations = { drives: ["F:/"] }
            tryCompare(box, "count", 2)
            compare(box.valueAt(1), "F:/")
            model.remoteLocations = model.hostFolders
            tryCompare(box, "count", 8)
            selectLocation(pane, "downloads")
            tryCompare(model, "requestedPath", "D:/接收")
        }
        function test_scrollToLastDrive() {
            panel.height = panel.minimumHeight
            tryCompare(panel, "height", panel.minimumHeight)
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane")
            const box = findChild(pane, "pathSelector")
            verify(!!box, "Path selector")
            model.remoteLocations = { drives: Array.from("ABCDEFGHIJKLMNOPQRSTUVWXYZ", drive => drive + ":/") }
            tryCompare(box, "count", 27)
            mouseClick(box)
            tryCompare(box.popup, "opened", true)
            const list = box.popup.contentItem
            verify(list.contentHeight > list.height)
            verify(list.mapToItem(box, 0, 0).y >= box.height, "Drop below the current path")
            mouseWheel(list, 60, 30, 0, -3600)
            tryVerify(() => list.atYEnd)
            tryCompare(list, "moving", false)
            const drive = findChild(list, "location-Z")
            verify(!!drive, "Last fixed disk")
            mouseClick(drive)
            tryCompare(model, "requestedPath", "Z:/")
        }
        function test_shortcutsInNarrowWindow() {
            panel.width = panel.minimumWidth
            panel.height = panel.minimumHeight
            tryCompare(panel, "width", panel.minimumWidth)
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane exists")
            const box = findChild(pane, "pathSelector")
            verify(!!box, "Remote path")
            model.remotePath = "D:/" + "多级目录/".repeat(40) + "月报"
            tryCompare(box, "displayText", "D:\\" + "多级目录\\".repeat(40) + "月报")
            verify(box.mapToItem(pane, box.width, 0).x <= pane.width)
            selectLocation(pane, "pictures", true)
            tryCompare(model, "requestedPath", model.remoteLocations.pictures)
            compare(box.path, model.remotePath, "Only change the displayed path after a successful listing")
            model.busy = false
            compare(box.currentIndex, -1, "Do not keep a failed destination selected")
        }
        function test_desktopToDrivesAndReopen() {
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!pane, "Remote pane")
            const box = findChild(pane, "pathSelector")
            verify(!!box, "Remote path")
            compare(box.displayText, "D:\\已重定向\\桌面")
            compare(pane.path, "D:/已重定向/桌面")
            verify(panel.canUpload && panel.canDownload)
            selectLocation(pane, "computer")
            tryCompare(model, "requestedPath", "")
            model.remotePath = ""
            model.busy = false
            compare(box.displayText, "此电脑")
            verify(box.enabled && !panel.canUpload && !panel.canDownload)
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
        function test_folderEnter_data() {
            return [{tag: "return", key: Qt.Key_Return}, {tag: "keypad", key: Qt.Key_Enter}]
        }
        function test_folderEnter(data) {
            panel.requestActivate()
            tryCompare(panel, "active", true)
            tryVerify(() => !!findChild(panel.contentItem, "remoteRow1"))
            const row = findChild(panel.contentItem, "remoteRow1")
            verify(!!row, "Object exists")
            mouseClick(row, 20, 20)
            tryCompare(row, "marked", true)
            keyClick(Qt.Key_Space)
            tryCompare(row, "marked", false)
            keyClick(data.key)
            tryCompare(model, "requestedPath", "D:/已重定向/桌面/资料")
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
        function test_cancelDrag() {
            const item = findChild(panel.contentItem, "localRow0")
            const pane = findChild(panel.contentItem, "remotePane")
            verify(!!item && !!pane, "Object exists")
            const pos = pane.mapToItem(item, pane.width / 2, pane.height / 2)
            mousePress(item, 90, 20)
            mouseMove(item, 120, 20)
            mouseMove(item, pos.x, pos.y)
            tryCompare(findChild(panel.contentItem, "localPane"), "selection", ["本地.txt"])
            item.enabled = false
            mouseRelease(item, pos.x, pos.y)
            tryCompare(model, "sent", [])
        }
        function test_upload() {
            dragBetween("localRow0", "remotePane")
            tryCompare(model, "sent", [true, "本地.txt", 0, false])
        }
        function test_download() {
            dragBetween("remoteRow0", "localPane")
            tryCompare(model, "sent", [false, "远端.txt", 0, false])
        }
    }
}
