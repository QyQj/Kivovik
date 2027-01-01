import QtQuick
import QtQuick.Controls
import QtTest

Item {
    id: root
    width: 1100
    height: 720

    QtObject {
        id: tray
        property bool available: true
        property bool exiting: false
        property bool active: false
        property bool sharing: false
        signal restoreRequested()
        signal disconnectRequested()
        signal maintenanceRequested()
        function updateStatus(connected, hosting) {
            active = connected
            sharing = hosting
        }
        function quit() { exiting = true }
    }
    QtObject {
        id: bridge
        property bool connected: false
        property bool connecting: false
        property string approvalText: ""
        property string peerId: ""
        property bool previewAvailable: false
        property string statusPlacement: "title"
        property int actionLabelMode: 0
        property string displayedVideoFormat: ""
        function requestAudio(value) { audioRequested = value }
        property bool controlling: false
        property string recoveryStage: ""
        property int reconnectAttempts: 0
        property int recoverySeconds: 57
        function retryConnection() { recoveryStage = "reconnecting" }
        property bool capturing: false
        property bool inputEngaged: false
        property bool gameMouse: false
        property string mouseBackend: ""
        property bool pairing: false
        property bool authorizing: false
        property bool listening: false
        property bool startupEnabled: false
        property bool unattendedEnabled: false
        property bool refuseUnattended: false
        function setUnattended(value) { if (!refuseUnattended) unattendedEnabled = value }
        property bool startupPending: false
        function setStartup(value) { if (!refuseStartup) startupEnabled = value }
        property bool refuseStartup: false
        property bool refuseListening: false
        function setListening(value) {
            if (refuseListening) return
            listening = value
            if (!value) unattendedEnabled = false
        }
        property bool audioPlaying: false
        property bool mouseActive: false
        property bool keyboardActive: false
        property bool audioAllowed: false
        property bool audioRequested: false
        property string audioStatus: ""
        property bool adaptiveAudio: false
        property int audioPreference: 1
        property bool busy: connected || connecting || pairing || authorizing
        property bool allowDecodeSkipping: true
        property bool allowRenderSkipping: true
        property bool videoSettingsPending: false
        property bool screenChangePending: false
        property string computerName: "本机"
        property string peerName: "测试设备"
        property string pairingCode: "12345678"
        property string initialAddress: ""
        property string discoveryText: ""
        property string statusText: ""
        readonly property Item desktopItem: Item {}
        property string desktopStats: ""
        property int connectionSeconds: 0
        property real controlRttMs: -1
        property real rttVariationMs: -1
        property real videoLossPercent: -1
        property int bandwidthDeficitPercent: 0
        property int codecFrameRate: 0
        property real peakEncodeMs: 0
        property real peakDecodeMs: 0
        property string desktopMessage: ""
        property string desktopLoadingStage: "display"
        property string inputNotice: ""
        property string streamDiagnostic: ""
        property string videoSettingsNotice: ""
        property int preferredMouseMode: 0
        property int gameTurnMode: 3
        property bool cursorTurnAvailable: true
        property bool rawTurnAvailable: true
        property int cursorRendering: 0
        property int gameMouseSpeedPercent: 100
        property int shortcutMode: 0
        property var videoRequest: []
        function changeVideoBitrate(value, custom) { videoRequest = ["bitrate", value, custom] }
        function changeVideoFrameRate(value) { videoRequest = ["fps", value] }
        function changeVideoResolution(width, height) { videoRequest = ["resolution", width, height] }
        function changeVirtualDisplay(width, height, milliHz, bits, hdr, privacy) {
            videoRequest = ["virtual", width, height, milliHz, bits, hdr, privacy]
        }
        function selectRemoteScreen(number, slot) { videoRequest = ["select", number, slot] }
        function replacePhysicalScreen() { videoRequest = ["replace"] }
        function removeVirtualDisplay() { videoRequest = ["remove"] }
        function addVirtualDisplay(width, height, milliHz, bits, hdr, privacy) {
            videoRequest = ["add", width, height, milliHz, bits, hdr, privacy]
        }
        property int disconnects: 0
        property int maintenanceRequests: 0
        property int releases: 0
        property int resumes: 0
        property bool minimized: false
        property var devices: []
        property var trustedDevices: []
        property var videoOptions: ({
            codecs: [], resolutions: [], codec: 0, capture: 0, display: "", preference: 0,
            frameRate: 60, bitrateMbps: 12, minFrameRate: 15, maxFrameRate: 144, canSelectFrameRate: true,
            chroma444: false, roiEnabled: false, videoEncrypted: true,
            allowEncodeSkipping: true, canSelectEncodeSkipping: true,
            canSelectChroma444: false, canUseAmfRoi: false,
            canRenderLocalCursor: true, canUseDxgi: false, canSelectVideoEncryption: true
        })
        property bool fileDragAvailable: false
        property QtObject files: QtObject {
            property var preview: []
            property var dragEvents: []
            function previewDrag(path, count, x, y) { preview = [path, count, x, y] }
            function beginDragOut(x, y) {
                dragEvents.push(bridge.capturing && x === 0 && y > 0 ? "begin" : "late")
                return true
            }
            function finishDragOut(drop) { dragEvents.push(drop ? "drop" : "cancel") }
            property bool opening: false
            property string directNotice: ""
            property int limitMbps: 0
            property var dropped: []
            signal desktopFiles(var paths, real x, real y)
            function observeDesktopDrop(window, pane) {}
            function dropFiles(paths, x, y) { dropped = [paths[0], x, y] }
            property var targetWindow: null
            property bool busy: false
            property var task: ({})
            property var localLocations: ({})
            property var remoteLocations: ({})
            property string localPath: ""
            property string remotePath: ""
            property string error: ""
            property var local: []
            property var remote: []
            signal externalFiles(var paths)
            signal uploaded()
            function observeDrop(window, pane) {}
            function openWindow(window) {
                targetWindow = window
                window.showNormal()
            }
            function listLocal(path) {}
            function listRemote(path) {}
            function reset() {}
        }
        property int fits: 0
        property int fitTitleHeight: 0
        function fitRemoteWindow(window, titleHeight) {
            fits++
            fitTitleHeight = titleHeight
        }
        signal statusChanged()
        signal rateWarning(real targetMbps, int limitMbps)
        signal inputReleased()
        signal toggleFullScreenRequested()
        property Item inputArea
        property int moves: 0
        property int clicks: 0
        property point lastPointer
        property point releasePosition
        property point wheelPosition
        property point wheelDelta
        function wheel(vertical, horizontal) {
            wheelPosition = lastPointer
            wheelDelta = Qt.point(horizontal, vertical)
        }
        function pointer(x, y) {
            moves++
            lastPointer = Qt.point(x, y)
        }
        function button(value, down) {
            if (down) clicks++
            else releasePosition = lastPointer
        }
        property Item titleLabel
        property Item maximizeButton
        function observeDisplay(window, area, drag, maximize) {
            inputArea = area
            titleLabel = drag
            maximizeButton = maximize
        }
        function enterSurface() {
            inputEngaged = true
            resumes++
        }
        function release() {
            capturing = inputEngaged = false
            releases++
        }
        function disconnectSession() { disconnects++ }
        function prepareUpgrade() { maintenanceRequests++ }
        function setRemoteMinimized(value) { minimized = value }
        function toggleFullScreen(window) {
            if (window.visibility === Window.FullScreen)
                window.showMaximized()
            else
                window.showFullScreen()
        }
    }

    TestCase {
        name: "ApplicationWindows"
        when: windowShown
        property var main
        property var remote
        function init() {
            bridge.connected = false
            bridge.connecting = false
            bridge.peerId = bridge.approvalText = bridge.displayedVideoFormat = ""
            bridge.previewAvailable = false
            bridge.actionLabelMode = 0
            bridge.statusPlacement = "title"
            bridge.audioAllowed = bridge.audioRequested = false
            bridge.controlling = false
            bridge.fileDragAvailable = false
            bridge.files.preview = []
            bridge.files.dropped = []
            bridge.files.dragEvents = []
            bridge.capturing = bridge.inputEngaged = false
            bridge.listening = bridge.refuseListening = false
            bridge.unattendedEnabled = bridge.refuseUnattended = false
            bridge.startupEnabled = bridge.startupPending = bridge.refuseStartup = false
            bridge.statusText = ""
            bridge.desktopItem.implicitWidth = bridge.desktopItem.implicitHeight = 0
            bridge.desktopMessage = ""
            bridge.desktopLoadingStage = "display"
            bridge.desktopStats = ""
            bridge.audioPlaying = bridge.mouseActive = bridge.keyboardActive = false
            bridge.connectionSeconds = 0
            bridge.controlRttMs = bridge.rttVariationMs = bridge.videoLossPercent = -1
            bridge.bandwidthDeficitPercent = bridge.codecFrameRate = 0
            bridge.peakEncodeMs = bridge.peakDecodeMs = 0
            bridge.fits = bridge.fitTitleHeight = 0
            bridge.recoveryStage = ""
            bridge.pairing = bridge.authorizing = bridge.gameMouse = false
            bridge.mouseBackend = ""
            bridge.disconnects = bridge.releases = bridge.resumes = 0
            tray.available = true
            tray.exiting = false
            const factory = Qt.createComponent(Qt.resolvedUrl("../../qml/Main.qml"))
            verify(factory.status === Component.Ready, factory.errorString())
            main = factory.createObject(null, {appBridge: bridge, systemTray: tray})
            verify(!!main, factory.errorString())
            factory.destroy()
            remote = findChild(main, "remoteWindow")
            verify(!!remote, "Remote window loaded")
            tryCompare(main, "visible", true)
        }
        function cleanup() {
            if (main) main.destroy()
            main = null
            remote = null
        }
        function connectAs(controller) {
            bridge.controlling = controller
            bridge.connected = true
            bridge.statusChanged()
            tryCompare(main, "visibility", Window.Minimized)
            compare(tray.active, true)
            compare(tray.sharing, !controller)
        }
        function openSettings() {
            const settings = findChild(main, "settingsButton")
            verify(!!settings)
            mouseClick(settings)
            tryVerify(() => findChild(main, "listenSwitch")?.visible === true)
        }
        function test_applicationVersion() {
            openSettings()
            const version = findChild(main, "applicationVersion")
            verify(!!version, "Object exists")
            const original = Qt.application.version
            try {
                Qt.application.version = "1.2.34"
                tryCompare(version, "text", qsTr("v1.2.34"))
                tryCompare(version, "visible", true)
                Qt.application.version = "1.2.35-preview.1"
                tryCompare(version, "text", qsTr("v1.2.35-preview.1"))
            } finally {
                Qt.application.version = original
            }
        }
        function test_startupOnConnectionPage() {
            openSettings()
            const control = findChild(main, "startupSwitch")
            const listening = findChild(main, "listenSwitch")
            verify(!!control && !!listening)
            verify(control.Accessible.description.includes("托盘"))
            bridge.refuseStartup = true
            mouseClick(control)
            tryCompare(control, "checked", false)
            bridge.refuseStartup = false
            mouseClick(control)
            tryCompare(control, "checked", true)
            compare(listening.checked, false)
            bridge.startupPending = true
            tryCompare(listening, "enabled", false)
            tryCompare(control, "enabled", false)
            bridge.startupPending = false
            for (let i = 0; i < 3; ++i) {
                mouseClick(listening)
                tryCompare(listening, "checked", true)
                mouseClick(listening)
                tryCompare(listening, "checked", false)
                compare(control.checked, true)
            }
            mouseClick(listening)
            tryCompare(listening, "checked", true)
            mouseClick(control)
            tryCompare(control, "checked", false)
            compare(bridge.listening, true)
            bridge.listening = false
        }
        function test_unattendedIndependentOfStartup() {
            openSettings()
            const control = findChild(main, "startupSwitch")
            const listening = findChild(main, "listenSwitch")
            const unattended = findChild(main, "unattendedSwitch")
            verify(!!unattended)
            compare(unattended.enabled, false)
            mouseClick(listening)
            tryCompare(unattended, "enabled", true)
            compare(unattended.checked, false)
            bridge.refuseUnattended = true
            mouseClick(unattended)
            tryCompare(unattended, "checked", false)
            bridge.refuseUnattended = false
            mouseClick(unattended)
            tryCompare(unattended, "checked", true)
            compare(control.checked, false)
            mouseClick(control)
            tryCompare(control, "checked", true)
            compare(unattended.checked, true)
            bridge.startupPending = true
            tryCompare(unattended, "enabled", false)
            bridge.startupPending = false
            mouseClick(unattended)
            tryCompare(unattended, "checked", false)
            compare(listening.checked, true)
            mouseClick(unattended)
            mouseClick(listening)
            tryCompare(unattended, "checked", false)
            compare(unattended.enabled, false)
            compare(control.checked, true)
            mouseClick(listening)
            compare(unattended.checked, false)
        }
        function test_startupSwitchesAtMinimumWidth() {
            openSettings()
            verify(waitForRendering(main.contentItem))
            main.width = main.minimumWidth
            tryCompare(main.contentItem, "width", main.minimumWidth)
            const startup = findChild(main, "startupSwitch")
            const listening = findChild(main, "listenSwitch")
            const unattended = findChild(main, "unattendedSwitch")
            tryVerify(() => {
                for (const item of [startup, listening, unattended]) {
                    const left = item.mapToItem(main.contentItem, 0, 0).x
                    if (left < 0 || left + item.width > main.width) return false
                }
                const rows = [startup, listening, unattended].map(item => item.mapToItem(main.contentItem, 0, 0).y)
                rows.sort((a, b) => a - b)
                return rows[1] - rows[0] >= listening.height && rows[2] - rows[1] >= unattended.height
            })
        }
        function test_rejectedListening() {
            openSettings()
            const control = findChild(main, "listenSwitch")
            verify(!!control, "Object exists")
            bridge.refuseListening = true
            mouseClick(control)
            tryCompare(control, "checked", false)
            bridge.listening = true
            tryCompare(control, "checked", true)
            mouseClick(control)
            tryCompare(control, "checked", true)
            bridge.refuseListening = false
            mouseClick(control)
            tryCompare(bridge, "listening", false)
        }
        function test_hostConnectionPage() {
            bridge.listening = true
            verify(!findChild(main, "shareSystemAudio"))
            const session = findChild(main, "currentSession")
            const notice = findChild(main, "connectionNotice")
            bridge.statusText = "连接失败"
            tryCompare(notice, "visible", true)
            compare(notice.text, bridge.statusText)
            compare(session.visible, false)

            bridge.statusText = ""
            connectAs(false)
            tray.restoreRequested()
            tryCompare(main, "visibility", Window.Windowed)
            tryCompare(session, "visible", true)
            compare(notice.visible, false)
            verify(!findChild(main, "shareSystemAudio"))
        }
        function test_desktopLoading() {
            connectAs(true)
            const spinner = findChild(remote, "desktopLoadingIndicator")
            const label = findChild(remote, "desktopLoadingText")
            const drop = findChild(remote, "remoteFileDrop")
            verify(!!spinner && !!label && !!drop, "Object exists")
            tryCompare(spinner, "running", true)
            compare(label.visible, true)
            compare(label.text, qsTr("正在初始化显示设备…"))
            compare(drop.enabled, false)
            remote.showMinimized()
            tryCompare(spinner, "running", false)
            remote.showMaximized()
            tryCompare(spinner, "running", true)
            for (const [stage, message] of [
                ["decoders", qsTr("正在检测本机解码能力…")],
                ["channel", qsTr("正在建立视频通道…")],
                ["negotiate", qsTr("正在协商画面格式…")],
                ["settings", qsTr("正在应用画面设置…")],
                ["wait", qsTr("正在等待远端画面…")],
                ["receive", qsTr("正在接收远端画面…")],
                ["decode", qsTr("正在解码远端画面…")],
                ["present", qsTr("正在显示远端画面…")]
            ]) {
                bridge.desktopLoadingStage = stage
                compare(label.text, message)
                compare(spinner.running, true)
            }
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            tryCompare(label, "visible", false)
            compare(spinner.running, false)
            tryCompare(drop, "enabled", true)
        }
        function test_desktopGeometry() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            const frame = bridge.desktopItem
            const area = bridge.inputArea
            const drop = findChild(remote, "remoteFileDrop")
            verify(!!frame.parent && !!area && !!drop, "Desktop item, pointer and drop target are attached")
            for (const size of [Qt.size(1920, 1080), Qt.size(720, 1280), Qt.size(2560, 1080)]) {
                frame.implicitWidth = size.width
                frame.implicitHeight = size.height
                tryVerify(() => area.enabled && area.width > 0 && area.height > 0)
                const topLeft = frame.mapToItem(area, 0, 0)
                const bottomRight = frame.mapToItem(area, frame.width, frame.height)
                fuzzyCompare(topLeft.x, 0, 0.01)
                fuzzyCompare(topLeft.y, 0, 0.01)
                fuzzyCompare(bottomRight.x, area.width, 0.01)
                fuzzyCompare(bottomRight.y, area.height, 0.01)
                fuzzyCompare(area.width / area.height, size.width / size.height, 0.001)
                compare(drop.width, area.width)
                compare(drop.height, area.height)
            }
            frame.implicitWidth = frame.implicitHeight = 0
            tryCompare(area, "enabled", false)
            compare(drop.enabled, false)
            compare(area.width, 0)
        }
        function test_desktopLoadingErrorAndRecovery() {
            connectAs(true)
            const spinner = findChild(remote, "desktopLoadingIndicator")
            const label = findChild(remote, "desktopLoadingText")
            verify(!!spinner && !!label, "Object exists")
            tryCompare(spinner, "running", true)
            bridge.desktopMessage = qsTr("远端画面暂不可用。")
            compare(label.text, bridge.desktopMessage)
            compare(label.visible, true)
            compare(spinner.running, false)
            bridge.desktopMessage = ""
            compare(spinner.running, true)
            bridge.recoveryStage = "waiting"
            bridge.statusChanged()
            compare(label.visible, false)
            compare(spinner.running, false)
            bridge.recoveryStage = ""
            bridge.controlling = bridge.connected = false
            bridge.statusChanged()
            tryCompare(remote, "visible", false)
            compare(spinner.running, false)
        }
        function openDisplayMenu(center) {
            for (let i = 0; i < center.count; ++i) {
                const displays = center.menuAt(i)
                if (displays?.objectName !== "screenAndPrivacy") continue
                mouseClick(center.itemAt(i))
                tryCompare(displays, "opened", true)
                return displays
            }
            fail("Missing screen and privacy menu")
        }
        function test_virtualDisplayAndSignIn() {
            connectAs(true)
            const original = bridge.videoOptions
            const center = findChild(remote, "controlCenterMenu")
            const option = findChild(center, "virtualDisplaySettings")
            const files = findChild(remote, "fileTransferButton")
            const drop = findChild(remote, "remoteFileDrop")
            verify(!!option && !!files && !!drop)
            try {
                bridge.videoOptions = Object.assign({}, original, {
                    codecs: [{label: "H.264", value: 0, hardware: true, software: true}],
                    canUseVirtualDisplay: true, width: 2026, height: 1140, refreshMilliHz: 73500
                })
                tryCompare(option, "enabled", true)
                mouseClick(findChild(remote, "controlCenterButton"))
                tryCompare(center, "opened", true)
                openDisplayMenu(center)
                mouseClick(option)
                const loader = findChild(remote, "virtualDisplayLoader")
                const dialog = loader.item
                verify(!!dialog, "Open the virtual display dialog from the control center")
                tryCompare(dialog, "opened", true)
                mouseClick(findChild(dialog, "virtualPrivacy"))
                mouseClick(findChild(dialog, "applyVirtualDisplay"))
                tryCompare(remote, "controlCenterVisible", false)
                compare(bridge.videoRequest, ["virtual", 2026, 1140, 73500, 8, false, true])

                mouseClick(findChild(remote, "controlCenterButton"))
                tryCompare(center, "opened", true)
                openDisplayMenu(center)
                mouseClick(option)
                const loginDialog = loader.item
                tryCompare(loginDialog, "opened", true)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {signInDesktop: true})
                compare(loader.item, loginDialog)
                compare(loginDialog.opened, true)
                compare(option.enabled, true)
                bridge.videoRequest = []
                mouseClick(findChild(loginDialog, "applyVirtualDisplay"))
                compare(bridge.videoRequest, ["virtual", 2026, 1140, 73500, 8, false, false])
                tryCompare(remote, "controlCenterVisible", false)
                mouseClick(findChild(remote, "controlCenterButton"))
                tryCompare(center, "opened", true)
                openDisplayMenu(center)
                mouseClick(option)
                tryCompare(loader.item, "opened", true)
                loader.item.close()
                tryCompare(remote, "controlCenterVisible", false)
                compare(center.settingsAvailable, true)
                compare(findChild(remote, "bitrateButton").enabled, true)
                compare(files.enabled, false)
                const label = findChild(remote, "desktopLoadingText")
                bridge.desktopLoadingStage = "negotiate"
                compare(label.text, qsTr("正在协商画面格式…"))
                bridge.desktopItem.implicitWidth = 1920
                bridge.desktopItem.implicitHeight = 1080
                tryCompare(bridge.inputArea, "enabled", true)
                compare(drop.enabled, false)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {signInDesktop: false})
                tryCompare(files, "enabled", true)
                tryCompare(drop, "enabled", true)
            } finally {
                bridge.videoOptions = original
                bridge.videoRequest = []
            }
        }
        function test_screenTabs_data() {
            return [{tag: "minimum", fullScreen: false}, {tag: "fullscreen", fullScreen: true}]
        }
        function test_screenTabs(data) {
            connectAs(true)
            tryCompare(remote, "active", true)
            const original = bridge.videoOptions
            const tabs = findChild(remote, "screenTabs")
            const plus = findChild(remote, "addVirtualDisplay")
            const replace = findChild(remote, "replacePhysicalScreen")
            const edit = findChild(remote, "editVirtualDisplay")
            const remove = findChild(remote, "removeVirtualDisplay")
            const loader = findChild(remote, "virtualDisplayLoader")
            const strip = findChild(remote, "screenTabStrip")
            const picker = findChild(remote, "screenPicker")
            verify(!!tabs && !!plus && !!replace && !!edit && !!remove && !!loader && !!strip && !!picker)
            compare(tabs.visible, false)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            try {
                const screens = Array.from({length: 10}, (_, i) => ({
                    number: i + 1, slot: -1, current: i === 0, primary: i === 0,
                    width: 1920, height: 1080, refreshMilliHz: 60000
                }))
                bridge.videoOptions = Object.assign({}, original, {screens, canUseVirtualDisplay: false, virtualCount: 0})
                if (data.fullScreen) {
                    bridge.toggleFullScreenRequested()
                    tryCompare(remote, "fullScreen", true)
                    bridge.inputReleased()
                } else {
                    remote.showNormal()
                    tryCompare(remote, "visibility", Window.Windowed)
                    remote.width = remote.minimumWidth
                    remote.height = remote.minimumHeight
                    tryCompare(bridge, "fitTitleHeight", 48)
                }
                tryCompare(tabs, "visible", true)
                tryVerify(() => tabs.height >= 28 && tabs.height <= 44)
                tryVerify(() => bridge.inputArea.height > 100)
                compare(plus.enabled, false)
                compare(replace.visible, false)
                if (!data.fullScreen) {
                    tryCompare(picker, "visible", true)
                    mouseClick(picker)
                    tryCompare(picker.menu, "opened", true)
                    compare(bridge.inputArea.enabled, false)
                    compare(picker.menu.itemAt(0).checked, true)
                    mouseClick(picker.menu.itemAt(1))
                    tryCompare(bridge, "videoRequest", ["select", 2, -1])
                    tryCompare(picker.menu, "opened", false)
                    compare(picker.menu.itemAt(0).checked, true)
                    bridge.videoRequest = []
                }
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {
                    canUseVirtualDisplay: true, screens: screens.slice(0, 2)
                })
                tryCompare(strip, "visible", true)
                tryCompare(replace, "visible", true)
                const first = findChild(strip, "screenTab0")
                const second = findChild(strip, "screenTab1")
                verify(!!first && !!second)
                tryCompare(first, "highlighted", true)
                first.forceActiveFocus(Qt.TabFocusReason)
                keyClick(Qt.Key_Right)
                tryCompare(second, "activeFocus", true)
                keyClick(Qt.Key_Space)
                tryCompare(bridge, "videoRequest", ["select", 2, -1])
                bridge.screenChangePending = bridge.videoSettingsPending = true
                compare(first.highlighted, true)
                compare(second.highlighted, false)
                compare(plus.enabled, false)
                compare(replace.enabled, false)
                compare(bridge.inputArea.enabled, false)
                bridge.screenChangePending = bridge.videoSettingsPending = false
                compare(first.highlighted, true)
                mouseClick(replace)
                tryCompare(bridge, "videoRequest", ["replace"])
                const converted = screens.map((s, i) => Object.assign({}, s, {current: i === 9, slot: i === 9 ? 0 : -1}))
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {
                    screens: converted, virtualDisplay: true, virtualCount: 1, width: 1920, height: 1080,
                    bitsPerChannel: 8, refreshMilliHz: 60000, privacy: false
                })
                tryCompare(tabs, "current", 9)
                if (tabs.overflow) {
                    compare(picker.menu.itemAt(9).checked, true)
                    compare(picker.menu.itemAt(0).checked, false)
                }
                tryCompare(remove, "visible", true)
                compare(remove.text, qsTr("还原物理屏"))
                mouseClick(remove)
                tryCompare(bridge, "videoRequest", ["remove"])
                mouseClick(plus)
                tryVerify(() => !!loader.item && loader.item.opened)
                const create = findChild(loader.item, "applyVirtualDisplay")
                const privacy = findChild(loader.item, "virtualPrivacy")
                verify(!!create && !!privacy)
                compare(privacy.enabled, false)
                compare(create.enabled, true)
                mouseClick(create)
                tryCompare(bridge, "videoRequest", ["add", 1920, 1080, 60000, 8, false, false])
                tryCompare(loader, "active", false)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {virtualCount: 8})
                compare(plus.enabled, false)
                mouseClick(edit)
                tryVerify(() => !!loader.item && loader.item.opened)
                const apply = findChild(loader.item, "applyVirtualDisplay")
                const rate = findChild(loader.item, "virtualRefresh")
                verify(!!apply && !!rate)
                compare(apply.enabled, false)
                rate.text = "144"
                mouseClick(apply)
                tryCompare(bridge, "videoRequest", ["virtual", 1920, 1080, 144000, 8, false, false])
                tryCompare(loader, "active", false)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {virtualCount: 1, privacy: true})
                compare(plus.enabled, false)
                compare(remove.visible, false)
                const blocked = findChild(strip, "screenTab0")
                verify(!!blocked)
                compare(blocked.enabled, false)
            } finally {
                bridge.screenChangePending = bridge.videoSettingsPending = false
                bridge.videoOptions = original
                bridge.videoRequest = []
            }
        }
        function test_screenTabsAtSignIn() {
            connectAs(true)
            tryCompare(remote, "active", true)
            const original = bridge.videoOptions
            const tabs = findChild(remote, "screenTabs")
            const plus = findChild(remote, "addVirtualDisplay")
            const loader = findChild(remote, "virtualDisplayLoader")
            const menu = findChild(remote, "controlCenterMenu")
            const open = findChild(remote, "controlCenterButton")
            const virtual = findChild(menu, "virtualDisplaySettings")
            const restore = findChild(menu, "restoreAllScreens")
            verify(!!tabs && !!plus && !!loader && !!menu && !!open && !!virtual && !!restore)
            try {
                bridge.videoOptions = Object.assign({}, original, {
                    codecs: [{label: "H.264", value: 0, hardware: true, software: true}],
                    screens: [{number: 1, slot: -1, current: false, primary: true,
                               width: 1920, height: 1080, refreshMilliHz: 60000},
                              {number: 0, slot: 0, current: true, primary: false,
                               width: 2560, height: 1440, refreshMilliHz: 120000}],
                    canUseVirtualDisplay: true, virtualDisplay: true, virtualCount: 1,
                    canConfigureVirtual: true, width: 2560, height: 1440, refreshMilliHz: 120000
                })
                tryCompare(plus, "visible", true)
                verify(waitForRendering(plus))
                mouseClick(plus)
                tryVerify(() => !!loader.item && loader.item.opened)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {signInDesktop: true, canConfigureVirtual: false})
                tryCompare(tabs, "visible", false)
                tryCompare(loader, "active", false)
                verify(waitForRendering(open))
                mouseClick(open)
                tryCompare(menu, "opened", true)
                openDisplayMenu(menu)
                compare(virtual.enabled, false)
                compare(restore.visible, true)
                mouseClick(restore)
                tryCompare(bridge, "videoRequest", ["resolution", 0, 0])
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {signInDesktop: false, canConfigureVirtual: true})
                tryCompare(tabs, "visible", true)
                compare(virtual.enabled, true)
                const strip = findChild(remote, "screenTabStrip")
                verify(!!strip)
                const physical = findChild(strip, "screenTab0")
                verify(!!physical)
                tryCompare(menu, "chainVisible", false)
                verify(waitForRendering(physical))
                mouseClick(physical)
                tryCompare(bridge, "videoRequest", ["select", 1, -1])
            } finally {
                bridge.videoOptions = original
                bridge.videoRequest = []
            }
        }
        function test_oddScreenTarget() {
            connectAs(true)
            tryCompare(remote, "active", true)
            const original = bridge.videoOptions
            const strip = findChild(remote, "screenTabStrip")
            const remove = findChild(remote, "removeVirtualDisplay")
            verify(!!strip && !!remove)
            try {
                bridge.videoOptions = Object.assign({}, original, {
                    screens: [{number: 1, slot: 0, current: false, primary: true,
                               width: 1921, height: 1080, refreshMilliHz: 60000},
                              {number: 0, slot: 1, current: true, primary: false,
                               width: 2560, height: 1440, refreshMilliHz: 120000}],
                    canUseVirtualDisplay: true, virtualDisplay: true, virtualCount: 2,
                    supportsOddSize: false, removeNeedsSoftware: true
                })
                const primary = findChild(strip, "screenTab0")
                verify(!!primary)
                verify(waitForRendering(primary))
                compare(primary.incompatible, true)
                verify(remove.Accessible.description.includes(qsTr("软件编码")))
                bridge.videoRequest = []
                mouseClick(primary)
                mouseClick(remove)
                compare(bridge.videoRequest, [])
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {supportsOddSize: true, removeNeedsSoftware: false})
                compare(remove.Accessible.description, "")
                mouseClick(remove)
                tryCompare(bridge, "videoRequest", ["remove"])
            } finally {
                bridge.videoOptions = original
                bridge.videoRequest = []
            }
        }
        function test_modalDesktopDrop() {
            connectAs(true)
            remote.showNormal()
            remote.width = remote.minimumWidth
            remote.height = remote.minimumHeight
            remote.requestActivate()
            tryCompare(remote, "active", true)
            tryCompare(remote, "height", remote.minimumHeight)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            const area = findChild(remote, "remoteFileDrop")
            verify(!!area, "Object exists")
            tryVerify(() => area.enabled && area.width > 50)
            remote.detailsOpen = true
            const paths = Array.from({length: 18}, (_, i) => "C:/example/" + i + ".bin")
            bridge.files.desktopFiles(paths, 5, 5)
            const dialog = findChild(area, "confirmUpload")
            verify(!!dialog, "Object exists")
            tryCompare(dialog, "opened", true)
            verify(dialog.y >= 0 && dialog.y + dialog.height <= remote.height)
            keyClick(Qt.Key_X, Qt.ControlModifier | Qt.AltModifier | Qt.ShiftModifier)
            tryCompare(remote, "fullScreen", false)
            tryCompare(dialog, "opened", true)
            keyClick(Qt.Key_Escape)
            tryCompare(area, "confirming", false)
            compare(remote.detailsOpen, true)
        }
        function test_desktopDrop() {
            connectAs(true)
            const area = findChild(remote, "remoteFileDrop")
            verify(!!area, "Object exists")
            bridge.files.dropped = []
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            tryVerify(() => area.enabled && area.width > 50 && area.height > 50)
            const paths = ["C:/example/文件.bin", "C:/example/资料"]
            bridge.files.desktopFiles(paths, -1, 20)
            compare(area.confirming, false)
            bridge.files.desktopFiles(paths, area.width - 1, 0)
            tryCompare(area, "confirming", true)
            compare(bridge.files.dropped.length, 0)
            tryCompare(bridge.inputArea, "enabled", false)
            const dialog = findChild(area, "confirmUpload")
            verify(!!dialog, "Object exists")
            tryCompare(dialog, "opened", true)
            mouseClick(findChild(dialog, "confirmFiles"))
            tryCompare(bridge.files, "dropped", [paths[0], 65535, 0])
            tryCompare(area, "confirming", false)
            bridge.files.desktopFiles(paths, 12, 12)
            tryCompare(area, "confirming", true)
            bridge.recoveryStage = "waiting"
            bridge.statusChanged()
            tryCompare(area, "confirming", false)
            tryCompare(area, "paths", [])
            compare(bridge.files.dropped, [paths[0], 65535, 0])
        }
        function test_liveFileDrop() {
            connectAs(true)
            bridge.fileDragAvailable = true
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            const area = findChild(remote, "remoteFileDrop")
            verify(!!area)
            tryVerify(() => area.enabled && area.width > 50 && area.height > 50)
            const names = ["C:/example/文件.bin", "C:/example/资料"]
            verify(!area.showPreview([""], 0, 0))
            verify(area.showPreview(names, 0, area.height - 1))
            compare(bridge.files.preview, [names[0], 2, 0, 65535])
            compare(bridge.files.dropped, [])
            area.position(area.width - 1, 0)
            area.moved = true
            tryCompare(bridge.files, "preview", [names[0], 2, 65535, 0])
            area.stopPreview()
            compare(bridge.files.preview, ["", 0, -1, -1])
            compare(bridge.files.dropped, [])
            verify(!area.prepare(names, area.width, 0, true))
            verify(area.prepare(names, area.width - 1, 0, true))
            compare(area.confirming, false)
            compare(bridge.files.dropped, [names[0], 65535, 0])
            verify(area.showPreview(names, 10, 10))
            bridge.recoveryStage = "waiting"
            tryCompare(area, "enabled", false)
            compare(bridge.files.preview, ["", 0, -1, -1])
            compare(area.previewCount, 0)
        }
        function test_dragOutOfVideo_data() {
            return [{tag: "drop"}, {tag: "quick"}, {tag: "escape"}, {tag: "return"}, {tag: "busy"}, {tag: "legacy"}]
        }
        function test_dragOutOfVideo(data) {
            connectAs(true)
            tryCompare(remote, "active", true)
            bridge.fileDragAvailable = data.tag !== "legacy"
            bridge.desktopItem.implicitWidth = 1280
            bridge.desktopItem.implicitHeight = 1024
            const area = bridge.inputArea
            tryVerify(() => area.enabled && area.width > 100)
            waitForRendering(remote.contentItem)
            mouseMove(area, 80, 80)
            tryCompare(area, "pointerInVideo", true)
            bridge.capturing = bridge.inputEngaged = true
            bridge.files.busy = data.tag === "busy"
            try {
                mousePress(area, 80, 80)
                if (data.tag !== "quick") mouseMove(area, 40, 80, 1, Qt.LeftButton)
                compare(bridge.files.dragEvents, [])
                mouseMove(area, -12, 80, 1, Qt.LeftButton)
                const eligible = !bridge.files.busy && bridge.fileDragAvailable
                compare(bridge.files.dragEvents, eligible ? ["begin"] : [])
                compare(bridge.capturing, false)
                if (data.tag === "escape") keyClick(Qt.Key_Escape)
                if (data.tag === "return") mouseMove(area, 20, 80, 1, Qt.LeftButton)
                mouseRelease(area, data.tag === "return" ? 20 : -12, 80)
                compare(bridge.files.dragEvents, eligible ? ["begin", ["drop", "quick"].includes(data.tag) ? "drop" : "cancel"] : [])
                compare(area.draggingOut, false)
            } finally {
                bridge.files.busy = false
            }
        }
        function test_mouseAfterFocusChange() {
            connectAs(true)
            tryCompare(remote, "active", true)
            const area = bridge.inputArea
            tryCompare(remote, "visibility", Window.Maximized)
            waitForRendering(remote.contentItem)
            mouseMove(remote.contentItem, remote.width / 2, remote.height / 2)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            tryVerify(() => area.pointerInVideo && bridge.resumes > 0)
            area.forceActiveFocus()
            bridge.capturing = bridge.inputEngaged = true
            const releases = bridge.releases
            bridge.titleLabel.forceActiveFocus()
            tryVerify(() => bridge.releases > releases)
            const before = bridge.resumes
            mouseMove(area, area.width / 2 + 8, area.height / 2)
            compare(bridge.resumes, before + 1)
            bridge.release()
            bridge.inputReleased()
            mouseMove(area, area.width / 2 + 16, area.height / 2)
            compare(bridge.resumes, before + 1)
        }
        function test_mouseForwarding() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(remote, "active", true)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            const area = bridge.inputArea
            tryVerify(() => area.enabled && area.width > 50 && area.height > 50)
            for (const mode of [Window.Maximized, Window.Windowed]) {
                if (mode === Window.Windowed) {
                    remote.showNormal()
                    tryCompare(bridge, "fits", 1)
                    remote.width = 820
                    remote.height = 540
                    tryVerify(() => area.height <= 540 && area.height > 300)
                }
                waitForRendering(remote.contentItem)
                mouseMove(bridge.titleLabel, 50, 10)
                tryCompare(area, "containsMouse", false)
                const before = bridge.resumes
                mouseMove(area, 24, 24)
                tryCompare(bridge, "resumes", before + 1)
                bridge.capturing = bridge.inputEngaged = true
                const start = bridge.moves
                mouseMove(area, 45, 48)
                verify(bridge.moves > start)
                bridge.clicks = 0
                mouseClick(area, 45, 48)
                compare(bridge.clicks, 1)
                mousePress(area, 45, 48)
                mouseMove(area, 90, 75, 1, Qt.LeftButton)
                mouseRelease(area, 160, 120)
                fuzzyCompare(bridge.releasePosition.x, 160, 1)
                fuzzyCompare(bridge.releasePosition.y, 120, 1)
                mouseWheel(area, 140, 90, 120, -120)
                compare(bridge.wheelDelta, Qt.point(120, -120))
                fuzzyCompare(bridge.wheelPosition.x, 140, 1)
                fuzzyCompare(bridge.wheelPosition.y, 90, 1)
                bridge.gameMouse = true
                const moves = bridge.moves
                mouseWheel(area, 120, 80, 0, 120)
                compare(bridge.wheelDelta, Qt.point(0, 120))
                compare(bridge.moves, moves)
                bridge.gameMouse = false
                bridge.capturing = bridge.inputEngaged = false
            }
        }
        function test_fitOnRestore() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(bridge.titleLabel, "height", 48)
            waitForRendering(bridge.titleLabel, 1000)
            compare(bridge.fits, 0)
            bridge.maximizeButton.clicked()
            tryCompare(remote, "visibility", Window.Windowed)
            tryCompare(bridge, "fits", 1)
            compare(bridge.fitTitleHeight, 48)
            tryCompare(bridge.titleLabel, "height", bridge.fitTitleHeight)

            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            tryCompare(bridge, "fits", 2)
            bridge.desktopItem.implicitWidth = 1280
            bridge.desktopItem.implicitHeight = 720
            compare(bridge.fits, 2)

            remote.showMaximized()
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(bridge.titleLabel, "height", 48)
            waitForRendering(bridge.titleLabel, 1000)
            remote.showNormal()
            tryCompare(bridge, "fits", 3)
            remote.showMinimized()
            tryCompare(remote, "visibility", Window.Minimized)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            waitForRendering(bridge.titleLabel, 1000)
            compare(bridge.fits, 3)
        }
        function test_activityIcons() {
            connectAs(true)
            const audio = findChild(remote, "audioActivity")
            const mouse = findChild(remote, "mouseActivity")
            const keyboard = findChild(remote, "keyboardActivity")
            verify(!!audio && !!mouse && !!keyboard, "Object exists")
            tryVerify(() => audio.visible && mouse.visible && keyboard.visible)
            const gray = audio.dark ? "#a1a1a1" : "#767676"
            const green = audio.dark ? "#50e2aa" : "#06734d"
            compare(audio.ink, gray)
            compare(mouse.ink, gray)
            compare(keyboard.ink, gray)
            bridge.audioPlaying = true
            compare(audio.ink, green)
            compare(mouse.ink, gray)
            bridge.mouseActive = true
            compare(mouse.ink, green)
            compare(keyboard.ink, gray)
            remote.showFullScreen()
            tryCompare(remote, "visibility", Window.FullScreen)
            bridge.audioPlaying = false
            bridge.keyboardActive = true
            compare(audio.ink, gray)
            compare(mouse.ink, green)
            bridge.mouseActive = false
            compare(mouse.ink, gray)
            compare(keyboard.ink, green)
            verify(audio.visible && mouse.visible && keyboard.visible)
            bridge.keyboardActive = false
            compare(keyboard.ink, gray)
        }
        function test_connectionQuality() {
            connectAs(true)
            const bar = findChild(remote, "connectionStatusBar")
            const signalButton = findChild(remote, "connectionSignal")
            const duration = findChild(remote, "connectionTime")
            const delay = findChild(remote, "latencyAlert")
            const jitter = findChild(remote, "variationAlert")
            const loss = findChild(remote, "lossAlert")
            verify(!!bar && !!signalButton && !!duration && !!delay && !!jitter && !!loss, "Object exists")
            tryCompare(bar, "visible", true)
            compare(bar.level, 0)
            compare(duration.text, "00:00:00")
            bridge.connectionSeconds = 90123
            compare(duration.text, "25:02:03")
            for (const [ms, level] of [[0.5, 4], [30, 4], [31, 3], [60, 3], [61, 2], [99, 2], [100, 1]]) {
                bridge.controlRttMs = ms
                compare(bar.level, level)
                compare(delay.visible, level === 1)
            }
            bridge.rttVariationMs = 30
            bridge.videoLossPercent = 2.99
            verify(jitter.visible && !loss.visible)
            bridge.videoLossPercent = 3
            verify(delay.severity === 1 && jitter.severity === 1 && loss.severity === 1)
            bridge.controlRttMs = 140
            bridge.rttVariationMs = 45
            bridge.videoLossPercent = 5
            verify(delay.severity === 2 && jitter.severity === 2 && loss.severity === 2)
            bridge.controlRttMs = 185
            bridge.rttVariationMs = 61
            bridge.videoLossPercent = 10
            verify(delay.severity === 3 && jitter.severity === 3 && loss.severity === 3)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            remote.width = remote.minimumWidth
            remote.height = remote.minimumHeight
            tryVerify(() => bridge.titleLabel.mapToItem(remote.contentItem, 0, 0).x
                             >= bar.mapToItem(remote.contentItem, bar.width, 0).x)
            bridge.desktopStats = Array(18).fill("UDP").join("\n")
            mouseClick(loss)
            tryCompare(remote, "detailsOpen", true)
            const details = findChild(remote, "connectionDetails")
            const stats = findChild(remote, "connectionStats")
            verify(!!details && !!stats, "Object exists")
            compare(stats.text, bridge.desktopStats)
            tryVerify(() => details.height > 0 && details.height < details.implicitHeight)
            const scroll = findChild(remote, "connectionDetailsScroll")
            verify(!!scroll, "Object exists")
            mouseWheel(scroll, 150, 80, 0, -120)
            tryVerify(() => scroll.contentItem.contentY > 0)
            bridge.controlRttMs = 12
            bridge.rttVariationMs = 0
            bridge.videoLossPercent = -1
            verify(!delay.visible && !jitter.visible && !loss.visible)
            mouseClick(signalButton)
            tryCompare(remote, "detailsOpen", false)
            signalButton.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(remote, "detailsOpen", true)
            keyClick(Qt.Key_Escape)
            tryCompare(remote, "detailsOpen", false)
        }

        function test_streamAlerts() {
            connectAs(true)
            const bar = findChild(remote, "connectionStatusBar")
            const bandwidth = findChild(remote, "bandwidthAlert")
            const encode = findChild(remote, "encodeAlert")
            const decode = findChild(remote, "decodeAlert")
            const center = findChild(remote, "controlCenterButton")
            verify(!!bar && !!bandwidth && !!encode && !!decode && !!center, "Object exists")
            tryCompare(bar, "visible", true)
            verify(!bandwidth.visible && !encode.visible && !decode.visible)
            bridge.codecFrameRate = 50
            for (const [deficit, ms, severity] of [[39, 39.99, 0], [40, 40, 1], [60, 80, 2], [80, 120, 3]]) {
                bridge.bandwidthDeficitPercent = deficit
                bridge.peakEncodeMs = bridge.peakDecodeMs = ms
                compare(bandwidth.severity, severity)
                compare(encode.severity, severity)
                compare(decode.severity, severity)
            }
            bridge.codecFrameRate = 60
            bridge.peakEncodeMs = 18
            bridge.peakDecodeMs = 32
            verify(!encode.visible && !decode.visible)
            bridge.peakEncodeMs = 34
            bridge.peakDecodeMs = 67
            compare(encode.severity, 1)
            compare(decode.severity, 2)
            verify(encode.ink !== decode.ink && decode.ink !== bandwidth.ink && encode.ink !== bandwidth.ink)
            bridge.controlRttMs = 125
            bridge.rttVariationMs = 67
            bridge.videoLossPercent = 5
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            remote.width = remote.minimumWidth
            remote.height = remote.minimumHeight
            tryVerify(() => bridge.titleLabel.mapToItem(remote.contentItem, 0, 0).x
                             >= bar.mapToItem(remote.contentItem, bar.width, 0).x && bridge.titleLabel.width > 20)
            const compact = center.compact
            const before = center.mapToItem(remote.contentItem, 0, 0).x
            let right = bridge.titleLabel.mapToItem(remote.contentItem, bridge.titleLabel.width, 0).x
            for (const name of ["fullScreenButton", "fileTransferButton", "controlCenterButton"]) {
                const button = findChild(remote, name)
                verify(!!button && button.visible && button.glyph.length > 0)
                compare(button.compact, compact)
                const left = button.mapToItem(remote.contentItem, 0, 0).x
                verify(left >= right && button.width >= 24)
                right = left + button.width
            }
            for (const alert of [bandwidth, encode, decode]) {
                mouseClick(alert)
                tryCompare(remote, "detailsOpen", true)
                const details = findChild(remote, "connectionDetails")
                verify(!!details, "Object exists")
                compare(details.alerts.length, 6)
                mouseClick(alert)
                tryCompare(remote, "detailsOpen", false)
            }
            bridge.codecFrameRate = 30
            verify(!encode.visible && decode.visible)
            bridge.peakDecodeMs = 0
            bridge.bandwidthDeficitPercent = 0
            verify(!bandwidth.visible && !decode.visible)
            tryCompare(center, "compact", compact)
            compare(center.mapToItem(remote.contentItem, 0, 0).x, before)
        }

        function test_connectionMouseBackend() {
            connectAs(true)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            remote.width = remote.minimumWidth
            remote.detailsOpen = true
            const label = findChild(remote, "connectionMouseMode")
            verify(!!label, "Mouse mode in connection details")
            tryCompare(label, "visible", false)
            bridge.inputEngaged = bridge.capturing = true
            tryCompare(label, "visible", true)
            compare(label.text, qsTr("桌面指针"))
            bridge.mouseBackend = "SendInput"
            compare(label.text, qsTr("桌面指针 · SendInput"))
            tryVerify(() => label.width > 0 && label.contentWidth <= label.width)
            bridge.mouseBackend = "umdf2"
            compare(label.text, qsTr("桌面指针 · 虚拟鼠标"))
            bridge.mouseBackend = ""
            bridge.gameMouse = true
            compare(label.text, qsTr("游戏鼠标"))
            bridge.mouseBackend = "umdf2"
            compare(label.text, qsTr("游戏鼠标 · 虚拟鼠标"))
            bridge.mouseBackend = "SendInput"
            compare(label.text, qsTr("游戏鼠标 · SendInput"))
            bridge.inputEngaged = bridge.capturing = false
            tryCompare(label, "visible", false)
        }
        function test_connectionDetailsInput() {
            connectAs(true)
            tryCompare(remote, "active", true)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            remote.width = 630
            remote.height = 520
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            const area = bridge.inputArea
            const signalButton = findChild(remote, "connectionSignal")
            verify(!!signalButton, "Object exists")
            tryVerify(() => area.enabled && area.height > 300)
            mouseClick(signalButton)
            tryCompare(remote, "detailsOpen", true)
            const details = findChild(remote, "connectionDetails")
            verify(!!details, "Object exists")
            mouseMove(area, area.width / 2, area.height - 50)
            tryCompare(area, "pointerInVideo", true)
            bridge.clicks = 0
            bridge.inputEngaged = bridge.capturing = true
            mouseMove(details, 200, 30)
            tryCompare(bridge, "inputEngaged", false)
            mouseClick(details, 200, 30)
            tryCompare(bridge, "clicks", 0)
            const close = findChild(remote, "closeConnectionDetails")
            verify(!!close, "Object exists")
            mouseClick(close)
            tryCompare(remote, "detailsOpen", false)
            tryCompare(bridge, "clicks", 0)
            remote.showFullScreen()
            tryCompare(remote, "fullScreen", true)
            mouseClick(signalButton)
            tryCompare(remote, "detailsOpen", true)
            bridge.controlling = false
            bridge.recoveryStage = "grace"
            bridge.statusChanged()
            tryCompare(remote, "detailsOpen", false)
            tryCompare(signalButton, "visible", false)
        }

        function test_titleVideoSettings_data() {
            return [{tag: "window", fullScreen: false}, {tag: "fullscreen", fullScreen: true}]
        }
        function test_titleVideoSettings(data) {
            connectAs(true)
            tryCompare(remote, "active", true)
            const bitrate = findChild(remote, "bitrateButton")
            const frameRate = findChild(remote, "frameRateButton")
            const resolution = findChild(remote, "resolutionButton")
            const center = findChild(remote, "controlCenterMenu")
            verify(!!bitrate && !!frameRate && !!resolution && !!center, "Object exists")
            verify(!bitrate.enabled && !frameRate.enabled && !resolution.enabled)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            tryCompare(bridge.inputArea, "enabled", true)
            if (data.fullScreen) {
                bridge.toggleFullScreenRequested()
                tryCompare(remote, "fullScreen", true)
                bridge.inputReleased()
            }
            if (!data.fullScreen) {
                remote.showNormal()
                remote.width = 1120
                remote.height = 720
            }
            tryCompare(bitrate, "visible", true)
            const original = bridge.videoOptions
            try {
                bridge.videoOptions = Object.assign({}, original, {
                    codecs: [{label: "H.264", value: 0, hardware: true, software: true}],
                    resolutions: [{label: "1920 × 1080", value: "native", width: 1920, height: 1080},
                                  {label: "1280 × 720", value: "720p", width: 1280, height: 720}],
                    display: "native", maxFrameRate: 90
                })
                verify(waitForRendering(bitrate))
                compare(bitrate.text, qsTr("12 Mbps"))
                compare(frameRate.text, qsTr("60 FPS"))
                compare(resolution.text, qsTr("1920 × 1080"))
                const before = bridge.releases
                mouseClick(bitrate)
                tryCompare(bitrate.menu, "opened", true)
                compare(center.visible, false)
                compare(bitrate.menu.count, 5)
                verify(bridge.releases > before)
                tryCompare(bridge.inputArea, "enabled", false)
                mouseClick(bitrate.menu.itemAt(2))
                tryCompare(bridge, "videoRequest", ["bitrate", 14, false])
                bridge.videoSettingsPending = true
                tryCompare(bitrate.menu.itemAt(2), "enabled", false)
                compare(bitrate.menu.itemAt(2).checked, false)
                compare(bitrate.text, qsTr("12 Mbps"))
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {bitrateMbps: 14})
                bridge.videoSettingsPending = false
                tryCompare(bitrate.menu.itemAt(2), "checked", true)
                tryCompare(bitrate, "text", qsTr("14 Mbps"))
                mouseClick(bitrate.menu.itemAt(4))
                tryCompare(bitrate.menu.menuAt(4), "opened", true)
                const slider = findChild(bitrate.menu.menuAt(4), "settingSlider")
                verify(!!slider, "Object exists")
                tryCompare(slider, "activeFocus", true)
                keyClick(Qt.Key_Right)
                keyClick(Qt.Key_Return)
                tryCompare(bridge, "videoRequest", ["bitrate", 15, true])
                const clicks = bridge.clicks
                mouseClick(remote.contentItem, remote.width / 2, remote.height - 24)
                tryCompare(remote, "controlCenterVisible", false)
                compare(bridge.clicks, clicks)
                tryCompare(bridge.inputArea, "enabled", !data.fullScreen)

                mouseClick(frameRate)
                tryCompare(frameRate.menu, "opened", true)
                compare(frameRate.menu.count, 6)
                compare(frameRate.menu.itemAt(2).checked, true)
                compare(frameRate.menu.itemAt(4).enabled, false)
                mouseClick(frameRate.menu.itemAt(3))
                tryCompare(bridge, "videoRequest", ["fps", 90])
                compare(frameRate.text, qsTr("60 FPS"))
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {frameRate: 90})
                tryCompare(frameRate, "text", qsTr("90 FPS"))
                keyClick(Qt.Key_Escape)
                tryCompare(remote, "controlCenterVisible", false)

                mouseClick(resolution)
                tryCompare(resolution.menu, "opened", true)
                compare(resolution.menu.itemAt(0).checked, true)
                mouseClick(resolution.menu.itemAt(1))
                tryCompare(bridge, "videoRequest", ["resolution", 1280, 720])
                compare(resolution.text, qsTr("1920 × 1080"))
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {display: "720p"})
                tryCompare(resolution, "text", qsTr("1280 × 720"))
                bridge.recoveryStage = "waiting"
                bridge.statusChanged()
                tryCompare(remote, "controlCenterVisible", false)
                tryCompare(resolution, "enabled", false)
            } finally {
                bridge.videoOptions = original
                bridge.videoSettingsPending = false
                bridge.videoRequest = []
            }
        }
        function test_titleValuesAtMinimumWidth() {
            connectAs(true)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            const bitrate = findChild(remote, "bitrateButton")
            const fps = findChild(remote, "frameRateButton")
            const resolution = findChild(remote, "resolutionButton")
            const files = findChild(remote, "fileTransferButton")
            verify(!!bitrate && !!fps && !!resolution && !!files, "Object exists")
            const original = bridge.videoOptions
            try {
                bridge.videoOptions = Object.assign({}, original, {
                    codecs: [{label: "H.264", value: 0, hardware: true, software: true}],
                    resolutions: [{label: "跟随被控机当前分辨率", value: "auto", width: 0, height: 0},
                                  {label: "3840 × 2160", value: "4k", width: 3840, height: 2160}],
                    display: "auto", bitrateMbps: 100, frameRate: 144
                })
                remote.width = 1120
                tryCompare(resolution, "text", qsTr("跟随被控机"))
                compare(resolution.hint, qsTr("分辨率 · 跟随被控机当前分辨率"))
                compare(bitrate.text, qsTr("100 Mbps"))
                compare(fps.text, qsTr("144 FPS"))
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {display: "4k"})
                tryCompare(resolution, "text", qsTr("3840 × 2160"))

                remote.width = remote.minimumWidth
                tryCompare(files, "visible", true)
                tryCompare(bitrate, "text", qsTr("100 Mbps"))
                compare(bitrate.hint, qsTr("码率上限 · 100 Mbps"))
                compare(fps.text, qsTr("144 FPS"))
                compare(resolution.text, qsTr("3840 × 2160"))
                for (const button of [bitrate, fps, resolution]) {
                    verify(button.glyph.length > 0)
                    if (button.visible) {
                        tryCompare(button, "compact", true)
                        verify(button.width >= 24)
                    }
                }
                tryVerify(() => bridge.titleLabel.width > 20)
            } finally {
                bridge.videoOptions = original
            }
        }
        function test_minimizedRecovery() {
            connectAs(true)
            bridge.recoveryStage = "waiting"
            bridge.statusChanged()
            tryVerify(() => !!findChild(remote, "recoveryIndicator"))
            const indicator = findChild(remote, "recoveryIndicator")
            verify(!!indicator, "Object exists")
            tryCompare(indicator, "running", true)
            remote.showMinimized()
            tryCompare(indicator, "running", false)
            remote.showNormal()
            tryCompare(indicator, "running", true)
        }
        function test_recoveryWindowControls() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            const center = findChild(remote, "controlCenterButton")
            verify(!!center, "Object exists")
            for (const stage of ["grace", "waiting"]) {
                bridge.recoveryStage = stage
                bridge.statusChanged()
                tryCompare(center, "enabled", false)
                tryCompare(bridge.maximizeButton, "enabled", true)
                mouseClick(bridge.maximizeButton)
                tryCompare(remote, "visibility", stage === "grace" ? Window.Windowed : Window.Maximized)
            }
        }
        function test_remoteTitleBar() {
            connectAs(true)
            const title = bridge.titleLabel
            const maximize = bridge.maximizeButton
            const center = findChild(remote, "controlCenterButton")
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(title, "height", 48)
            compare(maximize.height, title.height)

            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            tryCompare(title, "height", 48)
            compare(maximize.height, title.height)
            verify(title.width >= 24)
            verify(title.mapToItem(remote.contentItem, title.width, 0).x <= center.mapToItem(remote.contentItem, 0, 0).x)
            verify(center.height <= title.height)
            verify(center.availableHeight >= center.implicitContentHeight)

            remote.showMaximized()
            tryCompare(title, "height", 48)
            const fullScreen = findChild(remote, "fullScreenButton")
            verify(!!fullScreen, "Object exists")
            tryCompare(remote, "visibility", Window.Maximized)
            verify(waitForRendering(fullScreen))
            mouseClick(fullScreen)
            tryCompare(remote, "fullScreen", true)
            tryCompare(title, "visible", false)
        }
        function test_windowTitles() {
            compare(main.title, "Kivovik · 回映")
            compare(remote.title, "Kivovik · " + bridge.peerName)
        }
        function test_restoreAndClose_data() {
            return [{tag: "host", controller: false}, {tag: "controller", controller: true}]
        }
        function test_restoreAndClose(data) {
            connectAs(data.controller)
            tray.restoreRequested()
            tryCompare(main, "visibility", Window.Windowed)
            bridge.statusChanged()
            compare(main.visibility, Window.Windowed)
            main.close()
            tryCompare(main, "visible", false)
            compare(bridge.disconnects, 0)
            compare(remote.visible, data.controller)
            tray.restoreRequested()
            tryCompare(main, "visible", true)
            tray.disconnectRequested()
            compare(bridge.disconnects, 1)
        }
        function test_upgradeDoesNotEndSession() {
            connectAs(false)
            const prior = bridge.maintenanceRequests
            tray.maintenanceRequested()
            compare(bridge.maintenanceRequests, prior + 1)
            compare(bridge.disconnects, 0)
        }
        function test_hiddenApprovalAndNoTray() {
            main.close()
            tryCompare(main, "visible", false)
            bridge.pairing = true
            tryCompare(main, "visibility", Window.Windowed)
            bridge.pairing = false
            main.close()
            bridge.authorizing = true
            tryCompare(main, "visibility", Window.Windowed)
            tray.available = false
            main.close()
            tryCompare(main, "visibility", Window.Minimized)
            compare(bridge.disconnects, 0)
        }
        function test_fileWindowBelongsToSession() {
            connectAs(true)
            const files = findChild(remote, "fileTransferButton")
            verify(!!files, "Object exists")
            tryCompare(remote, "active", true)
            verify(waitForRendering(files))
            mouseClick(files)
            tryVerify(() => !!bridge.files.targetWindow)
            const target = bridge.files.targetWindow
            verify(!!target)
            tryCompare(target, "visible", true)
            target.close()
            tryCompare(target, "visible", false)
            compare(bridge.disconnects, 0)
            remote.requestActivate()
            tryCompare(remote, "active", true)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", true)
            bridge.inputReleased()
            tryCompare(files, "visible", true)
            verify(waitForRendering(files))
            mouseClick(files)
            compare(bridge.files.targetWindow, target)
            tryCompare(target, "visible", true)
            bridge.controlling = bridge.connected = false
            bridge.statusChanged()
            tryCompare(target, "visible", false)
        }
        function test_minimizeAndRestore_data() {
            return [
                {tag: "windowed", mode: Window.Windowed},
                {tag: "maximized", mode: Window.Maximized},
                {tag: "fullscreen", mode: Window.FullScreen}
            ]
        }
        function test_minimizeAndRestore(data) {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            remote.visibility = data.mode
            tryCompare(remote, "visibility", data.mode)
            remote.showMinimized()
            tryCompare(bridge, "minimized", true)
            remote.showNormal()
            tryCompare(bridge, "minimized", false)
            tryCompare(remote, "visibility", data.mode, 1500)
            compare(bridge.disconnects, 0)
        }
        function test_recoveryKeepsFullScreen() {
            connectAs(true)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "visibility", Window.FullScreen)
            bridge.controlling = false
            bridge.recoveryStage = "grace"
            bridge.statusChanged()
            const hint = findChild(remote, "fullScreenHint")
            verify(!!hint, "Object exists")
            tryCompare(hint, "visible", false)
            compare(remote.sessionShown, true)
            verify(!findChild(remote, "recoveryOverlay"))
            for (const stage of ["waiting", "upgrading", "reconnecting", "restoring"]) {
                bridge.recoveryStage = stage
                bridge.statusChanged()
                const overlay = findChild(remote, "recoveryOverlay")
                verify(!!overlay, "Object exists")
                tryCompare(overlay, "visible", true)
                compare(overlay.color, overlay.palette.window)
                compare(remote.visibility, Window.FullScreen)
            }
            bridge.controlling = true
            bridge.recoveryStage = ""
            bridge.statusChanged()
            tryVerify(() => !findChild(remote, "recoveryOverlay"))
            compare(remote.visibility, Window.FullScreen)
            compare(bridge.disconnects, 0)
        }
        function test_closeDuringRecovery_data() {
            return [{tag: "network", stage: "waiting"}, {tag: "upgrade", stage: "upgrading"}]
        }
        function test_closeDuringRecovery(data) {
            connectAs(true)
            bridge.controlling = false
            bridge.recoveryStage = data.stage
            bridge.statusChanged()
            remote.close()
            tryCompare(bridge, "disconnects", 1)
        }
        function test_centerCommands() {
            connectAs(true)
            tryCompare(remote, "active", true)
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            const area = bridge.inputArea
            const menu = findChild(remote, "controlCenterMenu")
            const center = findChild(remote, "controlCenterButton")
            const pause = findChild(menu, "releaseFromCenter")
            const resume = findChild(remote, "resumeWindowInput")
            const files = findChild(menu, "transferFromCenter")
            const original = bridge.videoOptions
            try {
                tryCompare(area, "enabled", true)
                mouseClick(center)
                tryCompare(menu, "opened", true)
                mouseClick(pause)
                tryCompare(menu, "chainVisible", false)
                tryCompare(resume, "visible", true)
                compare(area.enabled, false)
                mouseMove(remote.contentItem, remote.width / 2, remote.height / 2)
                compare(area.enabled, false)
                mouseClick(resume)
                tryCompare(area, "enabled", true)
                bridge.videoOptions = Object.assign({}, original, {screens: [
                    {number: 1, slot: -1, current: true, primary: true, width: 1920, height: 1080, refreshMilliHz: 60000},
                    {number: 2, slot: -1, current: false, primary: false, width: 1280, height: 720, refreshMilliHz: 60000}
                ]})
                verify(waitForRendering(center))
                mouseClick(center)
                tryCompare(menu, "opened", true)
                const screens = openDisplayMenu(menu)
                compare(screens.itemAt(0).checked, true)
                mouseClick(screens.itemAt(1))
                tryCompare(bridge, "videoRequest", ["select", 2, -1])
                tryCompare(menu, "chainVisible", false)
                mouseClick(center)
                tryCompare(menu, "opened", true)
                bridge.videoOptions = Object.assign({}, bridge.videoOptions, {signInDesktop: true})
                tryCompare(files, "enabled", false)
                bridge.videoOptions = original
                tryCompare(files, "enabled", true)
                mouseClick(files)
                tryVerify(() => !!bridge.files.targetWindow && bridge.files.targetWindow.visible)
                bridge.files.targetWindow.close()
                compare(bridge.disconnects, 0)
            } finally {
                bridge.videoOptions = original
                bridge.videoRequest = []
            }
        }
        function test_statusPlacementSync() {
            openSettings()
            const choice = findChild(main, "statusPlacementBox")
            choice.activated(2)
            tryCompare(bridge, "statusPlacement", "bottom")
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            connectAs(true)
            tryCompare(remote, "active", true)
            const footer = findChild(remote, "connectionFooter")
            const center = findChild(remote, "controlCenterButton")
            const menu = findChild(remote, "controlCenterMenu")
            const status = findChild(remote, "connectionStatusBar")
            const toggle = findChild(remote, "actionLabelToggle")
            tryCompare(footer, "visible", true)
            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            remote.width = 1120
            remote.height = 710
            tryCompare(bridge, "fitTitleHeight", 48 + 32)
            tryVerify(() => Math.abs(bridge.inputArea.height - 630) <= 1)
            tryCompare(toggle, "visible", true)
            mouseClick(toggle)
            tryCompare(bridge, "actionLabelMode", 2)
            tryCompare(center, "compact", true)
            verify(waitForRendering(center))
            mouseClick(center)
            tryCompare(menu, "opened", true)
            compare(bridge.inputArea.enabled, false)
            mouseClick(findChild(menu, "placement_floating"))
            tryCompare(choice, "currentIndex", 1)
            tryCompare(footer, "visible", false)
            compare(status.floating, true)
            mouseClick(findChild(menu, "placement_title"))
            tryCompare(choice, "currentIndex", 0)
            compare(status.inTitle, true)
            keyClick(Qt.Key_Escape)
            tryCompare(menu, "chainVisible", false)
            tryCompare(bridge.inputArea, "enabled", true)
            compare(bridge.actionLabelMode, 2)
            remote.showMinimized()
            tryCompare(remote, "visibility", Window.Minimized)
            tray.restoreRequested()
            tryCompare(main, "active", true)
            const desktop = findChild(main, "openDesktopButton")
            tryCompare(desktop, "visible", true)
            mouseClick(desktop)
            tryCompare(remote, "visibility", Window.Windowed)
            tryCompare(remote, "active", true)
            compare(bridge.disconnects, 0)
        }
        function test_pinnedToolbarInput() {
            bridge.statusPlacement = "bottom"
            bridge.desktopItem.implicitWidth = 1920
            bridge.desktopItem.implicitHeight = 1080
            connectAs(true)
            tryCompare(remote, "active", true)
            const footer = findChild(remote, "connectionFooter")
            const status = findChild(remote, "connectionStatusBar")
            const bar = findChild(remote, "fullScreenBar")
            const pin = findChild(remote, "pinFullScreenBar")
            tryCompare(footer, "visible", true)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", true)
            tryCompare(remote, "switching", false)
            compare(footer.visible, false)
            compare(status.floating, true)
            mouseMove(remote.contentItem, remote.width / 2, 2)
            tryCompare(bar, "visible", true)
            verify(waitForRendering(pin))
            mouseMove(pin)
            tryCompare(bridge.inputArea, "enabled", false)
            mouseClick(pin)
            tryCompare(bar, "pinned", true)
            mouseMove(remote.contentItem, remote.width / 2, remote.height / 2)
            tryCompare(bridge.inputArea, "enabled", true)
            tryCompare(bridge.inputArea, "pointerInVideo", true)
            compare(bar.visible, true)
            bridge.capturing = bridge.inputEngaged = true
            const clicks = bridge.clicks
            mouseClick(bridge.inputArea)
            tryCompare(bridge, "clicks", clicks + 1)
            mouseMove(pin)
            tryCompare(bridge.inputArea, "enabled", false)
            mouseClick(pin)
            tryCompare(bar, "pinned", false)
            compare(bridge.clicks, clicks + 1)
            mouseMove(remote.contentItem, remote.width / 2, remote.height / 2)
            tryCompare(bar, "visible", false)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", false)
            tryCompare(footer, "visible", true)
            compare(bridge.statusPlacement, "bottom")
        }
        function test_fullScreenHint() {
            connectAs(true)
            const hint = findChild(remote, "fullScreenHint")
            const bar = findChild(remote, "fullScreenBar")
            verify(!!hint && !!bar, "Object exists")
            compare(hint.visible, false)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", true)
            mouseMove(remote.contentItem, 100, 100)
            tryCompare(hint, "visible", true)
            tryVerify(() => hint.height > 0 && hint.height <= 8 && hint.width < bar.width)
            verify(Math.abs(hint.mapToItem(remote.contentItem, hint.width / 2, 0).x - remote.width / 2) <= 1)
            mouseMove(hint, hint.width / 2, hint.height - 1)
            tryCompare(bar, "visible", true)
            tryCompare(hint, "visible", false)
            mouseMove(bar, bar.width / 2, bar.height / 2)
            tryCompare(bar, "hovered", true)
            mouseMove(remote.contentItem, 100, 100)
            tryCompare(bar, "visible", false)
            tryCompare(hint, "visible", true)
            bridge.gameMouse = true
            tryCompare(hint, "visible", false)
            mouseMove(remote.contentItem, remote.width / 2, 1)
            tryCompare(bar, "visible", false)
        }
        function test_fullScreenColors() {
            connectAs(true)
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", true)
            bridge.inputReleased()
            const bar = findChild(remote, "fullScreenBar")
            const status = findChild(remote, "connectionStatusBar")
            const exit = findChild(remote, "exitFullScreen")
            verify(!!bar && !!status && !!exit, "Object exists")
            tryCompare(bar, "visible", true)
            remote.detailsOpen = true
            const details = findChild(remote, "connectionDetails")
            const stats = findChild(remote, "connectionStats")
            verify(!!details && !!stats, "Object exists")
            try {
                for (const scheme of [Qt.Light, Qt.Dark]) {
                    Application.styleHints.colorScheme = scheme
                    const dark = scheme === Qt.Dark
                    for (const panel of [bar.background, status, details]) {
                        tryVerify(() => panel.color.a === 1 && (panel.color.hslLightness < 0.5) === dark)
                    }
                    tryVerify(() => (exit.palette.buttonText.hslLightness > 0.5) === dark)
                    tryVerify(() => (status.foreground.hslLightness > 0.5) === dark)
                    tryVerify(() => (stats.color.hslLightness > 0.5) === dark)
                }
            } finally {
                Application.styleHints.colorScheme = Qt.Unknown
            }
        }
        function test_fullScreenRelease() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            bridge.gameMouse = true
            bridge.toggleFullScreenRequested()
            tryCompare(remote, "fullScreen", true)
            tryCompare(remote, "switching", false)
            const bar = findChild(remote.contentItem, "fullScreenBar")
            verify(!!bar, "Floating toolbar available")
            compare(bar.visible, false)
            const files = findChild(remote, "fileTransferButton")
            verify(!!files, "Object exists")
            tryCompare(files, "visible", false)
            bridge.inputReleased()
            tryCompare(bar, "visible", true)
            tryVerify(() => bar.width > 160 && bar.height > 20, 2000, "Toolbar has usable dimensions")
            const resume = findChild(bar, "resumeInput")
            verify(!!resume && resume.visible, "Resume is available after release")
            mouseClick(resume)
            tryCompare(remote, "released", false)
            tryCompare(bar, "visible", false)
            bridge.inputReleased()
            tryCompare(bar, "visible", true)
            const exitButton = findChild(bar, "exitFullScreen")
            verify(!!exitButton, "Object exists")
            verify(waitForRendering(exitButton))
            mouseClick(exitButton)
            tryCompare(remote, "visibility", Window.Maximized)
            compare(bridge.disconnects, 0)
            remote.close()
            tryCompare(bridge, "disconnects", 1)
        }
        function test_warningDoesNotChangeSettingsOrCarryOver() {
            connectAs(true)
            const rate = findChild(remote, "rateWarning")
            verify(!!rate, "Rate guidance is present")
            const previous = bridge.videoOptions.bitrateMbps
            bridge.rateWarning(5.2, 14)
            tryCompare(rate, "visible", true)
            verify(rate.text.includes("5.2 Mbps") && rate.text.includes("14 Mbps"), "Shows the target and limit")
            compare(bridge.videoOptions.bitrateMbps, previous)
            compare(rate.modal, false)
            bridge.controlling = bridge.connected = false
            bridge.statusChanged()
            tryCompare(rate, "visible", false)
            connectAs(true)
            compare(rate.visible, false)
        }
    }
}
