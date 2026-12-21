pragma ComponentBehavior: Bound

import QtQuick

FloatingPanel {
    id: panel
    required property list<string> lines
    visible: panel.lines.length > 0
    implicitHeight: rows.implicitHeight + 12
    radius: 6

    Column {
        id: rows
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.topMargin: 6
        anchors.leftMargin: 10
        anchors.rightMargin: 10

        Repeater {
            model: panel.lines.length

            Text {
                required property int index
                width: rows.width
                height: 17
                text: panel.lines[index] ?? ""
                textFormat: Text.PlainText
                wrapMode: Text.NoWrap
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                font.family: "Consolas"
                font.pixelSize: 13
                color: panel.warningText
            }
        }
    }
}
