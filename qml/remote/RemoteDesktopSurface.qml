import QtQuick
import QtQuick.Controls

Rectangle {
    id: surface
    required property QtObject bridge
    required property bool inputAvailable
    property alias inputTarget: inputArea
    color: "#000000"

    Image {
        id: desktop
        anchors.fill: parent
        source: surface.bridge.desktopSource
        fillMode: Image.PreserveAspectFit
        cache: false
        retainWhileLoading: true
        visible: source.toString().length > 0
        Accessible.role: Accessible.Graphic
        Accessible.name: qsTr("远端主显示器")
    }

    Label {
        anchors.centerIn: parent
        width: parent.width - 32
        visible: !desktop.visible
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: "#e4eeff"
        text: surface.bridge.desktopMessage || qsTr("正在等待远端画面…")
    }

    Column {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 8
        width: 300
        spacing: 4

        StreamDebugPanel {
            width: parent.width
            textColor: "#ffdc9f"
            lines: [
                surface.bridge.inputNotice || (surface.bridge.capturing
                    ? (surface.bridge.gameMouse ? qsTr("游戏鼠标") : qsTr("桌面指针")) : ""),
                surface.bridge.videoSettingsPending ? qsTr("正在应用画面设置…") : surface.bridge.videoSettingsNotice,
                surface.bridge.streamDiagnostic
            ].join("\n").split("\n").filter(line => line.length > 0)
        }

        StreamDebugPanel {
            width: parent.width
            textColor: "#ffffff"
            lines: surface.bridge.desktopStats ? surface.bridge.desktopStats.split("\n") : []
        }
    }

    MouseArea {
        id: inputArea
        anchors.centerIn: parent
        width: desktop.paintedWidth
        height: desktop.paintedHeight
        enabled: surface.inputAvailable && desktop.visible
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
        onReleased: function(mouse) { surface.bridge.button(mouse.button, false) }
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
