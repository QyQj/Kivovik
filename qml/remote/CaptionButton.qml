import QtQuick
import QtQuick.Controls.FluentWinUI3

ToolButton {
    id: button

    property bool closeAction: false
    property bool nativeHovered: false
    readonly property bool highlightedCaption: hovered || nativeHovered || down

    implicitWidth: 46
    implicitHeight: Math.max(40, implicitContentHeight + topPadding + bottomPadding)
    font.family: "Segoe Fluent Icons"
    ToolTip.visible: (hovered || activeFocus) && !nativeHovered
    ToolTip.text: Accessible.name

    contentItem: Text {
        text: button.text
        font: button.font
        color: button.closeAction && button.highlightedCaption ? "white" : button.palette.buttonText
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
    background: Rectangle {
        color: {
            if (!button.highlightedCaption)
                return "transparent"
            if (button.closeAction)
                return button.down ? "#b50d1c" : "#c42b1c"
            return Qt.alpha(button.palette.buttonText, button.down ? 0.12 : 0.07)
        }
    }
}
