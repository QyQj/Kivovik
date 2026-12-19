import QtQuick

Rectangle {
    readonly property bool dark: palette.window.hslLightness < 0.5
    readonly property color foreground: palette.active.windowText
    readonly property color warningText: dark ? "#ffca68" : "#925100"

    color: palette.window
    radius: 9
    border.color: Qt.alpha(foreground, 0.22)
}
