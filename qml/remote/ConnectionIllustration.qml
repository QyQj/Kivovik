pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

Row {
    id: art
    property string glyph: "\ue72e"
    property bool warning: false
    spacing: 10
    Accessible.ignored: true

    component Wire: Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        width: 26
        height: 2
        radius: 1
        color: Qt.alpha(art.palette.windowText, 0.18)
    }

    Image {
        source: "../DeviceLaptop.svg"
        sourceSize: Qt.size(90, 76)
        Accessible.ignored: true
    }
    Wire {}
    Rectangle {
        anchors.verticalCenter: parent.verticalCenter
        width: 38
        height: 38
        radius: width / 2
        color: Qt.alpha(symbol.color, 0.1)
        Label {
            id: symbol
            anchors.centerIn: parent
            font.family: "Segoe Fluent Icons"
            font.pixelSize: 19
            text: art.glyph
            color: art.warning ? (art.palette.window.hslLightness < 0.5 ? "#ffe067" : "#846100") : art.palette.accent
            Accessible.ignored: true
        }
    }
    Wire {}
    Image {
        source: "../DeviceMonitor.svg"
        sourceSize: Qt.size(90, 76)
        Accessible.ignored: true
    }
}
