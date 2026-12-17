pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Frame {
    id: pane
    required property string heading
    required property string path
    required property var entries
    required property bool remote
    readonly property bool showingDrives: remote && !path
    required property bool canReceive
    required property bool busy
    property var selection: []
    signal navigate(string nextPath)
    signal chooseDirectory()
    signal receive()
    signal urlsDropped(var urls)
    onEntriesChanged: selection = []
    onPathChanged: selection = []

    function openDirectory(name) {
        if (name === "..") {
            const last = path.lastIndexOf("/")
            navigate(path.endsWith("/") ? "" : path.slice(0, Math.max(3, last)))
        } else {
            navigate(showingDrives ? name : path + (path.endsWith("/") ? "" : "/") + name)
        }
    }

    function select(name, multiple) {
        if (showingDrives)
            return
        if (!multiple)
            selection = [name]
        else if (selection.includes(name))
            selection = selection.filter(item => item !== name)
        else
            selection = selection.concat([name])
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 8
        RowLayout {
            Layout.fillWidth: true
            Label {
                text: pane.heading
                Layout.fillWidth: true
                font.weight: Font.DemiBold
                textFormat: Text.PlainText
                elide: Text.ElideRight
            }
            ToolButton {
                objectName: "parentDirectory"
                text: qsTr("上一级")
                enabled: !pane.busy && (pane.remote ? !!pane.path : pane.path.length > 3)
                onClicked: pane.openDirectory("..")
            }
            ToolButton {
                objectName: "chooseDirectory"
                text: pane.remote ? qsTr("此电脑") : qsTr("选择…")
                enabled: !pane.busy && !pane.showingDrives
                onClicked: pane.remote ? pane.navigate("") : pane.chooseDirectory()
            }
        }
        Label {
            Layout.fillWidth: true
            text: pane.showingDrives ? qsTr("此电脑 · 双击磁盘进入目录") : pane.path
            elide: Text.ElideMiddle
            textFormat: Text.PlainText
            ToolTip.visible: pathHover.hovered
            ToolTip.text: text
            HoverHandler { id: pathHover }
        }
        ListView {
            id: items
            Layout.fillHeight: true
            Layout.fillWidth: true
            clip: true
            reuseItems: true
            keyNavigationEnabled: true
            activeFocusOnTab: true
            model: pane.entries
            ScrollBar.vertical: ScrollBar {}
            boundsBehavior: Flickable.StopAtBounds
            Keys.onSpacePressed: event => {
                if (!pane.busy && currentItem)
                    pane.select(currentItem.modelData.name, true)
            }
            Keys.onReturnPressed: {
                if (!pane.busy && currentItem && currentItem.modelData.folder)
                    pane.openDirectory(currentItem.modelData.name)
            }
            delegate: ItemDelegate {
                id: row
                objectName: (pane.remote ? "remoteRow" : "localRow") + index
                required property var modelData
                required property int index
                width: ListView.view.width
                readonly property bool marked: pane.selection.includes(modelData.name)
                highlighted: enabled && marked
                Accessible.name: modelData.name
                enabled: !pane.busy
                onClicked: {
                    items.currentIndex = index
                    pane.select(modelData.name, false)
                }
                property bool openOnRelease: false
                onDoubleClicked: openOnRelease = modelData.folder
                onCanceled: openOnRelease = false
                onReleased: {
                    if (!openOnRelease)
                        return
                    openOnRelease = false
                    pane.openDirectory(modelData.name)
                }
                implicitHeight: Math.max(40, fileLine.implicitHeight + 4)
                RowLayout {
                    id: fileLine
                    anchors.fill: parent
                    anchors.leftMargin: 4
                    anchors.rightMargin: 14
                    spacing: 8
                    CheckBox {
                        Layout.preferredWidth: 32
                        visible: !pane.showingDrives
                        checked: row.marked
                        Accessible.name: qsTr("选择 %1").arg(row.modelData.name)
                        onClicked: pane.select(row.modelData.name, true)
                    }
                    Label {
                        text: pane.showingDrives ? "\ueda2" : row.modelData.folder ? "\ue8b7" : "\ue8a5"
                        font.family: "Segoe Fluent Icons"
                        Accessible.ignored: true
                    }
                    Label {
                        Layout.fillWidth: true
                        text: row.modelData.name
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                    }
                    Label { text: row.modelData.size }
                }
                DragHandler {
                    id: drag
                    enabled: !pane.showingDrives
                    target: null
                    onActiveChanged: {
                        if (active) {
                            if (!row.marked)
                                pane.select(row.modelData.name, false)
                            ghost.Drag.start(Qt.CopyAction)
                        } else {
                            ghost.Drag.drop()
                        }
                    }
                }
                Item {
                    id: ghost
                    x: drag.centroid.position.x
                    y: drag.centroid.position.y
                    Drag.source: pane
                    Drag.keys: [pane.remote ? "remote" : "local"]
                    Drag.supportedActions: Qt.CopyAction
                }
            }
            Label {
                anchors.centerIn: parent
                visible: !items.count && !pane.busy
                text: pane.showingDrives ? qsTr("没有可用的固定磁盘") : qsTr("空目录")
            }
        }
        Label {
            text: qsTr("%1 项 · 已选择 %2 项").arg(items.count).arg(pane.selection.length)
        }
    }
    DropArea {
        id: dropArea
        anchors.fill: parent
        enabled: pane.canReceive && !pane.busy
        keys: pane.remote ? ["local", "text/uri-list"] : ["remote"]
        onDropped: drop => {
            if (drop.hasUrls && pane.remote)
                pane.urlsDropped(drop.urls)
            else if (drop.source && drop.source !== pane)
                pane.receive()
            else
                return
            drop.accept(Qt.CopyAction)
        }
        Rectangle {
            anchors.fill: parent
            visible: dropArea.containsDrag
            color: pane.palette.highlight
            opacity: 0.16
        }
    }
}
