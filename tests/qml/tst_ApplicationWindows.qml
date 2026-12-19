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
        function updateStatus(connected, hosting) {
            active = connected
            sharing = hosting
        }
        function quit() { exiting = true }
    }
    QtObject {
        id: bridge
        property bool connected: false
        property bool controlling: false
        property string recoveryStage: ""
        property int reconnectAttempts: 0
        property int recoverySeconds: 57
        function retryConnection() { recoveryStage = "reconnecting" }
        property bool capturing: false
        property bool inputEngaged: false
        property bool gameMouse: false
        property bool pairing: false
        property bool authorizing: false
        property bool listening: false
        property bool audioAllowed: false
        property bool audioRequested: false
        property string audioStatus: ""
        property bool adaptiveAudio: false
        property int audioPreference: 1
        property bool busy: connected || pairing || authorizing
        property bool videoSettingsPending: false
        property string computerName: "本机"
        property string peerName: "测试设备"
        property string pairingCode: "12345678"
        property string initialAddress: ""
        property string discoveryText: ""
        property string statusText: ""
        property string desktopSource: ""
        property string desktopStats: ""
        property string desktopMessage: ""
        property string inputNotice: ""
        property string streamDiagnostic: ""
        property string videoSettingsNotice: ""
        property int cursorRendering: 0
        property int gameMouseSpeedPercent: 100
        property int shortcutMode: 0
        property int disconnects: 0
        property int releases: 0
        property int resumes: 0
        property bool minimized: false
        property var devices: []
        property var trustedDevices: []
        property var videoOptions: ({
            codecs: [], resolutions: [], codec: 0, capture: 0, display: "", preference: 0,
            frameRate: 60, bitrateMbps: 12, minFrameRate: 15, maxFrameRate: 144, canSelectFrameRate: true,
            chroma444: false, roiEnabled: false, videoEncrypted: true,
            canSelectChroma444: false, canUseAmfRoi: false,
            canRenderLocalCursor: true, canUseDxgi: false, canSelectVideoEncryption: true
        })
        property QtObject files: QtObject {
            property bool opening: false
            property var targetWindow: null
            property bool busy: false
            property var task: ({})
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
        signal desktopChanged()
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
        function pointer(x, y) { moves++ }
        function button(value, down) { if (down) clicks++ }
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
            bridge.controlling = false
            bridge.capturing = bridge.inputEngaged = false
            bridge.listening = false
            bridge.statusText = ""
            bridge.desktopSource = ""
            bridge.fits = 0
            bridge.recoveryStage = ""
            bridge.pairing = bridge.authorizing = bridge.gameMouse = false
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
        function test_applicationVersion() {
            const version = findChild(main, "applicationVersion")
            verify(!!version, "Object exists")
            const original = Qt.application.version
            try {
                Qt.application.version = "1.2.34"
                tryCompare(version, "text", qsTr("v1.2.34"))
                tryCompare(version, "visible", true)
            } finally {
                Qt.application.version = original
            }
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
        function test_mouseAfterFocusChange() {
            connectAs(true)
            tryCompare(remote, "active", true)
            const area = bridge.inputArea
            mouseMove(remote.contentItem, remote.width / 2, remote.height / 2)
            bridge.desktopSource = Qt.resolvedUrl("../../assets/Kivovik.svg").toString()
            bridge.desktopChanged()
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
            bridge.desktopSource = Qt.resolvedUrl("../../assets/Kivovik.svg").toString()
            bridge.desktopChanged()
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
                bridge.capturing = bridge.inputEngaged = false
            }
        }
        function test_fitOnRestore() {
            connectAs(true)
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(bridge.titleLabel, "height", 40)
            waitForRendering(bridge.titleLabel, 1000)
            compare(bridge.fits, 0)
            bridge.maximizeButton.clicked()
            tryCompare(remote, "visibility", Window.Windowed)
            tryCompare(bridge, "fits", 1)
            compare(bridge.fitTitleHeight, 32)
            tryCompare(bridge.titleLabel, "height", bridge.fitTitleHeight)

            bridge.desktopSource = Qt.resolvedUrl("../../assets/Kivovik.svg").toString()
            bridge.desktopChanged()
            tryCompare(bridge, "fits", 2)
            bridge.desktopChanged()
            compare(bridge.fits, 2)

            remote.showMaximized()
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(bridge.titleLabel, "height", 40)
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
        function test_remoteTitleBar() {
            connectAs(true)
            const title = bridge.titleLabel
            const maximize = bridge.maximizeButton
            const center = findChild(remote, "controlCenterButton")
            tryCompare(remote, "visibility", Window.Maximized)
            tryCompare(title, "height", 40)
            compare(maximize.height, title.height)

            remote.showNormal()
            tryCompare(remote, "visibility", Window.Windowed)
            tryCompare(title, "height", 32)
            compare(maximize.height, title.height)
            compare(title.font.pixelSize, center.contentItem.children[0].font.pixelSize)
            verify(center.height <= title.height)
            verify(center.availableHeight >= center.implicitContentHeight)

            remote.showMaximized()
            tryCompare(title, "height", 40)
            remote.showFullScreen()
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
            const menu = findChild(remote, "controlCenterMenu")
            verify(!!menu, "Control center is available")
            menu.filesRequested()
            const target = bridge.files.targetWindow
            verify(!!target)
            tryCompare(target, "visible", true)
            target.close()
            tryCompare(target, "visible", false)
            compare(bridge.disconnects, 0)
            menu.filesRequested()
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
            compare(remote.sessionShown, true)
            verify(!findChild(remote, "recoveryOverlay"))
            for (const stage of ["waiting", "reconnecting", "restoring"]) {
                bridge.recoveryStage = stage
                bridge.statusChanged()
                const overlay = findChild(remote, "recoveryOverlay")
                verify(!!overlay, "Object exists")
                tryCompare(overlay, "visible", true)
                compare(remote.visibility, Window.FullScreen)
            }
            bridge.controlling = true
            bridge.recoveryStage = ""
            bridge.statusChanged()
            tryVerify(() => !findChild(remote, "recoveryOverlay"))
            compare(remote.visibility, Window.FullScreen)
            compare(bridge.disconnects, 0)
        }
        function test_closeDuringRecovery() {
            connectAs(true)
            bridge.controlling = false
            bridge.recoveryStage = "waiting"
            bridge.statusChanged()
            remote.close()
            tryCompare(bridge, "disconnects", 1)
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
            mouseClick(findChild(bar, "exitFullScreen"))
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
