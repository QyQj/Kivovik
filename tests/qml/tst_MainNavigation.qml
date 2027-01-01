pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls
import QtTest
import "../../qml"

Item {
    id: root
    width: 1000
    height: 650
    readonly property string first: "aa11bb22" + "1".repeat(56)
    readonly property string second: "aa11bb22" + "2".repeat(56)
    Rectangle { id: surface; implicitWidth: 256; implicitHeight: 144; color: "#005599" }

    Component {
        id: pageComponent
        ConnectionPage {
            width: root.width
            height: root.height
            remoteVisible: true
            tray: QtObject { property bool available: true }
            bridge: QtObject {
                property string computerName: "Controller"
                property string initialAddress: ""
                property string statusText: ""
                property string discoveryText: ""
                property string approvalText: "请核对配对码。"
                property bool connected: false
                property bool controlling: false
                property bool connecting: false
                property bool pairing: false
                property bool authorizing: false
                property bool startupPending: false
                readonly property bool busy: connected || connecting || pairing || authorizing || startupPending
                property string peerName: "远端电脑"
                property string peerId: ""
                property string pairingCode: "0012ABCD"
                property string recoveryStage: ""
                property bool previewAvailable: false
                property bool screenChangePending: false
                property var videoOptions: ({})
                property QtObject desktopItem: QtObject {
                    property int implicitWidth: 3840
                    property int implicitHeight: 2160
                    property var pending
                    property size requestedSize
                    property int requests: 0
                    function grabToImage(done, size) {
                        requestedSize = size
                        requests++
                        pending = done
                        return true
                    }
                }
                property var devices: [{id: root.first, name: "工作室主机", service: "studio"},
                                       {id: "", name: "工作室主机", service: "visitor"}]
                property var trustedDevices: [{id: root.first, name: "工作室主机", allowed: true},
                                              {id: root.second, name: "工作室主机", allowed: false}]
                property bool startupEnabled: false
                property bool listening: false
                property bool unattendedEnabled: false
                property bool allowDecodeSkipping: true
                property bool allowRenderSkipping: true
                property string statusPlacement: "title"
                property int shortcutMode: 0
                property var request: []
                function connectPairedDevice(id) { request = ["paired", id] }
                function connectDevice(service) { request = ["service", service] }
                function connectAddress(address) { request = ["address", address] }
                function revoke(id) { request = ["revoke", id] }
                function forget(id) { request = ["forget", id] }
                function confirmPairing(value) { request = ["pair", value]; pairing = false }
                function authorize(value) { request = ["authorize", value]; authorizing = false }
                function disconnectSession() { request = ["disconnect"] }
                function retryConnection() { request = ["retry"] }
                function setStartup(value) { startupEnabled = value }
                function setListening(value) { listening = value; if (!value) unattendedEnabled = false }
                function setUnattended(value) { unattendedEnabled = value }
            }
        }
    }
    SignalSpy { id: desktopSpy; signalName: "desktopRequested" }

    TestCase {
        name: "MainNavigation"
        when: windowShown
        property var page
        property var bridge
        function init() {
            page = createTemporaryObject(pageComponent, root)
            verify(!!page, "Component exists")
            bridge = page.bridge
            verify(waitForRendering(page))
        }
        function item(name) {
            const found = findChild(page, name)
            verify(!!found, "Object exists")
            return found
        }
        function controlPeer() {
            bridge.peerId = root.first
            bridge.controlling = true
            bridge.connected = true
            bridge.previewAvailable = true
            mouseClick(item("pairedDevice_" + root.first))
            tryCompare(page, "section", "device")
        }
        function test_browseAndConnect() {
            compare(page.section, "discovery")
            compare(item("nearbyDevice_visitor").enabled, false)
            mouseClick(item("connectNearby_studio"))
            tryCompare(bridge, "request", ["paired", root.first])
            bridge.request = []
            mouseClick(item("nearbyDevice_studio"))
            tryCompare(item("deviceIdentity"), "value", root.first)
            compare(item("deviceConnectButton").enabled, true)
            compare(bridge.request, [])
            mouseClick(item("pairedDevice_" + root.second))
            tryCompare(item("deviceIdentity"), "value", root.second)
            compare(item("deviceStatus").text, qsTr("未发现"))
            compare(item("deviceConnectButton").enabled, false)
            compare(bridge.request, [])
            bridge.devices = [{id: root.second, name: "别名", service: "other"}]
            tryCompare(item("deviceConnectButton"), "enabled", true)
            verify(waitForRendering(page))
            mouseClick(item("deviceConnectButton"))
            tryCompare(bridge, "request", ["paired", root.second])
            bridge.trustedDevices = [bridge.trustedDevices[0]]
            tryCompare(page, "section", "discovery")
            mouseClick(item("connectNearby_other"))
            tryCompare(bridge, "request", ["service", "other"])
        }
        function test_addressAndProgress() {
            const field = item("addressField")
            field.text = "   "
            compare(item("connectButton").enabled, false)
            field.text = "127.0.0.1"
            field.forceActiveFocus()
            keyClick(Qt.Key_Return)
            tryCompare(bridge, "request", ["address", field.text])
            bridge.statusText = "等待对端确认身份…"
            bridge.connecting = true
            tryCompare(item("connectionProgress"), "text", bridge.statusText)
            compare(field.enabled, false)
            const cancel = item("cancelConnectionButton")
            tryVerify(() => Math.abs(cancel.mapToItem(page, cancel.width / 2, 0).x
                                     - (page.width + page.sidebarWidth) / 2) <= 1)
            mouseClick(cancel)
            tryCompare(bridge, "request", ["disconnect"])
            bridge.connecting = false
            tryCompare(field, "enabled", true)
        }
        function test_navigationWidths() {
            const nav = item("mainNavigation")
            const drawer = item("navigationDrawer")
            mouseClick(item("navigationToggle"))
            tryCompare(nav, "compact", true)
            verify(waitForRendering(page))
            mouseClick(item("pairedGroupButton"))
            tryCompare(nav, "compact", false)
            mouseClick(item("pairedDevice_" + root.second))
            tryCompare(page, "selectedId", root.second)
            page.width = 899
            tryCompare(nav, "compact", true)
            const group = item("pairedGroupButton")
            group.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(drawer, "opened", true)
            keyClick(Qt.Key_Escape)
            tryCompare(drawer, "visible", false)
            tryCompare(group, "activeFocus", true)
            page.width = 560
            page.height = 490
            tryCompare(nav, "visible", false)
            const menu = item("openNavigationButton")
            verify(waitForRendering(page))
            mouseClick(menu)
            tryCompare(drawer, "opened", true)
            mouseClick(item("settingsButton"))
            tryCompare(drawer, "visible", false)
            tryCompare(item("startupSwitch"), "visible", true)
            compare(page.section, "settings")
            verify(item("pageContent").contentHeight > item("pageContent").height)
        }
        function test_settings() {
            mouseClick(item("settingsButton"))
            tryCompare(page, "section", "settings")
            mouseClick(item("listenSwitch"))
            tryCompare(bridge, "listening", true)
            mouseClick(item("unattendedSwitch"))
            tryCompare(bridge, "unattendedEnabled", true)
            mouseClick(item("listenSwitch"))
            tryCompare(item("unattendedSwitch"), "checked", false)
            bridge.statusPlacement = "floating"
            const placement = item("statusPlacementBox")
            tryCompare(placement, "displayText", qsTr("悬浮条"))
            placement.forceActiveFocus()
            keyClick(Qt.Key_Down)
            tryCompare(bridge, "statusPlacement", "bottom")
            bridge.statusPlacement = "title"
            tryCompare(placement, "displayText", qsTr("标题栏"))
            mouseClick(item("decodeSkippingSwitch"))
            tryCompare(bridge, "allowDecodeSkipping", false)
            mouseClick(item("renderSkippingSwitch"))
            tryCompare(bridge, "allowRenderSkipping", false)
        }
        function test_previewGuards() {
            const capture = bridge.desktopItem
            const preview = item("desktopPreview")
            controlPeer()
            tryCompare(capture, "requests", 1)
            compare(capture.requestedSize, Qt.size(512, 288))
            preview.refresh()
            compare(capture.requests, 1)
            mouseClick(item("pairedDevice_" + root.second))
            tryCompare(preview, "eligible", false)
            mouseClick(item("pairedDevice_" + root.first))
            tryCompare(preview, "eligible", true)
            capture.pending({url: Qt.resolvedUrl("../../qml/DeviceMonitor.svg")})
            compare(preview.frame, null)
            preview.refresh()
            capture.pending({url: Qt.resolvedUrl("../../qml/DeviceMonitor.svg")})
            tryCompare(item("desktopThumbnail"), "status", Image.Ready)
            bridge.videoOptions = {signInDesktop: true}
            tryCompare(preview, "frame", null)
            compare(preview.eligible, false)
            bridge.previewAvailable = false
            bridge.videoOptions = {}
            compare(preview.eligible, false)
            bridge.previewAvailable = true
            tryCompare(preview, "eligible", true)
            bridge.screenChangePending = true
            compare(preview.eligible, false)
            bridge.screenChangePending = false
            bridge.recoveryStage = "waiting"
            compare(preview.eligible, false)
            bridge.recoveryStage = ""
            bridge.controlling = false
            compare(preview.eligible, false)
            bridge.controlling = true
            page.remoteVisible = false
            compare(preview.eligible, false)
            page.remoteVisible = true
            page.visible = false
            compare(preview.eligible, false)
            page.visible = true
            bridge.connected = false
            compare(preview.eligible, false)
        }
        function test_desktopImage() {
            bridge.desktopItem = surface
            controlPeer()
            const thumbnail = item("desktopThumbnail")
            tryCompare(thumbnail, "status", Image.Ready)
            compare(thumbnail.sourceSize, Qt.size(256, 144))
            mouseClick(item("settingsButton"))
            tryCompare(thumbnail, "visible", false)
            tryCompare(item("desktopPreview"), "frame", null)
            desktopSpy.target = page
            desktopSpy.clear()
            verify(waitForRendering(page))
            mouseClick(item("openDesktopButton"))
            tryCompare(desktopSpy, "count", 1)
            compare(bridge.request, [])
        }
        function test_approvalAndRecovery() {
            const dialog = item("approvalDialog")
            bridge.pairing = true
            tryCompare(dialog, "opened", true)
            compare(item("pairingCode").text, bridge.pairingCode)
            mouseClick(item("acceptApproval"))
            tryCompare(bridge, "request", ["pair", true])
            tryCompare(dialog, "visible", false)
            bridge.authorizing = true
            tryCompare(dialog, "opened", true)
            keyClick(Qt.Key_Escape)
            tryCompare(bridge, "request", ["authorize", false])
            tryCompare(dialog, "visible", false)
            bridge.authorizing = true
            tryCompare(dialog, "opened", true)
            mouseClick(item("acceptApproval"))
            tryCompare(bridge, "request", ["authorize", true])
            tryCompare(dialog, "visible", false)
            bridge.connected = true
            tryCompare(item("sessionState"), "text", qsTr("正在控制本机"))
            bridge.recoveryStage = "expired"
            tryCompare(item("retryConnectionButton"), "visible", true)
            verify(waitForRendering(page))
            mouseClick(item("retryConnectionButton"))
            tryCompare(bridge, "request", ["retry"])
        }
    }
}
