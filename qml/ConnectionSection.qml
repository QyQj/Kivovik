import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Frame {
    id: section
    required property string heading
    default property alias content: body.data
    padding: 20
    Accessible.role: Accessible.Grouping
    Accessible.name: heading

    ColumnLayout {
        id: body
        anchors.fill: parent
        spacing: 16
        Label {
            text: section.heading
            font.pointSize: section.font.pointSize * 1.25
            font.weight: Font.DemiBold
            Accessible.ignored: true
        }
    }
}
