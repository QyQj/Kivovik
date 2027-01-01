import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ColumnLayout {
    id: preview
    required property QtObject bridge
    required property string deviceId
    required property bool online
    required property bool remoteVisible
    readonly property bool current: !!deviceId && bridge.connected && bridge.peerId === deviceId
    readonly property bool showing: visible && !!Window.window && Window.window.visible
                                    && Window.window.visibility !== Window.Minimized
    readonly property bool eligible: showing && remoteVisible && current && bridge.controlling
                                     && !bridge.recoveryStage && !bridge.videoOptions.signInDesktop
                                     && !bridge.screenChangePending && bridge.previewAvailable
                                     && bridge.desktopItem.implicitWidth > 0 && bridge.desktopItem.implicitHeight > 0
    property int generation: 0
    property bool inFlight: false
    property var frame: null
    property bool failed: false
    spacing: 9

    function clear() {
        ++generation
        frame = null
        failed = false
    }

    function refresh() {
        if (inFlight || !eligible) return
        const desktop = bridge.desktopItem
        const width = desktop.implicitWidth
        const height = desktop.implicitHeight
        const scale = Math.min(1, 512 / width, 288 / height)
        const size = Qt.size(Math.max(1, Math.round(width * scale)), Math.max(1, Math.round(height * scale)))
        const request = generation
        const peer = deviceId
        inFlight = true
        if (!desktop.grabToImage(result => {
            preview.inFlight = false
            if (request !== preview.generation || !preview.eligible || preview.deviceId !== peer
                    || preview.bridge.peerId !== peer || !preview.bridge.previewAvailable) return
            preview.frame = result
            preview.failed = !result || !result.url.toString()
        }, size)) {
            inFlight = false
            frame = null
            failed = true
        }
    }

    onEligibleChanged: clear()
    onDeviceIdChanged: clear()

    Timer {
        interval: 2000
        repeat: true
        triggeredOnStart: true
        running: preview.eligible
        onTriggered: preview.refresh()
    }
    Rectangle {
        Layout.fillWidth: true
        implicitHeight: Math.round(width * 9 / 16)
        radius: 5
        color: preview.palette.window.hslLightness < 0.5 ? "#2a3647" : "#e5edf8"
        Image {
            id: thumbnail
            objectName: "desktopThumbnail"
            anchors.fill: parent
            visible: preview.eligible && status === Image.Ready
            source: preview.eligible && preview.frame ? preview.frame.url : ""
            fillMode: Image.PreserveAspectFit
            cache: false
            Accessible.name: qsTr("当前远程桌面预览")
        }
        Column {
            visible: !thumbnail.visible
            anchors.centerIn: parent
            width: parent.width - 20
            spacing: 10
            Label {
                anchors.horizontalCenter: parent.horizontalCenter
                text: preview.current && !preview.bridge.controlling ? "\uea18" : "\ue72e"
                font.family: "Segoe Fluent Icons"
                font.pixelSize: 32
                opacity: 0.68
                Accessible.ignored: true
            }
            Label {
                objectName: "previewNotice"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                opacity: 0.78
                text: {
                    if (!preview.current)
                        return preview.online ? qsTr("连接后显示桌面") : qsTr("当前未发现设备，暂无预览")
                    if (preview.bridge.recoveryStage) return qsTr("等待连接恢复")
                    if (!preview.bridge.controlling) return qsTr("对方正在控制本机")
                    if (preview.bridge.videoOptions.signInDesktop) return qsTr("登录期间不显示桌面预览")
                    if (!preview.remoteVisible) return qsTr("远控窗口已最小化，预览已暂停")
                    if (preview.bridge.screenChangePending) return qsTr("正在切换屏幕…")
                    if (preview.failed || thumbnail.status === Image.Error) return qsTr("暂时无法读取桌面预览")
                    return qsTr("正在等待桌面画面…")
                }
            }
        }
    }
    RowLayout {
        Layout.fillWidth: true
        Label {
            text: "\ue7f4"
            font.family: "Segoe Fluent Icons"
            Accessible.ignored: true
        }
        Label { text: qsTr("桌面预览"); Layout.fillWidth: true; font.pointSize: 9 }
        Label {
            text: thumbnail.visible ? qsTr("%1 × %2").arg(preview.bridge.desktopItem.implicitWidth)
                                      .arg(preview.bridge.desktopItem.implicitHeight) : ""
            font.pointSize: 9
        }
    }
}
