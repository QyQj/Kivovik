import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts
import QtQuick.Shapes

ToolButton {
    id: button

    required property string glyph
    required property bool compact
    property bool dense: false
    property string hint: text
    property ControlMenu menu: null

    readonly property real labelPadding: dense ? 2 : 10
    readonly property real glyphSize: dense ? 16 : 20
    readonly property real labeledWidth: glyphSize + row.spacing + label.implicitWidth + 2 * labelPadding

    implicitWidth: compact ? (dense ? 24 : 28) : labeledWidth
    implicitHeight: Math.max(28, implicitContentHeight + 6)
    leftPadding: compact ? 4 : labelPadding
    rightPadding: leftPadding
    topPadding: 3
    bottomPadding: 3
    hoverEnabled: true
    highlighted: menu !== null && menu.chainVisible
    Accessible.name: hint
    ToolTip.visible: (hovered || visualFocus) && !highlighted
    ToolTip.delay: 350
    ToolTip.text: hint
    onClicked: if (menu) menu.popup(button, 0, button.height)

    contentItem: RowLayout {
        id: row
        spacing: button.dense ? 2 : 6
        Shape {
            Layout.alignment: Qt.AlignCenter
            Layout.preferredWidth: button.glyphSize
            Layout.preferredHeight: button.glyphSize
            transformOrigin: Item.TopLeft
            scale: button.glyphSize / 20
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: button.palette.buttonText
                fillColor: "transparent"
                strokeWidth: 1.5
                capStyle: ShapePath.RoundCap
                joinStyle: ShapePath.RoundJoin
                PathSvg { path: button.glyph }
            }
        }
        Label {
            id: label
            visible: !button.compact
            text: button.text
            textFormat: Text.PlainText
            color: button.palette.buttonText
            Accessible.ignored: true
        }
    }
}
