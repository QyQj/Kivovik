import QtQuick
import QtQuick.Controls

DropArea {
    id: area
    required property QtObject bridge
    readonly property QtObject files: bridge.files
    readonly property bool confirming: confirm.visible
    property var paths: []
    property int dropX: -1
    property int dropY: -1

    readonly property bool live: bridge.fileDragAvailable && !bridge.gameMouse
    property string previewPath: ""
    property int previewCount: 0
    property bool moved: false

    function position(x, y) {
        dropX = Math.max(0, Math.min(65535, Math.round(x * 65535 / Math.max(1, width - 1))))
        dropY = Math.max(0, Math.min(65535, Math.round(y * 65535 / Math.max(1, height - 1))))
    }

    function showPreview(names, x, y) {
        if (!live || !visible || !enabled || !names.length || names.some(path => !path)) return false
        previewPath = names[0]
        previewCount = names.length
        position(x, y)
        sendPreview()
        return true
    }

    function sendPreview() {
        if (!previewCount) return
        files.previewDrag(previewPath, previewCount, dropX, dropY)
        moved = false
    }

    function stopPreview() {
        if (!previewCount) return
        previewCount = 0
        previewPath = ""
        moved = false
        files.previewDrag("", 0, -1, -1)
    }

    function prepare(names, x, y, direct = false) {
        if (!enabled || !visible || confirming || !names.length || names.some(path => !path)
            || x < 0 || x >= width || y < 0 || y >= height)
            return false
        position(x, y)
        bridge.release()
        if (direct && live) {
            files.dropFiles(names, dropX, dropY)
            return true
        }
        paths = names
        area.Window.window.requestActivate()
        confirm.open()
        return true
    }

    function reset() {
        stopPreview()
        if (confirming) confirm.close()
    }

    onEnabledChanged: if (!enabled) reset()
    onVisibleChanged: if (!visible) reset()
    onLiveChanged: if (!live) stopPreview()
    onEntered: drag => {
        drag.accepted = !confirming && drag.hasUrls && !!(drag.supportedActions & Qt.CopyAction)
                && (!live || showPreview(Array.from(drag.urls, url => files.localName(url)), drag.x, drag.y))
        if (drag.accepted) drag.accept(Qt.CopyAction)
    }
    onPositionChanged: drag => {
        drag.accept(Qt.CopyAction)
        if (previewCount) {
            position(drag.x, drag.y)
            moved = true
        }
    }
    onExited: stopPreview()
    onDropped: drop => {
        const direct = previewCount > 0
        stopPreview()
        if (drop.hasUrls && (drop.supportedActions & Qt.CopyAction)
                && prepare(Array.from(drop.urls, url => files.localName(url)), drop.x, drop.y, direct))
            drop.accept(Qt.CopyAction)
        else
            drop.accepted = false
    }
    Timer {
        interval: 16
        running: area.previewCount > 0 && area.moved
        onTriggered: area.sendPreview()
    }
    Timer {
        interval: 600
        repeat: true
        running: area.previewCount > 0
        onTriggered: area.sendPreview()
    }
    Connections {
        target: area.files
        function onDesktopFiles(names, x, y) { area.prepare(names, x, y) }
    }
    Rectangle {
        anchors.fill: parent
        visible: area.containsDrag && !area.live
        color: Qt.alpha(indicator.palette.highlight, 0.10)
        border.width: 2
        border.color: indicator.palette.highlight
        Label {
            id: indicator
            anchors.centerIn: parent
            padding: 12
            text: qsTr("松开以上传到远端桌面或资源管理器")
            color: palette.highlightedText
            background: Rectangle { color: indicator.palette.highlight; radius: 6 }
        }
    }
    UploadConfirmation {
        id: confirm
        paths: area.paths
        destination: qsTr("上传到 %1 画面落点处的桌面或资源管理器当前目录").arg(area.bridge.peerName)
        canUpload: area.enabled && area.visible && !area.files.busy
        onAccepted: if (canUpload) area.files.dropFiles(area.paths, area.dropX, area.dropY)
        onClosed: area.paths = []
    }
}