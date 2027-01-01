pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.FluentWinUI3

FloatingPanel {
    id: details

    required property string stats
    required property string summary
    required property string diagnostic
    required property bool capturing
    required property bool gameMouse
    required property string mouseBackend
    required property string quality
    required property color signalColor
    required property list<ConnectionAlertButton> alerts
    signal closeRequested()

    implicitHeight: 54 + body.implicitHeight

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
    }

    Rectangle {
        x: 14
        y: 14
        width: 4
        height: 14
        radius: 2
        color: details.signalColor
    }

    Text {
        x: 26
        height: 42
        verticalAlignment: Text.AlignVCenter
        text: qsTr("连接信息 · %1").arg(details.quality)
        color: details.foreground
        font.pixelSize: 15
        font.weight: Font.DemiBold
    }

    ToolButton {
        id: closeButton
        objectName: "closeConnectionDetails"
        anchors.right: parent.right
        anchors.rightMargin: 7
        y: 7
        width: 28
        height: 28
        leftPadding: 0
        rightPadding: 0
        topPadding: 0
        bottomPadding: 0
        hoverEnabled: true
        Accessible.name: qsTr("收起连接信息")
        onClicked: details.closeRequested()
        contentItem: Text {
            text: "\ue8bb"
            font.family: "Segoe Fluent Icons"
            font.pixelSize: 11
            color: details.foreground
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        background: Rectangle {
            radius: 5
            color: Qt.alpha(details.foreground, closeButton.down ? 0.18 : closeButton.hovered ? 0.10 : 0)
            border.width: closeButton.visualFocus ? 2 : 0
            border.color: details.foreground
        }
    }

    Rectangle {
        y: 41
        height: 1
        width: parent.width
        color: Qt.alpha(details.foreground, 0.14)
    }

    ScrollView {
        id: scroll
        objectName: "connectionDetailsScroll"
        anchors.fill: parent
        anchors.topMargin: 42
        anchors.bottomMargin: 12
        contentWidth: availableWidth
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

        Column {
            id: body
            width: scroll.availableWidth
            topPadding: 9
            spacing: 6

            Text {
                objectName: "connectionSummary"
                width: body.width - 30
                x: 14
                text: details.summary
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: details.foreground
                font.pixelSize: 13
            }

            Repeater {
                model: details.alerts
                Text {
                    required property ConnectionAlertButton modelData
                    width: body.width - 30
                    x: 14
                    visible: modelData.severity > 0
                    text: modelData.Accessible.name
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    color: modelData.ink
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                }
            }

            Text {
                objectName: "connectionStats"
                width: parent.width - 30
                x: 14
                text: details.stats || qsTr("正在等待串流统计…")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: details.foreground
                font.family: "Consolas"
                font.pixelSize: 13
                lineHeight: 1.25
            }

            Text {
                width: parent.width - 30
                x: 14
                text: details.diagnostic
                visible: text.length > 0
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: details.warningText
                font.pixelSize: 13
            }

            Text {
                objectName: "connectionMouseMode"
                width: parent.width - 30
                x: 14
                visible: details.capturing
                text: {
                    const mode = details.gameMouse ? qsTr("游戏鼠标") : qsTr("桌面指针")
                    if (details.mouseBackend === "umdf2") return qsTr("%1 · 虚拟鼠标").arg(mode)
                    if (details.mouseBackend === "SendInput") return qsTr("%1 · SendInput").arg(mode)
                    return mode
                }
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Qt.alpha(details.foreground, 0.75)
                font.pixelSize: 13
            }
        }
    }
}
