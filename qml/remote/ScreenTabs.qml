pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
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
    readonly property bool editable: bridge.controlling && !bridge.videoSettingsPending
    readonly property string oddSizeHint: qsTr("目标屏幕宽高含奇数，请先关闭 4:4:4 和静止区域优先，选择软件编码。")
    readonly property bool overflow: row.width > width - actions.implicitWidth - add.implicitWidth - 2 * spacing
    signal configureRequested(bool extend)

    spacing: 2
    implicitHeight: Math.max(32, actions.implicitHeight)

    function reveal(index: int) {
        const tab = tabs.itemAt(index)
        if (!tab || !visible) return
        if (tab.x < strip.contentX) strip.contentX = tab.x
        else if (tab.x + tab.width > strip.contentX + strip.width)
            strip.contentX = tab.x + tab.width - strip.width
    }

    function revealCurrent() {
        reveal(current)
    }

    onScreensChanged: Qt.callLater(revealCurrent)
    onVisibleChanged: if (visible) Qt.callLater(revealCurrent)

    ToolButton {
        objectName: "previousScreenTabs"
        visible: bar.overflow
        enabled: !strip.atXBeginning
        text: "\ue76b"
        font.family: "Segoe Fluent Icons"
        Accessible.name: qsTr("向前滚动屏幕标签")
        onClicked: strip.contentX = Math.max(0, strip.contentX - strip.width)
    }
    Flickable {
        id: strip
        objectName: "screenTabStrip"
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.preferredWidth: row.width
        Layout.maximumWidth: row.width
        Layout.fillHeight: true
        clip: true
        contentWidth: row.width
        contentHeight: height
        boundsBehavior: Flickable.StopAtBounds
        Accessible.role: Accessible.PageTabList
        Accessible.name: qsTr("远程屏幕")
        onWidthChanged: Qt.callLater(bar.revealCurrent)
        Row {
            id: row
            spacing: 2
            Repeater {
                id: tabs
                model: bar.screens
                delegate: ToolButton {
                    id: tab
                    required property int index
                    required property var modelData
                    objectName: "screenTab" + index
                    height: strip.height
                    leftPadding: 12
                    rightPadding: 12
                    readonly property bool virtualOutput: modelData.slot >= 0
                    readonly property bool incompatible: virtualOutput && !bar.options.supportsOddSize
                        && (modelData.width % 2 !== 0 || modelData.height % 2 !== 0)
                    text: !modelData.number ? (modelData.primary ? qsTr("虚拟主屏 %1") : qsTr("虚拟屏 %1")).arg(modelData.slot + 1)
                          : virtualOutput ? (modelData.primary ? qsTr("主屏 %1 · 虚拟") : qsTr("屏幕 %1 · 虚拟")).arg(modelData.number)
                          : modelData.primary ? qsTr("主屏 %1").arg(modelData.number)
                          : qsTr("屏幕 %1").arg(modelData.number)
                    enabled: bar.editable && (!bar.options.privacy || modelData.current)
                    highlighted: modelData.current
                    font.weight: highlighted ? Font.DemiBold : Font.Normal
                    Accessible.role: Accessible.PageTab
                    Accessible.selected: highlighted
                    Accessible.name: text
                    Accessible.description: ToolTip.text
                    ToolTip.visible: hovered || visualFocus
                    ToolTip.delay: 350
                    ToolTip.text: incompatible ? bar.oddSizeHint
                                  : qsTr("%1 × %2 · %3 Hz").arg(modelData.width).arg(modelData.height)
                                    .arg(modelData.refreshMilliHz / 1000)
                    onVisualFocusChanged: if (visualFocus) bar.reveal(index)
                    Keys.onLeftPressed: if (index > 0) tabs.itemAt(index - 1).forceActiveFocus(Qt.BacktabFocusReason)
                    Keys.onRightPressed: if (index + 1 < tabs.count) tabs.itemAt(index + 1).forceActiveFocus(Qt.TabFocusReason)
                    onClicked: {
                        if (incompatible) ToolTip.show(ToolTip.text, 5000)
                        else if (!highlighted) bar.bridge.selectRemoteScreen(modelData.number, modelData.slot)
                    }
                    Rectangle {
                        anchors.bottom: parent.bottom
                        anchors.horizontalCenter: parent.horizontalCenter
                        width: parent.width - 20
                        height: 3
                        radius: 1.5
                        visible: tab.highlighted
                        color: tab.palette.highlight
                    }
                }
            }
        }
    }
    ToolButton {
        objectName: "nextScreenTabs"
        visible: bar.overflow
        enabled: !strip.atXEnd
        text: "\ue76c"
        font.family: "Segoe Fluent Icons"
        Accessible.name: qsTr("向后滚动屏幕标签")
        onClicked: strip.contentX = Math.min(strip.contentWidth - strip.width, strip.contentX + strip.width)
    }
    ToolButton {
        id: add
        objectName: "addVirtualDisplay"
        enabled: bar.editable && !bar.unavailable
        text: "\ue710"
        font.family: "Segoe Fluent Icons"
        font.pixelSize: 16
        Accessible.name: qsTr("新建虚拟扩展屏")
        Accessible.description: bar.unavailable
        ToolTip.visible: hovered || visualFocus
        ToolTip.text: Accessible.name
        onClicked: bar.configureRequested(true)
    }
    Item { Layout.fillWidth: true }
    RowLayout {
        id: actions
        spacing: 4
        Label {
            visible: !!bar.unavailable
            text: bar.unavailable
            rightPadding: 6
        }
        ToolButton {
            objectName: "replacePhysicalScreen"
            text: qsTr("转为虚拟屏")
            visible: !bar.activeVirtual && !bar.unavailable
            enabled: bar.editable
            Accessible.description: qsTr("仅停用当前物理屏的输出，其他屏幕保持不变")
            ToolTip.visible: hovered || visualFocus
            ToolTip.text: Accessible.description
            onClicked: bar.bridge.replacePhysicalScreen()
        }
        ToolButton {
            objectName: "editVirtualDisplay"
            visible: bar.activeVirtual
            enabled: bar.editable
            text: qsTr("调整参数")
            onClicked: bar.configureRequested(false)
        }
        ToolButton {
            objectName: "removeVirtualDisplay"
            visible: bar.activeVirtual && !bar.options.privacy
            enabled: bar.editable
            text: bar.replacement ? qsTr("还原物理屏") : qsTr("移除虚拟屏")
            Accessible.description: bar.options.removeNeedsSoftware ? bar.oddSizeHint : ""
            ToolTip.visible: !!bar.options.removeNeedsSoftware && (hovered || visualFocus)
            ToolTip.text: Accessible.description
            onClicked: {
                if (bar.options.removeNeedsSoftware) ToolTip.show(bar.oddSizeHint, 5000)
                else bar.bridge.removeVirtualDisplay()
            }
        }
    }
}
