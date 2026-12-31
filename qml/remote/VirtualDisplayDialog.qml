pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Dialog {
    id: dialog
    objectName: "virtualDisplayDialog"
    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    property bool extend: false
    readonly property bool inUse: !extend && !!options.virtualDisplay
    readonly property bool privacyAvailable: (options.virtualCount || 0) <= (inUse ? 1 : 0)
    readonly property bool supported: !!options.canUseVirtualDisplay
    readonly property int activeColor: options.hdr ? 2 : options.bitsPerChannel === 10 ? 1 : 0
    readonly property bool modified: pixelsWide !== options.width || pixelsHigh !== options.height
        || milliHz !== options.refreshMilliHz || color.currentIndex !== activeColor || privacy.checked !== !!options.privacy
    readonly property int pixelsWide: Number(pixelWidth.text)
    readonly property int pixelsHigh: Number(pixelHeight.text)
    readonly property int milliHz: Math.round(Number(refresh.text) * 1000)
    readonly property bool oddSize: pixelsWide % 2 === 1 || pixelsHigh % 2 === 1
    readonly property bool validMode: pixelWidth.acceptableInput && pixelHeight.acceptableInput
        && (!oddSize || !!options.supportsOddSize) && pixelsWide * pixelsHigh <= 8192 * 4320
        && refresh.acceptableInput && milliHz >= 1000 && milliHz <= 1000000
    title: extend ? qsTr("新建虚拟扩展屏")
           : inUse && options.privacy ? qsTr("虚拟屏 · 隐私模式") : qsTr("虚拟屏")
    modal: true
    focus: true
    anchors.centerIn: parent
    width: Math.min(436, parent.width - 24)
    height: Math.min(implicitHeight, parent.height - 24)
    onOpened: {
        pixelWidth.text = String(options.width || 1920)
        pixelHeight.text = String(options.height || 1080)
        refresh.text = String((options.refreshMilliHz || 60000) / 1000)
        color.currentIndex = extend ? 0 : activeColor
        privacy.checked = inUse && !!options.privacy
    }

    contentItem: ScrollView {
        clip: true
        contentWidth: availableWidth
        implicitHeight: form.implicitHeight
        ColumnLayout {
            id: form
            enabled: !dialog.bridge.videoSettingsPending
            width: parent.width
            spacing: 10
            Label {
                Layout.fillWidth: true
                text: !dialog.supported ? qsTr("被控端虚拟屏不可用。请在被控机上运行新版安装包。首次使用时勾选「启用 Kivovik 虚拟屏」，已安装的驱动会自动更新。")
                      : dialog.extend ? qsTr("在被控机上扩展桌面并切换到新屏幕。刷新率独立于串流帧率。")
                      : dialog.inUse ? qsTr("修改后继续使用当前虚拟屏。切换显示模式时画面可能短暂中断。")
                      : qsTr("将虚拟屏设为被控机主屏。刷新率独立于串流帧率，画面仍以 SDR 8 位传输。")
                wrapMode: Text.Wrap
            }
            GridLayout {
                Layout.fillWidth: true
                columns: 3
                visible: dialog.supported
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
                Layout.fillWidth: true
                Accessible.name: qsTr("虚拟屏输出格式")
                model: [qsTr("SDR · 8 位"), qsTr("SDR · 10 位"), qsTr("HDR · 10 位")]
            }
            CheckBox {
                id: privacy
                objectName: "virtualPrivacy"
                visible: dialog.supported
                enabled: dialog.privacyAvailable
                text: dialog.privacyAvailable ? qsTr("隐私模式（停用被控机其他屏幕）")
                      : qsTr("隐私模式仅支持一块虚拟屏")
            }
            Label {
                visible: dialog.supported && (privacy.checked || !!dialog.options.privacy)
                text: privacy.checked ? qsTr("断开连接后会恢复原屏幕，桌面可能重新可见。")
                                      : qsTr("关闭隐私模式后，被控机的其他屏幕将重新显示桌面。")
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
            objectName: "restoreVirtualDisplay"
            text: dialog.options.virtualCount > 1 ? qsTr("恢复全部原屏幕") : qsTr("恢复原屏幕")
            visible: dialog.inUse
            enabled: !dialog.bridge.videoSettingsPending
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                dialog.bridge.changeVideoResolution(0, 0)
                dialog.close()
            }
        }
        Button {
            id: apply
            objectName: "applyVirtualDisplay"
            text: dialog.extend ? qsTr("创建并切换") : dialog.inUse ? qsTr("应用修改") : qsTr("启用虚拟屏")
            visible: dialog.supported
            enabled: !dialog.bridge.videoSettingsPending && dialog.validMode && (!dialog.inUse || dialog.modified)
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }
    onAccepted: {
        if (!supported || !apply.enabled) return
        if (extend)
            bridge.addVirtualDisplay(pixelsWide, pixelsHigh, milliHz, color.currentIndex ? 10 : 8,
                                     color.currentIndex === 2, privacy.checked)
        else
            bridge.changeVirtualDisplay(pixelsWide, pixelsHigh, milliHz, color.currentIndex ? 10 : 8,
                                        color.currentIndex === 2, privacy.checked)
    }
}
