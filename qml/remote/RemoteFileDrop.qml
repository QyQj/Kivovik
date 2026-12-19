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

    function prepare(names, x, y) {
        if (!enabled || !visible || confirming || !names.length || names.some(path => !path)
            || x < 0 || x >= width || y < 0 || y >= height)
            return false
        paths = names
        dropX = Math.min(65535, Math.round(x * 65535 / Math.max(1, width - 1)))
        dropY = Math.min(65535, Math.round(y * 65535 / Math.max(1, height - 1)))
        bridge.release()
        area.Window.window.requestActivate()
        confirm.open()
        return true
    }

    onEnabledChanged: if (!enabled && confirming) confirm.close()
    onVisibleChanged: if (!visible && confirming) confirm.close()
    onEntered: drag => {
        drag.accepted = !confirming && drag.hasUrls && !!(drag.supportedActions & Qt.CopyAction)
        if (drag.accepted) drag.accept(Qt.CopyAction)
    }
    onDropped: drop => {
        if (drop.hasUrls && (drop.supportedActions & Qt.CopyAction)
                && prepare(Array.from(drop.urls, url => files.localName(url)), drop.x, drop.y))
            drop.accept(Qt.CopyAction)
        else
            drop.accepted = false
    }
    Connections {
        target: area.files
        function onDesktopFiles(names, x, y) { area.prepare(names, x, y) }
    }
    Rectangle {
        anchors.fill: parent
        visible: area.containsDrag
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