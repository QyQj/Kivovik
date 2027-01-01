import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ConnectionSection {
    id: row
    required property string glyph
    required property string description
    default property alias action: actions.data
    Layout.fillWidth: true
    topPadding: 6
    bottomPadding: 6

    contentItem: RowLayout {
        spacing: 14
        Label {
            text: row.glyph
            font.family: "Segoe Fluent Icons"
            font.pixelSize: 18
            Accessible.ignored: true
        }
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 3
            Label {
                Layout.fillWidth: true
                text: row.heading
                font.weight: Font.Medium
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                text: row.description
                wrapMode: Text.Wrap
                font.pointSize: row.font.pointSize * 0.9
                opacity: 0.74
            }
        }
        RowLayout { id: actions }
    }
}
