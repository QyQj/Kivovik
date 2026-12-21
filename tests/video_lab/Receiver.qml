import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: root
    required property var lab
    title: qsTr("Kivovik · 接收端")
    width: 1160
    height: 650
    minimumWidth: 800
    minimumHeight: 535

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 18
        spacing: 14
        Label {
            Layout.fillWidth: true
            text: root.lab.devices
            font.pixelSize: 17
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
        }
        RowLayout {
            Layout.fillHeight: true
            Layout.fillWidth: true
            spacing: 18
            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                color: "#0c111c"
                radius: 6
                Image {
                    anchors.fill: parent
                    source: root.lab.source
                    cache: false
                    fillMode: Image.PreserveAspectFit
                    asynchronous: false
                    onStatusChanged: {
                        if (status === Image.Error)
                            root.lab.displayError()
                    }
                }
                BusyIndicator {
                    anchors.centerIn: parent
                    running: !root.lab.source && !root.lab.pairing
                    visible: running
                }
            }
            ColumnLayout {
                Layout.minimumWidth: 282
                Layout.preferredWidth: 282
                Layout.maximumWidth: 282
                Layout.fillHeight: true
                spacing: 12
                Label {
                    text: qsTr("实时统计")
                    font.pixelSize: 19
                    font.weight: Font.DemiBold
                }
                Label {
                    Layout.fillWidth: true
                    text: root.lab.stats
                    font.pixelSize: 14
                    lineHeight: 1.55
                    wrapMode: Text.Wrap
                }
                Item { Layout.fillHeight: true }
                Button {
                    visible: root.lab.pairing.length > 0
                    text: qsTr("确认配对码 %1").arg(root.lab.pairing)
                    onClicked: root.lab.approve()
                }
                Button {
                    Layout.fillWidth: true
                    text: qsTr("结束测试")
                    onClicked: root.close()
                }
            }
        }
        Label {
            text: root.lab.status
        }
    }
}
