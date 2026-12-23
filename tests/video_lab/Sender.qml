import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

ApplicationWindow {
    id: root
    required property var lab
    onClosing: root.lab.closing()
    visible: true
    title: qsTr("Kivovik · 视频测试")
    width: 570
    height: root.lab.automatic ? 290 : 600
    minimumWidth: 530
    minimumHeight: root.lab.automatic ? 270 : 586

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 24
        spacing: 12
        Label {
            text: root.lab.automatic ? qsTr("模拟画面发送端") : qsTr("本机视频回环")
            font.pixelSize: 23
            font.weight: Font.DemiBold
        }
        Label {
            visible: root.lab.automatic
            text: root.lab.summary
        }
        GridLayout {
            visible: !root.lab.automatic
            Layout.fillWidth: true
            columns: 2
            rowSpacing: 9
            columnSpacing: 18
            enabled: !root.lab.running
            Label { text: qsTr("编码显卡") }
            ComboBox {
                id: encoder
                Layout.fillWidth: true
                model: root.lab.adapters
            }
            Label { text: qsTr("解码显卡") }
            ComboBox {
                id: decoder
                Layout.fillWidth: true
                model: root.lab.adapters
                currentIndex: count > 1 ? 1 : 0
            }
            Label { text: qsTr("编码格式") }
            RowLayout {
                ComboBox {
                    id: codec
                    model: ["H.264", "HEVC", "AV1"]
                }
                CheckBox {
                    id: paired
                    text: qsTr("4:4:4 双子帧")
                }
            }
            Label { text: qsTr("画面生成") }
            ComboBox {
                id: patternMode
                Layout.fillWidth: true
                model: [qsTr("CPU 绘制并上传"), qsTr("GPU 直接绘制")]
            }
            Label { text: qsTr("分辨率") }
            ComboBox {
                id: resolution
                Layout.fillWidth: true
                model: ["1280x720", "1920x1080", "2560x1440", "3840x2160"]
            }
            Label { text: qsTr("帧率上限") }
            RowLayout {
                SpinBox { id: fps; from: 15; to: 144; value: 60; editable: true }
                Label { text: qsTr("FPS") }
            }
            Label { text: fixedRate.checked ? qsTr("目标码率") : qsTr("码率上限") }
            RowLayout {
                SpinBox { id: bitrate; from: 1; to: 100; value: 12; editable: true }
                Label { text: qsTr("Mbps") }
                CheckBox {
                    id: fixedRate
                    text: qsTr("固定编码码率")
                }
            }
        }
        Label {
            Layout.fillWidth: true
            Layout.fillHeight: true
            wrapMode: Text.Wrap
            text: root.lab.adapters.length ? root.lab.status : qsTr("没有找到支持的 AMD、Intel 或 NVIDIA 显卡。")
            verticalAlignment: Text.AlignVCenter
        }
        RowLayout {
            Layout.fillWidth: true
            Button {
                visible: root.lab.pairing.length > 0
                text: qsTr("确认配对码 %1").arg(root.lab.pairing)
                onClicked: root.lab.approve()
            }
            Item { Layout.fillWidth: true }
            Button {
                highlighted: !root.lab.running
                enabled: root.lab.adapters.length > 0
                text: root.lab.running ? qsTr("停止测试") : qsTr("开始回环测试")
                onClicked: {
                    if (root.lab.automatic)
                        root.close()
                    else if (root.lab.running)
                        root.lab.stop()
                    else
                        root.lab.start(encoder.currentIndex, decoder.currentIndex,
                                       ["h264", "hevc", "av1"][codec.currentIndex],
                                       resolution.currentText, fps.value, bitrate.value, paired.checked, fixedRate.checked,
                                       patternMode.currentIndex === 1)
                }
            }
        }
    }
}
