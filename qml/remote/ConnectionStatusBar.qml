pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.FluentWinUI3

FloatingPanel {
    id: bar

    required property QtObject bridge
    required property bool floating
    required property bool inTitle
    required property real availableWidth
    required property bool expanded
    signal toggleRequested()
    signal moveRequested(real left, real top)
    signal resetRequested()

    readonly property bool compact: inTitle ? availableWidth <= 751 : floating && availableWidth < 200
    readonly property int iconWidth: {
        if (inTitle && availableWidth <= 900 || floating && availableWidth < 270) return 18
        return inTitle && availableWidth <= 1250 ? 23 : 26
    }
    readonly property real latency: bridge.controlRttMs < 1 ? bridge.controlRttMs : Math.round(bridge.controlRttMs)
    readonly property string summary: qsTr("控制往返延迟 %1 · 连接时长 %2").arg(signalButton.text).arg(durationLabel.text)
    readonly property int level: latency < 0 ? 0 : latency <= 30 ? 4 : latency <= 60 ? 3 : latency < 100 ? 2 : 1
    readonly property string quality: [qsTr("等待测量"), qsTr("信号差"), qsTr("信号一般"), qsTr("信号良好"), qsTr("信号优")][level]
    readonly property color signalColor: {
        switch (level) {
        case 4: return dark ? "#50e2aa" : "#06734d"
        case 3: return dark ? "#67cfff" : "#00689a"
        case 2: return warningText
        case 1: return dark ? "#ff827c" : "#b42324"
        default: return Qt.alpha(foreground, 0.55)
        }
    }

    implicitWidth: indicators.implicitWidth
    implicitHeight: floating ? 40 : 28
    color: floating ? palette.window : "transparent"
    border.width: floating ? 1 : 0
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("连接状态")

    function duration(seconds: int): string {
        const pair = n => String(n).padStart(2, "0")
        return [Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60, seconds % 60].map(pair).join(":")
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
    }

    Row {
        id: indicators
        anchors.centerIn: parent
        spacing: bar.iconWidth === 18 ? 2 : bar.floating ? 3 : 4
        leftPadding: bar.floating ? 2 : 0
        rightPadding: bar.floating ? 8 : 0

        MouseArea {
            id: handle
            objectName: "connectionGrip"
            width: 20
            height: 28
            visible: bar.floating
            activeFocusOnTab: true
            hoverEnabled: true
            cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
            Accessible.role: Accessible.Button
            Accessible.name: qsTr("拖动连接状态，按方向键移动，双击或按空格复位")
            Accessible.onPressAction: bar.resetRequested()
            ToolTip.visible: !pressed && (containsMouse || activeFocus)
            ToolTip.delay: 350
            ToolTip.text: Accessible.name
            property point origin
            onPressed: mouse => {
                forceActiveFocus(Qt.MouseFocusReason)
                origin = Qt.point(mouse.x, mouse.y)
            }
            onPositionChanged: mouse => {
                if (pressed) bar.moveRequested(bar.x + mouse.x - origin.x, bar.y + mouse.y - origin.y)
            }
            onDoubleClicked: bar.resetRequested()
            Keys.onLeftPressed: bar.moveRequested(bar.x - 24, bar.y)
            Keys.onRightPressed: bar.moveRequested(bar.x + 24, bar.y)
            Keys.onUpPressed: bar.moveRequested(bar.x, bar.y - 24)
            Keys.onDownPressed: bar.moveRequested(bar.x, bar.y + 24)
            Keys.onSpacePressed: bar.resetRequested()

            Rectangle {
                anchors.fill: parent
                radius: 5
                color: Qt.alpha(bar.foreground, handle.pressed ? 0.18 : handle.containsMouse ? 0.10 : 0)
                border.color: bar.foreground
                border.width: handle.activeFocus ? 1 : 0
            }
            Grid {
                anchors.centerIn: parent
                columns: 2
                spacing: 3
                Repeater {
                    model: 6
                    Rectangle { width: 2; height: 2; radius: 1; color: Qt.alpha(bar.foreground, 0.7) }
                }
            }
        }

        ToolButton {
            id: signalButton
            objectName: "connectionSignal"
            implicitWidth: bar.compact ? 24 : 76
            implicitHeight: 28
            leftPadding: 0
            rightPadding: 0
            topPadding: 0
            bottomPadding: 0
            hoverEnabled: true
            text: bar.level === 0 ? qsTr("— ms") : bar.latency < 1 ? qsTr("<1 ms") : qsTr("%1 ms").arg(bar.latency)
            Accessible.name: qsTr("连接信息，%1，%2").arg(bar.quality).arg(bar.summary)
            Accessible.expanded: bar.expanded
            ToolTip.visible: !bar.expanded && (hovered || visualFocus)
            ToolTip.delay: 350
            ToolTip.text: Accessible.name
            onClicked: bar.toggleRequested()

            contentItem: Item {
                Row {
                    x: 5
                    anchors.verticalCenter: parent.verticalCenter
                    height: 12
                    spacing: 2
                    Repeater {
                        model: 4
                        Rectangle {
                            required property int index
                            y: 12 - height
                            width: 2
                            height: 3 + index * 3
                            radius: 1
                            color: index < bar.level ? bar.signalColor : Qt.alpha(bar.foreground, 0.22)
                        }
                    }
                }
                Text {
                    objectName: "connectionLatency"
                    x: 26
                    width: Math.max(0, parent.width - x)
                    visible: !bar.compact
                    anchors.verticalCenter: parent.verticalCenter
                    text: signalButton.text
                    textFormat: Text.PlainText
                    fontSizeMode: Text.HorizontalFit
                    minimumPixelSize: 10
                    elide: Text.ElideRight
                    color: bar.level === 1 ? bar.signalColor : bar.foreground
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
            }
            background: Rectangle {
                radius: 5
                color: Qt.alpha(bar.foreground, signalButton.down ? 0.18 : bar.expanded || signalButton.hovered ? 0.10 : 0)
                border.color: bar.foreground
                border.width: signalButton.visualFocus ? 2 : 0
            }
        }

        Text {
            id: durationLabel
            objectName: "connectionTime"
            visible: bar.inTitle ? bar.availableWidth > 1180 : !bar.floating || bar.availableWidth >= 280
            height: 28
            verticalAlignment: Text.AlignVCenter
            text: bar.duration(bar.bridge.connectionSeconds)
            font.family: "Consolas"
            font.pixelSize: 13
            color: Qt.alpha(bar.foreground, 0.75)
            Accessible.name: qsTr("连接时长 %1").arg(text)
        }
        Rectangle {
            y: 6
            width: 1
            height: 16
            color: Qt.alpha(bar.foreground, 0.16)
        }
        Row {
            spacing: 1

            ToolButton {
                id: audioButton
                objectName: "connectionAudio"
                implicitWidth: bar.iconWidth
                implicitHeight: 28
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                hoverEnabled: true
                enabled: bar.bridge.controlling && bar.bridge.audioAllowed && !bar.bridge.videoOptions.signInDesktop
                Accessible.name: bar.bridge.audioRequested ? qsTr("关闭远端声音") : qsTr("播放远端声音")
                Accessible.description: bar.bridge.audioStatus
                Accessible.checkable: true
                Accessible.checked: bar.bridge.audioRequested
                ToolTip.visible: hovered || visualFocus
                ToolTip.delay: 350
                ToolTip.text: Accessible.name
                onClicked: bar.bridge.requestAudio(!bar.bridge.audioRequested)

                contentItem: ActivityIcon {
                    objectName: "audioActivity"
                    active: bar.bridge.audioPlaying
                    dark: bar.dark
                    Accessible.ignored: true
                    glyph: bar.bridge.audioRequested || active
                           ? "M2 7 H5 L10 3 V17 L5 13 H2 Z M13 7 Q16 10 13 13 M16 4 Q21 10 16 16"
                           : "M2 7 H5 L10 3 V17 L5 13 H2 Z M13 7 L19 13 M19 7 L13 13"
                }
                background: Rectangle {
                    radius: 5
                    color: Qt.alpha(bar.foreground, audioButton.down ? 0.18 : audioButton.hovered ? 0.10 : 0)
                    border.color: bar.foreground
                    border.width: audioButton.visualFocus ? 2 : 0
                }
            }
            ActivityIcon {
                objectName: "mouseActivity"
                width: bar.iconWidth
                active: bar.bridge.mouseActive
                dark: bar.dark
                Accessible.name: active ? qsTr("鼠标活动中") : qsTr("鼠标空闲")
                glyph: "M4 8 A6 6 0 0 1 16 8 V12 A6 6 0 0 1 4 12 Z M10 5 V8"
            }
            ActivityIcon {
                objectName: "keyboardActivity"
                width: bar.iconWidth
                active: bar.bridge.keyboardActive
                dark: bar.dark
                Accessible.name: active ? qsTr("键盘活动中") : qsTr("键盘空闲")
                glyph: "M3 4 H17 Q19 4 19 6 V14 Q19 16 17 16 H3 Q1 16 1 14 V6 Q1 4 3 4 Z"
                       + " M5 7 H5.2 M8.3 7 H8.5 M11.5 7 H11.7 M14.8 7 H15 M5 10 H5.2 M8.3 10 H8.5"
                       + " M11.5 10 H11.7 M14.8 10 H15 M7 13 H13"
            }
        }
    }
}
