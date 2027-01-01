import QtQuick
import QtQuick.Controls.FluentWinUI3

Frame {
    id: section
    required property string heading
    readonly property bool dark: palette.window.hslLightness < 0.5
    padding: 16
    Accessible.role: Accessible.Grouping
    Accessible.name: heading

    background: Rectangle {
        radius: 8
        border.color: section.dark ? "#16ffffff" : "#1a151d33"
        color: section.dark ? "#0dffffff" : "#ceffffff"
    }
}
