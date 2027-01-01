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
    readonly property int iconWidth: 30
    readonly property int glyphSize: dense ? 16 : 18
    readonly property int labeledWidth: Math.ceil(label.implicitWidth) + row.spacing + (menu ? 10 : glyphSize)
                                        + (dense ? 6 : 12)

    implicitWidth: compact ? iconWidth : labeledWidth
    implicitHeight: 32
    topPadding: 0
    bottomPadding: 0
    leftPadding: 0
    rightPadding: 0
    hoverEnabled: true
    highlighted: menu !== null && menu.chainVisible
    Accessible.name: hint
    HoverHandler { id: disabledHover; enabled: !button.enabled }
    ToolTip.visible: (hovered || disabledHover.hovered || visualFocus) && !highlighted
    ToolTip.delay: 350
    ToolTip.text: hint
    onClicked: if (menu) menu.popup(button, 0, button.height)
    Keys.onReturnPressed: click()
    Keys.onEnterPressed: click()
    Keys.onDownPressed: event => {
        event.accepted = menu !== null
        if (menu) click()
    }

    background: Rectangle {
        radius: 5
        color: Qt.alpha(button.palette.windowText, button.down || button.highlighted || button.checked ? 0.12 : button.hovered ? 0.07 : 0)
        border.width: button.visualFocus ? 2 : 0
        border.color: button.palette.windowText
    }
    contentItem: RowLayout {
        id: row
        spacing: button.dense ? 3 : 5
        Item { Layout.fillWidth: true }
        Item {
            visible: !button.menu || button.compact
            Layout.preferredWidth: button.glyphSize
            Layout.preferredHeight: button.glyphSize
            Shape {
                anchors.fill: parent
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
        }
        Label {
            id: label
            visible: !button.compact
            text: button.text
            font.pixelSize: button.menu || button.dense ? 12 : 13
            textFormat: Text.PlainText
            color: button.palette.buttonText
            Accessible.ignored: true
        }
        Label {
            visible: !!button.menu && !button.compact
            text: "\ue70d"
            font.family: "Segoe Fluent Icons"
            font.pixelSize: 10
            color: button.palette.buttonText
            Accessible.ignored: true
        }
        Item { Layout.fillWidth: true }
    }
}
