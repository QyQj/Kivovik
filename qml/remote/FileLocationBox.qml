pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

ComboBox {
    id: box
    objectName: "pathSelector"
    required property string path
    required property var locations
    signal navigate(string next)

    popup.y: box.height + 4
    popup.onAboutToShow: popup.topMargin = box.mapToItem(null, 0, box.height + 4).y
    textRole: "label"
    valueRole: "target"
    displayText: path ? nativePath(path) : qsTr("此电脑")
    Accessible.name: displayText
    ToolTip.visible: hovered && !popup.visible && pathLabel.truncated
    ToolTip.text: displayText
    ToolTip.delay: 500
    model: {
        const options = []
        function folder(key, label, glyph) {
            if (locations[key])
                options.push({ key, label, glyph, target: locations[key] })
        }
        folder("desktop", qsTr("桌面"), "\ue7f4")
        folder("home", qsTr("用户文件夹"), "\ue77b")
        folder("downloads", qsTr("下载"), "\ue896")
        folder("documents", qsTr("文档"), "\ue8a5")
        folder("pictures", qsTr("图片"), "\ueb9f")
        options.push({ key: "computer", label: qsTr("此电脑"), glyph: "\ue770", target: "" })
        for (const drive of locations.drives || [])
            options.push({ key: drive[0], label: qsTr("磁盘 (%1)").arg(drive.slice(0, 2)),
                           glyph: "\ueda2", target: drive, drive: true })
        return options
    }
    readonly property int pathIndex: enabled ? model.findIndex(item => item.target === path) : -1
    currentIndex: pathIndex
    onActivated: index => {
        if (enabled && index >= 0)
            navigate(valueAt(index))
        currentIndex = Qt.binding(() => box.pathIndex)
    }
    onEnabledChanged: if (!enabled) popup.close()

    function nativePath(directory: string): string {
        return directory.replace(/\//g, "\\")
    }

    contentItem: RowLayout {
        spacing: 8
        Label {
            text: box.path ? "\ue8b7" : "\ue770"
            font.family: "Segoe Fluent Icons"
            Accessible.ignored: true
        }
        Label {
            id: pathLabel
            Layout.fillWidth: true
            text: box.displayText
            textFormat: Text.PlainText
            elide: Text.ElideMiddle
        }
    }

    delegate: ItemDelegate {
        id: option
        required property int index
        required property var modelData
        objectName: "location-" + modelData.key
        width: ListView.view.width
        height: Math.max(34, contentItem.implicitHeight + 8)
        highlighted: box.highlightedIndex === index
        text: modelData.label
        Accessible.description: box.nativePath(modelData.target)
        contentItem: RowLayout {
            spacing: 10
            Label {
                Layout.leftMargin: option.modelData.drive ? 18 : 0
                text: option.modelData.glyph
                font.family: "Segoe Fluent Icons"
                font.pixelSize: 16
                Accessible.ignored: true
            }
            Label { text: option.text }
            Label {
                Layout.fillWidth: true
                text: option.modelData.drive ? "" : box.nativePath(option.modelData.target)
                textFormat: Text.PlainText
                elide: Text.ElideMiddle
                horizontalAlignment: Text.AlignRight
                color: palette.placeholderText
            }
        }
    }
}
