import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: confirm
    required property string destination
    required property var paths
    required property bool canUpload
    objectName: "confirmUpload"
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: parent ? Math.max(0, Math.min(parent.width - 64, 540)) : 540
    height: parent ? Math.max(0, Math.min(implicitHeight, parent.height - 32)) : implicitHeight
    focus: true
    modal: true
    title: qsTr("确认上传 %1 项").arg(confirm.paths.length)
    contentItem: ColumnLayout {
        spacing: 12
        SharedPathView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(60, contentHeight)
            text: confirm.destination
        }
        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 0
            Layout.preferredHeight: Math.min(220, Math.max(48, count * 32))
            clip: true
            model: confirm.paths
            ScrollBar.vertical: ScrollBar {}
            delegate: Label {
                required property string modelData
                width: Math.max(0, ListView.view.width - 14)
                text: modelData
                wrapMode: Text.WrapAnywhere
                textFormat: Text.PlainText
                bottomPadding: 4
            }
        }
    }
    footer: DialogButtonBox {
        Button {
            objectName: "confirmFiles"
            text: qsTr("上传")
            highlighted: true
            enabled: confirm.canUpload && confirm.paths.length > 0
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
        Button {
            text: qsTr("取消")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
    }
}