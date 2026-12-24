import QtQuick
import QtQuick.Controls

Rectangle {
    id: surface
    required property QtObject bridge
    required property bool inputAvailable
    required property bool dropAvailable
    property alias dropTarget: dropArea
    property alias inputTarget: inputArea
    readonly property bool hasFrame: desktop.width > 0 && desktop.height > 0
    color: hasFrame ? "black" : palette.window

    Item {
        id: desktop
        anchors.centerIn: parent
        anchors.alignWhenCentered: false
        width: surface.bridge.desktopItem.implicitWidth
        height: surface.bridge.desktopItem.implicitHeight
        scale: surface.hasFrame ? Math.min(surface.width / width, surface.height / height) : 1
        children: [surface.bridge.desktopItem]
        Accessible.role: Accessible.Graphic
        Accessible.name: qsTr("远端主显示器")
    }

    Column {
        id: loading
        anchors.centerIn: parent
        width: parent.width - 32
        spacing: 16
        visible: !surface.hasFrame && surface.bridge.controlling && !surface.bridge.recoveryStage
        readonly property string errorMessage: surface.bridge.desktopMessage

        BusyIndicator {
            objectName: "desktopLoadingIndicator"
            anchors.horizontalCenter: parent.horizontalCenter
            width: 44
            height: 44
            visible: !loading.errorMessage
            running: visible && Window.visibility !== Window.Minimized && Window.visibility !== Window.Hidden
            Accessible.ignored: true
        }
        Label {
            objectName: "desktopLoadingText"
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            font.pixelSize: 18
            font.weight: Font.Medium
            text: {
                if (loading.errorMessage) return loading.errorMessage
                switch (surface.bridge.desktopLoadingStage) {
                case "display": return qsTr("正在初始化显示设备…")
                case "decoders": return qsTr("正在检测本机解码能力…")
                case "channel": return qsTr("正在建立视频通道…")
                case "negotiate": return qsTr("正在协商画面格式…")
                case "settings": return qsTr("正在应用画面设置…")
                case "receive": return qsTr("正在接收远端画面…")
                case "decode": return qsTr("正在解码远端画面…")
                case "present": return qsTr("正在显示远端画面…")
                default: return qsTr("正在等待远端画面…")
                }
            }
        }
    }

    StreamDebugPanel {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 8
        width: 300
        lines: [
            surface.bridge.inputNotice,
            surface.bridge.files.directNotice,
            surface.bridge.videoSettingsPending
                ? (surface.hasFrame ? qsTr("正在应用画面设置…") : "")
                : surface.bridge.videoSettingsNotice
        ].join("\n").split("\n").filter(line => line.length > 0)
    }

    RemoteFileDrop {
        id: dropArea
        objectName: "remoteFileDrop"
        anchors.fill: inputArea
        bridge: surface.bridge
        enabled: surface.dropAvailable && surface.hasFrame && !surface.bridge.videoOptions.signInDesktop
                 && !surface.bridge.files.busy
    }

    MouseArea {
        id: inputArea
        anchors.centerIn: parent
        anchors.alignWhenCentered: false
        width: desktop.width * desktop.scale
        height: desktop.height * desktop.scale
        enabled: surface.inputAvailable && surface.hasFrame && !dropArea.confirming && !dropArea.containsDrag
        hoverEnabled: true
        readonly property bool pointerInVideo: enabled && containsMouse
        readonly property bool capturing: surface.bridge.capturing
        property bool releasedByUser: false
        Connections {
            target: surface.bridge
            function onInputReleased() { inputArea.releasedByUser = true }
        }
        onPointerInVideoChanged: {
            releasedByUser = false
            if (pointerInVideo) surface.bridge.enterSurface()
            else surface.bridge.release()
        }
        function resumeIfNeeded() {
            if (pointerInVideo && !releasedByUser && !surface.bridge.inputEngaged
                    && !surface.bridge.inputNotice)
                surface.bridge.enterSurface()
        }
        onCapturingChanged: if (capturing && pointerInVideo) surface.bridge.pointer(mouseX, mouseY)
        acceptedButtons: Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
                         | Qt.BackButton | Qt.ForwardButton

        onActiveFocusChanged: if (!activeFocus && surface.bridge.inputEngaged) surface.bridge.release()
        onPositionChanged: function(mouse) {
            if (capturing) surface.bridge.pointer(mouse.x, mouse.y)
            else resumeIfNeeded()
        }
        onPressed: function(mouse) {
            if (!capturing) {
                resumeIfNeeded()
                return
            }
            surface.bridge.pointer(mouse.x, mouse.y)
            surface.bridge.button(mouse.button, true)
        }
        onReleased: function(mouse) {
            if (capturing && !surface.bridge.gameMouse && pointerInVideo)
                surface.bridge.pointer(mouse.x, mouse.y)
            surface.bridge.button(mouse.button, false)
        }
        onCanceled: if (surface.bridge.inputEngaged) surface.bridge.release()
        onWheel: function(wheel) {
            if (surface.bridge.capturing) {
                surface.bridge.wheel(wheel.angleDelta.y, wheel.angleDelta.x)
                wheel.accepted = true
            } else {
                wheel.accepted = false
            }
        }
    }
}
