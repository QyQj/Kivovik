pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Shapes

ToolButton {
    id: alert

    required property string glyph
    property string solidGlyph
    required property int severity
    required property bool dark
    readonly property string severityLabel: ["", qsTr("轻度"), qsTr("中度"), qsTr("重度")][severity]
    readonly property color ink: dark ? ["transparent", "#ffe067", "#ff983f", "#ff626e"][severity]
                                      : ["transparent", "#846100", "#a84400", "#bd132b"][severity]
    readonly property color edge: dark ? "#090e14" : "#ffffff"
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

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons & ~Qt.LeftButton
        onWheel: wheel => wheel.accepted = true
    }

    contentItem: Item {
        Shape {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 2
            width: 20
            height: 20
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: alert.edge
                fillColor: "transparent"
                strokeWidth: 3.1
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: alert.glyph }
            }
            ShapePath {
                strokeColor: alert.ink
                fillColor: "transparent"
                strokeWidth: alert.hovered || alert.down ? 1.9 : 1.5
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: alert.glyph }
            }
            ShapePath {
                strokeColor: alert.edge
                strokeWidth: 1.5
                fillColor: alert.edge
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: alert.solidGlyph }
            }
            ShapePath {
                strokeColor: "transparent"
                fillColor: alert.ink
                PathSvg { path: alert.solidGlyph }
            }
        }

        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            y: 22
            Repeater {
                model: alert.severity
                Rectangle {
                    width: 6
                    height: 4
                    radius: 2
                    border.color: alert.edge
                    border.width: 1
                    color: alert.ink
                }
            }
        }
    }

    background: Rectangle {
        radius: 6
        color: "transparent"
        border.color: alert.ink
        border.width: alert.visualFocus ? 2 : 0
    }
}
