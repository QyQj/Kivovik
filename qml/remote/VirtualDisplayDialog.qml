pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "virtualDisplayDialog"
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property bool inUse: !!options.virtualDisplay
    readonly property bool supported: !!options.canUseVirtualDisplay
    readonly property int pixelsWide: Number(pixelWidth.text)
    readonly property int pixelsHigh: Number(pixelHeight.text)
    readonly property int milliHz: Math.round(Number(refresh.text) * 1000)
    readonly property bool oddSize: pixelsWide % 2 === 1 || pixelsHigh % 2 === 1
    readonly property bool validMode: pixelWidth.acceptableInput && pixelHeight.acceptableInput
        && (!oddSize || !!options.supportsOddSize) && pixelsWide * pixelsHigh <= 8192 * 4320
        && refresh.acceptableInput && milliHz >= 1000 && milliHz <= 1000000
    title: inUse && options.privacy ? qsTr("虚拟屏 · 隐私模式") : qsTr("虚拟屏")
    modal: true
    focus: true
    anchors.centerIn: parent
    width: Math.min(436, parent.width - 24)
    height: Math.min(implicitHeight, parent.height - 24)
    onOpened: {
        pixelWidth.text = String(options.width || 1920)
        pixelHeight.text = String(options.height || 1080)
        refresh.text = String((options.refreshMilliHz || 60000) / 1000)
        color.currentIndex = options.hdr ? 2 : options.bitsPerChannel === 10 ? 1 : 0
        privacy.checked = !!options.privacy
    }

    contentItem: ScrollView {
        clip: true
        contentWidth: availableWidth
        implicitHeight: form.implicitHeight
        ColumnLayout {
            id: form
            width: parent.width
            spacing: 10
            Label {
                Layout.fillWidth: true
                text: !dialog.supported ? qsTr("被控端未启用虚拟屏。请更新 Kivovik，并在被控机上配置 MttVDD 驱动。")
                      : dialog.inUse ? qsTr("当前输出已生效。要修改参数，请先恢复原屏幕。")
                      : qsTr("将虚拟屏设为被控机主屏。刷新率独立于串流帧率，画面仍以 SDR 8 位传输。")
                wrapMode: Text.Wrap
            }
            GridLayout {
                Layout.fillWidth: true
                columns: 3
                visible: dialog.supported
                enabled: !dialog.inUse
                Label { text: qsTr("宽度（像素）") }
                Label { text: qsTr("高度（像素）") }
                Label { text: qsTr("刷新率（Hz）") }
                TextField {
                    id: pixelWidth
                    objectName: "virtualWidth"
                    Accessible.name: qsTr("宽度（像素）")
                    Layout.fillWidth: true
                    Layout.preferredWidth: 110
                    validator: IntValidator { bottom: 48; top: 8192; locale: "C" }
                    inputMethodHints: Qt.ImhDigitsOnly
                }
                TextField {
                    id: pixelHeight
                    objectName: "virtualHeight"
                    Accessible.name: qsTr("高度（像素）")
                    Layout.fillWidth: true
                    Layout.preferredWidth: 110
                    validator: IntValidator { bottom: 48; top: 8192; locale: "C" }
                    inputMethodHints: Qt.ImhDigitsOnly
                }
                TextField {
                    id: refresh
                    objectName: "virtualRefresh"
                    Accessible.name: qsTr("刷新率（Hz）")
                    Layout.fillWidth: true
                    Layout.preferredWidth: 110
                    validator: RegularExpressionValidator { regularExpression: /[0-9]{1,4}(\.[0-9]{1,3})?/ }
                    inputMethodHints: Qt.ImhFormattedNumbersOnly
                }
            }
            Label {
                visible: dialog.supported && (!dialog.validMode || dialog.oddSize)
                text: dialog.oddSize && !dialog.options.supportsOddSize
                      ? qsTr("当前编码需要偶数宽高。若要使用奇数，请先关闭 4:4:4 和区域优先，选择支持软件编码的格式。")
                      : dialog.validMode
                      ? qsTr("虚拟屏保留奇数尺寸，串流使用软件采集和编码，宽高向下取偶数。")
                      : qsTr("宽高需在 48–8192 之间，像素总数不超过 8192 × 4320。刷新率为 1–1000 Hz，最多三位小数。")
                Layout.fillWidth: true
                wrapMode: Text.Wrap
            }
            ComboBox {
                id: color
                objectName: "virtualColor"
                visible: dialog.supported
                enabled: !dialog.inUse
                Layout.fillWidth: true
                Accessible.name: qsTr("虚拟屏输出格式")
                model: [qsTr("SDR · 8 位"), qsTr("SDR · 10 位"), qsTr("HDR · 10 位")]
            }
            CheckBox {
                id: privacy
                objectName: "virtualPrivacy"
                visible: dialog.supported
                enabled: !dialog.inUse
                text: qsTr("隐私模式（停用被控机其他屏幕）")
            }
            Label {
                visible: dialog.supported && privacy.checked
                text: qsTr("断开连接后会恢复原屏幕，桌面可能重新可见。")
                wrapMode: Text.Wrap
                Layout.fillWidth: true
            }
        }
    }
    footer: DialogButtonBox {
        Button {
            text: qsTr("取消")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }
        Button {
            objectName: "applyVirtualDisplay"
            text: dialog.inUse ? qsTr("恢复原屏幕") : qsTr("启用虚拟屏")
            visible: dialog.supported
            enabled: !dialog.bridge.videoSettingsPending && (dialog.inUse || dialog.validMode)
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }
    onAccepted: {
        if (inUse)
            bridge.changeVideoResolution(0, 0)
        else if (supported && validMode)
            bridge.changeVirtualDisplay(pixelsWide, pixelsHigh, milliHz, color.currentIndex ? 10 : 8,
                                        color.currentIndex === 2, privacy.checked)
    }
}
