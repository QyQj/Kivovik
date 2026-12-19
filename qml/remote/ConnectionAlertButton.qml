pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Shapes

ToolButton {
    id: alert

    required property string glyph
    required property int severity
    required property bool dark
    readonly property string severityLabel: ["", qsTr("轻度"), qsTr("中度"), qsTr("重度")][severity]
    readonly property color darkInk: ["transparent", "#ffe067", "#ff983f", "#ff626e"][severity]
    readonly property color ink: dark ? darkInk : ["transparent", "#846100", "#b44b00", "#bd132b"][severity]
    visible: severity > 0

    implicitWidth: 28
    implicitHeight: 28
    leftPadding: 0
    rightPadding: 0
    topPadding: 0
    bottomPadding: 0
    hoverEnabled: true
    Accessible.name: qsTr("%1 · %2").arg(severityLabel).arg(text)
    ToolTip.visible: hovered || visualFocus
    ToolTip.delay: 250
    ToolTip.text: Accessible.name

    contentItem: Item {
        Shape {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 2
            width: 20
            height: 20
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: alert.ink
                fillColor: "transparent"
                strokeWidth: 1.8
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: alert.glyph }
            }
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 23
            spacing: 2
            Repeater {
                model: alert.severity
                Rectangle {
                    width: 4
                    height: 2
                    radius: 1
                    color: alert.ink
                }
            }
        }
    }

    background: Rectangle {
        radius: 6
        color: Qt.alpha(alert.ink, alert.down ? 0.28 : alert.hovered ? 0.20 : 0.10)
        border.color: alert.ink
        border.width: alert.visualFocus ? 2 : 0
    }
}
