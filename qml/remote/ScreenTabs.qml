pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

RowLayout {
    id: bar

    required property QtObject bridge
    readonly property var options: bridge.videoOptions
    readonly property var screens: options.screens || []
    readonly property bool available: screens.length > 0 && !options.signInDesktop
    readonly property int current: screens.findIndex(screen => screen.current)
    readonly property bool activeVirtual: !!options.virtualDisplay
    readonly property bool replacement: activeVirtual && current >= 0 && screens[current].number > 0
    readonly property string unavailable: !options.canUseVirtualDisplay ? qsTr("被控机未启用虚拟屏")
            : options.privacy ? qsTr("隐私模式") : options.virtualCount >= 8 ? qsTr("已达 8 块虚拟屏上限") : ""
    readonly property bool editable: available && bridge.controlling && !bridge.videoSettingsPending
    readonly property string oddSizeHint: qsTr("目标屏幕宽高含奇数，请先关闭 4:4:4 和静止区域优先，选择软件编码。")
    readonly property int toolWidth: 26
    readonly property int normalTabWidth: 78
    readonly property int denseTabWidth: 38
    readonly property int toolCount: activeVirtual ? (options.privacy ? 2 : 3) : unavailable ? 1 : 2
    readonly property int toolsWidth: toolCount * (toolWidth + spacing)
    readonly property int normalWidth: available ? screens.length * (normalTabWidth + spacing) - spacing + toolsWidth : 0
    readonly property int denseWidth: available ? screens.length * (denseTabWidth + spacing) - spacing + toolsWidth : 0
    readonly property int pickerWidth: available ? picker.labeledWidth + toolsWidth : 0
    readonly property bool dense: width < normalWidth
    readonly property bool overflow: available && width < denseWidth
    readonly property bool menuOpen: choices.chainVisible
    readonly property Component choiceDelegate: Component {
        SettingMenuItem {
            required property int index
            required property var modelData
            objectName: "screenChoice" + index
            text: qsTr("%1  ·  %2").arg(bar.nameFor(modelData)).arg(bar.description(modelData))
            selected: modelData.current
            enabled: bar.editable && (!bar.options.privacy || selected)
            onChosen: {
                menu.dismiss()
                bar.select(modelData, bar)
            }
        }
    }
    signal configureRequested(bool extend)

    spacing: 2
    implicitHeight: 34
    onOverflowChanged: if (!overflow) dismiss()
    onAvailableChanged: if (!available) dismiss()

    function dismiss() {
        choices.dismiss()
    }

    function nameFor(screen): string {
        if (!screen.number)
            return (screen.primary ? qsTr("虚拟主屏 %1") : qsTr("虚拟屏 %1")).arg(screen.slot + 1)
        const title = (screen.primary ? qsTr("主屏 %1") : qsTr("屏幕 %1")).arg(screen.number)
        return screen.slot < 0 ? title : qsTr("%1 · 虚拟").arg(title)
    }

    function incompatibleSize(screen): bool {
        return screen.slot >= 0 && !options.supportsOddSize && (screen.width % 2 !== 0 || screen.height % 2 !== 0)
    }

    function description(screen): string {
        return incompatibleSize(screen) ? oddSizeHint
            : qsTr("%1 × %2 · %3 Hz").arg(screen.width).arg(screen.height).arg(screen.refreshMilliHz / 1000)
    }

    function select(screen, button) {
        if (!editable || screen.current || options.privacy) return
        if (incompatibleSize(screen)) button.ToolTip.show(oddSizeHint, 5000)
        else bridge.selectRemoteScreen(screen.number, screen.slot)
    }

    Row {
        id: strip
        objectName: "screenTabStrip"
        visible: !bar.overflow
        spacing: bar.spacing
        Accessible.role: Accessible.PageTabList
        Accessible.name: qsTr("远程屏幕")
        Repeater {
            id: tabs
            model: bar.screens
            delegate: ToolButton {
                id: tab
                required property int index
                required property var modelData
                objectName: "screenTab" + index
                width: bar.dense ? bar.denseTabWidth : bar.normalTabWidth
                height: 34
                topPadding: 0
                bottomPadding: 0
                leftPadding: 0
                rightPadding: 0
                readonly property bool incompatible: bar.incompatibleSize(modelData)
                readonly property bool virtualOutput: modelData.slot >= 0
                readonly property int number: modelData.number || modelData.slot + 1
                text: bar.nameFor(modelData)
                enabled: bar.editable && (!bar.options.privacy || modelData.current)
                highlighted: modelData.current
                Accessible.role: Accessible.PageTab
                Accessible.selected: highlighted
                Accessible.name: text
                Accessible.description: bar.description(modelData)
                ToolTip.visible: hovered || visualFocus
                ToolTip.delay: 350
                ToolTip.text: qsTr("%1 · %2").arg(text).arg(Accessible.description)
                Keys.onLeftPressed: if (index > 0 && !bar.options.privacy) tabs.itemAt(index - 1).forceActiveFocus(Qt.BacktabFocusReason)
                Keys.onRightPressed: if (index + 1 < tabs.count && !bar.options.privacy) tabs.itemAt(index + 1).forceActiveFocus(Qt.TabFocusReason)
                Keys.onReturnPressed: click()
                Keys.onEnterPressed: click()
                onClicked: bar.select(modelData, tab)

                background: Rectangle {
                    radius: 5
                    color: Qt.alpha(tab.palette.windowText, tab.down ? 0.12 : tab.hovered || tab.highlighted ? 0.07 : 0)
                    border.width: tab.visualFocus ? 2 : 0
                    border.color: tab.palette.windowText
                }
                contentItem: RowLayout {
                    spacing: 4
                    Item { Layout.fillWidth: true }
                    Label {
                        visible: !bar.dense
                        text: "\ue7f4"
                        font.family: "Segoe Fluent Icons"
                        font.pixelSize: 14
                        Accessible.ignored: true
                    }
                    Label {
                        text: (tab.virtualOutput ? qsTr("虚拟 %1") : tab.modelData.primary ? qsTr("主屏 %1")
                                                                                       : qsTr("屏幕 %1")).arg(tab.number)
                        font.pixelSize: bar.dense ? 11 : 13
                        font.weight: tab.highlighted ? Font.DemiBold : Font.Normal
                        Accessible.ignored: true
                    }
                    Item { Layout.fillWidth: true }
                }
                Rectangle {
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: 20
                    height: 3
                    radius: 1.5
                    visible: tab.highlighted
                    color: tab.palette.highlight
                }
            }
        }
    }
    TitleBarButton {
        id: picker
        objectName: "screenPicker"
        visible: bar.overflow
        enabled: bar.editable
        compact: false
        text: {
            if (bar.current < 0) return qsTr("选屏")
            const screen = bar.screens[bar.current]
            return screen.slot >= 0 ? qsTr("虚拟 %1").arg(screen.number || screen.slot + 1) : bar.nameFor(screen)
        }
        hint: bar.current < 0 ? qsTr("选择远程屏幕") : qsTr("选择远程屏幕 · %1").arg(bar.nameFor(bar.screens[bar.current]))
        glyph: ""
        menu: ControlMenu {
            id: choices
            inputBridge: bar.bridge
            title: qsTr("远程屏幕")
            Instantiator {
                model: bar.screens
                delegate: bar.choiceDelegate
                onObjectAdded: (index, object) => choices.insertItem(index, object)
                onObjectRemoved: (index, object) => choices.removeItem(object)
            }
        }
    }
    TitleBarButton {
        objectName: "addVirtualDisplay"
        Layout.preferredWidth: bar.toolWidth
        enabled: bar.editable && !bar.unavailable
        compact: true
        text: qsTr("新建虚拟扩展屏")
        glyph: "M3 10 H17 M10 3 V17"
        Accessible.description: bar.unavailable
        hint: bar.unavailable ? qsTr("%1 · %2").arg(text).arg(bar.unavailable) : text
        onClicked: bar.configureRequested(true)
    }
    TitleBarButton {
        objectName: "replacePhysicalScreen"
        Layout.preferredWidth: bar.toolWidth
        visible: !bar.activeVirtual && !bar.unavailable
        enabled: bar.editable
        compact: true
        text: qsTr("转为虚拟屏")
        glyph: "M7 13 H2 V3 H16 V6 M10 9 H18 V17 H10 Z M4 16 H7 M13 6 L16 6 L16 3"
        Accessible.description: qsTr("仅停用当前物理屏的输出，其他屏幕保持不变")
        onClicked: bar.bridge.replacePhysicalScreen()
    }
    TitleBarButton {
        objectName: "editVirtualDisplay"
        Layout.preferredWidth: bar.toolWidth
        visible: bar.activeVirtual
        enabled: bar.editable
        compact: true
        text: qsTr("调整参数")
        glyph: "M4 13 L14 3 L17 6 L7 16 L3 17 Z M12 5 L15 8"
        onClicked: bar.configureRequested(false)
    }
    TitleBarButton {
        objectName: "removeVirtualDisplay"
        Layout.preferredWidth: bar.toolWidth
        visible: bar.activeVirtual && !bar.options.privacy
        enabled: bar.editable
        compact: true
        text: bar.replacement ? qsTr("还原物理屏") : qsTr("移除虚拟屏")
        glyph: bar.replacement ? "M8 3 L3 8 L8 13 M3 8 H12 Q17 8 17 13 Q17 17 12 17 H9"
                               : "M4 4 L16 16 M4 16 L16 4"
        Accessible.description: bar.options.removeNeedsSoftware ? bar.oddSizeHint : ""
        hint: bar.options.removeNeedsSoftware ? qsTr("%1 · %2").arg(text).arg(Accessible.description) : text
        onClicked: {
            if (bar.options.removeNeedsSoftware) ToolTip.show(bar.oddSizeHint, 5000)
            else bar.bridge.removeVirtualDisplay()
        }
    }
}
