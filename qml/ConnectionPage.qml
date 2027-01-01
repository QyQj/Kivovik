pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.FluentWinUI3
import QtQuick.Layouts

Rectangle {
    id: page
    required property QtObject bridge
    required property QtObject tray
    required property bool remoteVisible
    signal desktopRequested()

    property string section: "discovery"
    property string selectedId: ""
    readonly property var selected: selectedId ? bridge.trustedDevices.find(d => d.id === selectedId) ?? null : null
    readonly property bool activePeer: !!selected && bridge.connected && bridge.peerId === selectedId
    readonly property bool online: !!selected && bridge.devices.some(d => d.id === selectedId)
    readonly property bool wide: width >= 900
    readonly property bool narrow: width <= 640
    readonly property bool dark: palette.window.hslLightness < 0.5
    property bool collapsed: false
    readonly property int sidebarWidth: narrow ? 0 : wide && !collapsed ? 232 : 56
    color: dark ? "#202632" : "#ecf1f9"

    function navigate(destination: string, deviceId: string) {
        if (destination === "device") {
            navigation.expanded = true
            selectedId = deviceId
        }
        section = destination
        if (destination !== "device") selectedId = ""
        const view = content.contentItem as Flickable
        view.contentY = 0
        if (drawer.visible) {
            drawer.returnToPage = true
            drawer.close()
        } else {
            title.forceActiveFocus()
        }
    }

    function showDevice(deviceId: string) {
        navigate("device", deviceId)
    }

    onSelectedChanged: {
        if (!selected && section === "device") Qt.callLater(() => {
            if (!page.selected && page.section === "device") page.navigate("discovery", "")
        })
    }
    onWideChanged: {
        collapsed = false
        drawer.close()
    }
    onNarrowChanged: drawer.close()

    ConnectionApprovalDialog {
        bridge: page.bridge
        onAboutToShow: drawer.close()
    }

    Drawer {
        id: drawer
        objectName: "navigationDrawer"
        property bool returnToPage: false
        property Item trigger
        width: 232
        height: page.height
        padding: 0
        dragMargin: 0
        modal: true
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        background: Rectangle { color: page.color }
        onAboutToShow: returnToPage = false
        onOpened: navigation.focusToggle()
        onClosed: {
            if (returnToPage) title.forceActiveFocus()
            else if (page.narrow) menuButton.forceActiveFocus(Qt.TabFocusReason)
            else if (trigger && trigger.visible) trigger.forceActiveFocus(Qt.TabFocusReason)
            else navigation.focusToggle()
        }
    }

    MainNavigation {
        id: navigation
        objectName: "mainNavigation"
        parent: drawer.visible ? drawer.contentItem : page
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: parent.left
        anchors.margins: 8
        width: (drawer.visible || page.narrow ? drawer.width : page.sidebarWidth) - 16
        visible: !page.narrow || drawer.visible
        compact: !drawer.visible && page.sidebarWidth === 56
        section: page.section
        selectedId: page.selectedId
        bridge: page.bridge
        onNavigate: (section, deviceId) => page.navigate(section, deviceId)
        onToggleRequested: trigger => {
            if (drawer.visible) drawer.close()
            else if (page.wide) page.collapsed = !page.collapsed
            else {
                drawer.trigger = trigger
                drawer.open()
            }
        }
    }

    Rectangle {
        id: panel
        anchors.fill: parent
        anchors.leftMargin: page.sidebarWidth
        topLeftRadius: page.narrow ? 0 : 9
        color: page.dark ? "#292c32" : "#f6f7fa"
        border.color: page.dark ? "#16ffffff" : "#1a151d33"
        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 1
            spacing: 0
            Item { visible: session.progress; Layout.fillHeight: true }
            ConnectionSessionCard {
                id: session
                objectName: "currentSession"
                Layout.fillWidth: true
                Layout.alignment: Qt.AlignHCenter
                bridge: page.bridge
                selectedPeer: page.activePeer
                onDesktopRequested: page.desktopRequested()
                onDeviceRequested: deviceId => page.showDevice(deviceId)
            }
            Item { visible: session.progress; Layout.fillHeight: true }
            Label {
                Layout.fillWidth: true
                Layout.leftMargin: 24
                Layout.rightMargin: 24
                Layout.topMargin: 10
                objectName: "connectionNotice"
                visible: text.length > 0 && !session.progress
                text: page.bridge.statusText
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
            }
            ScrollView {
                id: content
                objectName: "pageContent"
                Layout.fillHeight: true
                Layout.fillWidth: true
                visible: !session.progress
                contentWidth: availableWidth
                contentHeight: body.y + body.implicitHeight + 18
                clip: true
                ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                ColumnLayout {
                    id: body
                    width: Math.min(984, content.availableWidth - (content.availableWidth < 656 ? 48 : 72))
                    x: (content.availableWidth - width) / 2
                    y: page.section === "settings" || session.visible ? 12 : 24
                    spacing: page.section === "settings" ? 10 : 20

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 10
                        ToolButton {
                            id: menuButton
                            objectName: "openNavigationButton"
                            visible: page.narrow
                            text: "\ue700"
                            font.family: "Segoe Fluent Icons"
                            font.pixelSize: 18
                            Accessible.name: qsTr("打开导航")
                            ToolTip.text: Accessible.name
                            ToolTip.visible: hovered || visualFocus
                            onClicked: drawer.open()
                        }
                        Label {
                            id: title
                            objectName: "pageTitle"
                            Layout.fillWidth: true
                            text: page.section === "settings" ? qsTr("设置") : page.selected?.name ?? qsTr("发现")
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font.pointSize: 20
                            font.weight: Font.DemiBold
                            Accessible.role: Accessible.Heading
                            ToolTip.visible: truncated && titleHover.hovered
                            ToolTip.text: text
                            HoverHandler { id: titleHover }
                        }
                        Label {
                            objectName: "applicationVersion"
                            visible: page.section === "settings"
                            text: qsTr("v%1").arg(Qt.application.version)
                            opacity: 0.72
                        }
                        Button {
                            visible: !page.tray.available
                            text: qsTr("退出 Kivovik")
                            onClicked: page.tray.quit()
                        }
                        Label {
                            objectName: "deviceStatus"
                            visible: !!page.selected
                            text: page.activePeer ? (page.bridge.recoveryStage ? qsTr("恢复中")
                                : page.bridge.controlling ? qsTr("已连接") : qsTr("正在控制本机"))
                                : page.online ? qsTr("在线") : qsTr("未发现")
                            color: page.activePeer ? palette.accent : !page.online ? palette.text
                                 : page.dark ? "#70df9f" : "#107c41"
                        }
                        Button {
                            objectName: "deviceDesktopButton"
                            visible: page.activePeer && page.bridge.controlling
                            text: qsTr("打开桌面")
                            highlighted: true
                            onClicked: page.desktopRequested()
                        }
                        Button {
                            objectName: "deviceConnectButton"
                            visible: !!page.selected && !page.bridge.recoveryStage
                            text: page.activePeer ? qsTr("断开连接") : qsTr("连接")
                            highlighted: !page.activePeer
                            enabled: page.activePeer || (page.online && !page.bridge.busy)
                            onClicked: {
                                if (page.activePeer) page.bridge.disconnectSession()
                                else page.bridge.connectPairedDevice(page.selectedId)
                            }
                        }
                    }

                    DiscoveryPage {
                        Layout.fillWidth: true
                        visible: page.section === "discovery"
                        bridge: page.bridge
                        onDeviceRequested: deviceId => page.showDevice(deviceId)
                        onDesktopRequested: page.desktopRequested()
                    }
                    DeviceDetails {
                        Layout.fillWidth: true
                        visible: page.section === "device" && !!page.selected
                        bridge: page.bridge
                        device: page.selected
                        online: page.online
                        remoteVisible: page.remoteVisible
                    }
                    SettingsPage {
                        Layout.fillWidth: true
                        visible: page.section === "settings"
                        bridge: page.bridge
                    }
                }
            }
        }
    }
}
