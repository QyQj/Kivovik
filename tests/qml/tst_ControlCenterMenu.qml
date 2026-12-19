import QtQuick
import QtTest
import "../../qml/remote"

Item {
    id: root
    readonly property int normalHeight: Math.max(360, Math.min(720, Screen.desktopAvailableHeight - 56))
    width: Math.max(580, Math.min(1000, Screen.desktopAvailableWidth - 32))
    height: normalHeight
    property int clicks: 0
    MouseArea { anchors.fill: parent; onClicked: root.clicks++ }

    QtObject {
        id: testBridge
        property bool controlling: true
        property bool audioAllowed: false
        property bool audioRequested: false
        property string audioStatus: "标准音质 · 128 kbps"
        function requestAudio(value) { audioRequested = value }
        property bool adaptiveAudio: false
        property int audioPreference: 1
        function selectAudioQuality(value) { audioPreference = value }
        property bool videoSettingsPending: false
        property string videoSettingsNotice: ""
        property int shortcutMode: 0
        property int cursorRendering: 0
        property int gameMouseSpeedPercent: 100
        property int releases: 0
        property var requests: []
        property var videoOptions: ({})
        function release() { releases++ }
        function changeVideoChroma(value) { requests = [["chroma", value]]; videoSettingsPending = true }
        function changeVideoCodec(value) { requests = [["codec", value]]; videoSettingsPending = true }
        function changeVideoEncoder(value) { requests = [["encoder", value]]; videoSettingsPending = true }
        function changeVideoFrameRate(value) { requests = [["fps", value]]; videoSettingsPending = true }
        function changeVideoBitrate(value, custom) { requests = requests.concat([["bitrate", value, custom]]); videoSettingsPending = true }
    }
    Window { id: testWindow; width: 1000; height: 720 }
    Component {
        id: menuComponent
        ControlCenterMenu { bridge: testBridge; targetWindow: testWindow }
    }
    TestCase {
        name: "ControlCenterMenu"
        when: windowShown
        function init() {
            root.clicks = 0
            testBridge.releases = 0
            testBridge.audioAllowed = false
            testBridge.audioRequested = false
            testBridge.adaptiveAudio = false
            testBridge.audioPreference = 1
            testBridge.shortcutMode = 0
            testBridge.requests = []
            testBridge.gameMouseSpeedPercent = 100
            testBridge.videoSettingsPending = false
            testBridge.videoSettingsNotice = ""
            testBridge.videoOptions = {
                codecs: [{label: "H.264", value: 0, hardware: true, software: true}], codec: 0,
                preference: 0, resolutions: [{label: "1920 × 1080", value: "native", width: 1920, height: 1080}],
                display: "native", capture: 0, canUseDxgi: true,
                bitrateMbps: 12, frameRate: 60, minFrameRate: 15, maxFrameRate: 144, canSelectFrameRate: true,
                chroma444: false, canSelectChroma444: true, roiEnabled: false,
                canUseAmfRoi: true, videoEncrypted: true,
                canSelectVideoEncryption: true, canRenderLocalCursor: true
            }
        }
        function openMenu(x = 20) {
            const menu = createTemporaryObject(menuComponent, root)
            verify(!!menu, "Component exists")
            menu.popup(x, 20)
            tryCompare(menu, "opened", true)
            return menu
        }
        function qualityMenu(menu) {
            const quality = menu.menuAt(1)
            verify(!!quality, "Object exists")
            mouseClick(menu.itemAt(1))
            tryCompare(quality, "opened", true)
            return quality
        }
        function clickOutside(menu) {
            const point = Qt.point(menu.margins / 2, Math.min(root.height, root.Window.window.height) / 2)
            verify(!menu.containsOverlayPoint(point), "Click inside the window and outside all menus")
            mouseClick(root, point.x, point.y)
            tryCompare(menu, "chainVisible", false)
        }
        function test_audioQualitySelection() {
            testBridge.audioAllowed = true
            const menu = openMenu()
            const sound = menu.menuAt(6)
            verify(!!sound, "Sound menu exists")
            mouseClick(menu.itemAt(6))
            tryCompare(sound, "opened", true)
            const quality = sound.menuAt(2)
            verify(!!quality, "Audio quality menu exists")
            compare(quality.enabled, false)
            testBridge.adaptiveAudio = true
            tryCompare(quality, "enabled", true)
            mouseClick(sound.itemAt(2))
            tryCompare(quality, "opened", true)
            mouseClick(quality.itemAt(2))
            tryCompare(testBridge, "audioPreference", 2)
            testBridge.audioStatus = "播放中 · 标准 · 128 kbps"
            tryCompare(sound.itemAt(0), "text", testBridge.audioStatus)
            compare(quality.selectedValue, 2)
        }
        function test_audioPermissionAndPlayback_data() {
            return [{ tag: "mute", playing: true }, { tag: "resume", playing: false }]
        }
        function test_audioPermissionAndPlayback(data) {
            const menu = openMenu()
            const sound = menu.menuAt(6)
            verify(!!sound, "Sound menu exists")
            mouseClick(menu.itemAt(6))
            tryCompare(sound, "opened", true)
            const toggle = sound.itemAt(1)
            verify(!!toggle, "Playback toggle exists")
            compare(toggle.enabled, false)
            testBridge.audioAllowed = true
            testBridge.audioRequested = data.playing
            tryCompare(toggle, "enabled", true)
            tryCompare(toggle, "checked", data.playing)
            mouseClick(toggle)
            tryCompare(testBridge, "audioRequested", !data.playing)
            testBridge.audioRequested = data.playing
            tryCompare(toggle, "checked", data.playing)
        }
        function test_codecAndEncoderPreference_data() {
            return [{tag: "HEVC", label: "H.265 (HEVC)", codec: 1},
                    {tag: "AV1", label: "AV1", codec: 2}]
        }
        function test_chromaSelection_data() {
            return test_codecAndEncoderPreference_data()
        }
        function test_chromaSelection(data) {
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {
                codec: data.codec, codecs: [{label: data.label, value: data.codec, hardware: true, software: true}]
            })
            const menu = openMenu()
            const quality = qualityMenu(menu)
            const index = quality.count - 2
            const chroma = quality.menuAt(index)
            verify(!!chroma, "Object exists")
            mouseClick(quality.itemAt(index))
            tryCompare(chroma, "opened", true)
            tryCompare(chroma.itemAt(1), "text", qsTr("4:4:4"))
            mouseClick(chroma.itemAt(1))
            tryCompare(testBridge, "requests", [["chroma", true]])
            tryCompare(chroma.itemAt(1), "enabled", false)
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {chroma444: true})
            testBridge.videoSettingsPending = false
            tryCompare(chroma.itemAt(1), "checked", true)
            mouseClick(chroma.itemAt(0))
            tryCompare(testBridge, "requests", [["chroma", false]])
            clickOutside(menu)
            tryCompare(testBridge, "releases", 1)
        }
        function test_codecAndEncoderPreference(data) {
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {
                automaticCodec: true,
                codecs: [testBridge.videoOptions.codecs[0], {label: data.label, value: data.codec, hardware: true, software: true}]
            })
            const menu = openMenu()
            const encoder = menu.menuAt(4)
            verify(!!encoder, "Object exists")
            mouseClick(menu.itemAt(4))
            tryCompare(encoder, "opened", true)
            const formats = encoder.menuAt(0)
            verify(!!formats, "Object exists")
            mouseClick(encoder.itemAt(0))
            tryCompare(formats, "opened", true)
            tryCompare(formats.itemAt(0), "text", qsTr("自动（H.264）"))
            tryCompare(formats.itemAt(2), "text", data.label)
            mouseClick(formats.itemAt(2))
            tryCompare(testBridge, "requests", [["codec", data.codec]])
            tryCompare(formats.itemAt(0), "checked", true)
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {codec: data.codec, automaticCodec: false})
            testBridge.videoSettingsPending = false
            tryCompare(formats.itemAt(2), "checked", true)
            tryCompare(formats.itemAt(0), "enabled", true)
            verify(waitForRendering(formats.contentItem), "Render the manual selection before switching back")
            mouseClick(formats.itemAt(0))
            tryCompare(testBridge, "requests", [["codec", -1]])
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {automaticCodec: true})
            testBridge.videoSettingsPending = false
            tryCompare(formats.itemAt(0), "checked", true)
            tryCompare(formats.itemAt(0), "text", qsTr("自动（%1）").arg(data.label))
            formats.close()
            tryCompare(formats, "opened", false)
            const modes = encoder.menuAt(1)
            verify(!!modes, "Object exists")
            mouseClick(encoder.itemAt(1))
            tryCompare(modes, "opened", true)
            tryCompare(modes, "count", 2)
            tryCompare(modes.itemAt(0), "text", qsTr("硬件优先"))
            tryCompare(modes.itemAt(0), "checked", true)
            mouseClick(modes.itemAt(1))
            tryCompare(testBridge, "requests", [["encoder", 2]])
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {preference: 2})
            testBridge.videoSettingsPending = false
            tryCompare(modes.itemAt(1), "checked", true)
            clickOutside(menu)
            tryCompare(testBridge, "releases", 1)
        }
        function test_shortcutChoice() {
            const menu = openMenu()
            const peripherals = menu.menuAt(5)
            mouseClick(menu.itemAt(5))
            tryCompare(peripherals, "opened", true)
            const shortcuts = peripherals.menuAt(3)
            mouseClick(peripherals.itemAt(3))
            tryCompare(shortcuts, "opened", true)
            compare(shortcuts.count, 3)
            compare(shortcuts.itemAt(0).checked, true)
            mouseClick(shortcuts.itemAt(1))
            tryCompare(testBridge, "shortcutMode", 1)
            compare(menu.chainVisible, true)
            compare(shortcuts.opened, true)
            compare(shortcuts.itemAt(1).checked, true)
            clickOutside(menu)
            compare(testBridge.releases, 1)
        }
        function test_windowAndFileActions() {
            const menu = openMenu()
            let commands = []
            menu.filesRequested.connect(() => commands.push("files"))
            menu.toggleFullScreenRequested.connect(() => commands.push("fullScreen"))
            const file = findChild(menu, "openFilePanel")
            const fullScreen = findChild(menu, "toggleFullScreen")
            verify(!!file && !!fullScreen, "Both actions are reachable")
            mouseClick(file)
            tryCompare(menu, "chainVisible", false)
            menu.popup(20, 20)
            tryCompare(menu, "opened", true)
            mouseClick(fullScreen)
            tryCompare(menu, "chainVisible", false)
            compare(commands, ["files", "fullScreen"])
            compare(testBridge.releases, 2)
        }
        function test_customAfterPreset() {
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {bitrateMbps: 14, customMbps: 18})
            const menu = openMenu()
            const quality = qualityMenu(menu)
            const slider = openSlider(quality, 4)
            compare(slider.value, 18)
            compare(quality.itemAt(2).checked, true)
            compare(testBridge.requests.length, 0)
            menu.dismiss()
        }
        function test_confirmedSelectionAndIndependentGroups() {
            const menu = openMenu()
            const quality = qualityMenu(menu)
            compare(quality.itemAt(1).text, "8M")
            compare(quality.itemAt(7).text, "30 FPS")
            compare(quality.itemAt(11).text, "144 FPS")
            compare(quality.itemAt(8).checked, true)
            mouseClick(quality.itemAt(2))
            tryCompare(testBridge, "videoSettingsPending", true)
            compare(menu.chainVisible, true)
            compare(quality.opened, true)
            compare(testBridge.requests, [["bitrate", 14, false]])
            compare(quality.itemAt(2).checked, false)
            compare(testBridge.videoOptions.frameRate, 60)
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {bitrateMbps: 14})
            testBridge.videoSettingsPending = false
            tryCompare(quality.itemAt(2), "checked", true)
            tryCompare(quality.itemAt(8), "checked", true)
            compare(menu.chainVisible, true)
            clickOutside(menu)
        }
        function test_positionAfterSettingsReply() {
            testBridge.videoSettingsPending = true
            const menu = openMenu()
            const quality = menu.itemAt(1)
            const files = findChild(menu, "openFilePanel")
            verify(!!quality && !!files, "Menu actions exist")
            const beforeQuality = quality.mapToItem(root, 0, 0)
            const beforeFiles = files.mapToItem(root, 0, 0)
            testBridge.videoSettingsPending = false
            verify(waitForRendering(menu.contentItem), "Render the reply")
            compare(quality.mapToItem(root, 0, 0), beforeQuality)
            compare(files.mapToItem(root, 0, 0), beforeFiles)
            menu.dismiss()
            tryCompare(menu, "chainVisible", false)
            menu.popup(20, 20)
            tryCompare(menu, "opened", true)
            verify(quality.mapToItem(root, 0, 0).y < beforeQuality.y, "Next opening omits the finished status")
        }
        function test_pendingAndRejectedRequest() {
            const menu = openMenu()
            const quality = qualityMenu(menu)
            mouseClick(quality.itemAt(9))
            tryCompare(testBridge, "videoSettingsPending", true)
            compare(menu.chainVisible, true)
            compare(quality.opened, true)
            compare(testBridge.requests, [["fps", 90]])
            compare(testBridge.videoOptions.bitrateMbps, 12)
            compare(quality.itemAt(9).enabled, false)
            compare(quality.itemAt(4).enabled, false)
            compare(quality.itemAt(8).checked, true)
            const position = menu.itemAt(1).mapToItem(root, 0, 0)
            testBridge.videoSettingsNotice = "未能应用画面设置"
            testBridge.videoSettingsPending = false
            tryCompare(quality.itemAt(9), "enabled", true)
            verify(waitForRendering(menu.contentItem), "Render the rejected request")
            compare(menu.itemAt(1).mapToItem(root, 0, 0), position)
            compare(quality.itemAt(9).checked, false)
            clickOutside(menu)
        }
        function test_outsideClickIsConsumed() {
            const menu = openMenu()
            const quality = qualityMenu(menu)
            const slider = openSlider(quality, 4)
            keyClick(Qt.Key_End)
            compare(slider.value, 100)
            const point = Qt.point(menu.margins / 2, Math.min(root.height, root.Window.window.height) / 2)
            verify(!menu.containsOverlayPoint(point), "Click inside the window and outside all three menus")
            mouseClick(root, point.x, point.y)
            tryCompare(menu, "chainVisible", false)
            tryCompare(root, "clicks", 0)
            compare(testBridge.requests.length, 0)
            compare(testBridge.releases, 1)
        }
        function openSlider(parentMenu, index) {
            const editor = parentMenu.menuAt(index)
            verify(!!editor, "Object exists")
            mouseClick(parentMenu.itemAt(index))
            tryCompare(editor, "opened", true)
            const slider = findChild(editor, "settingSlider")
            verify(!!slider, "Object exists")
            tryCompare(slider, "activeFocus", true)
            return slider
        }

        function test_bitrateSlider() {
            const menu = openMenu()
            const quality = qualityMenu(menu)
            const slider = openSlider(quality, 4)
            const readout = findChild(quality.menuAt(4), "settingReadout")
            verify(!!readout, "Object exists")
            compare(slider.value, 12)
            keyClick(Qt.Key_Home)
            compare(slider.value, 1)
            keyClick(Qt.Key_End)
            compare(slider.value, 100)
            keyClick(Qt.Key_Left)
            compare(readout.text, "99 Mbps")
            keyClick(Qt.Key_Escape)
            tryCompare(quality.menuAt(4), "visible", false)
            compare(menu.chainVisible, true)
            compare(testBridge.requests.length, 0)
            openSlider(quality, 4)
            compare(slider.value, 12)
            keyClick(Qt.Key_Right)
            compare(slider.value, 13)
            compare(testBridge.requests.length, 0)
            keyClick(Qt.Key_Return)
            compare(menu.chainVisible, true)
            compare(testBridge.requests, [["bitrate", 13, true]])
            compare(testBridge.videoOptions.frameRate, 60)
            clickOutside(menu)
        }

        function test_mouseSpeedSlider() {
            const menu = openMenu()
            const peripherals = menu.menuAt(5)
            verify(!!peripherals, "Object exists")
            mouseClick(menu.itemAt(5))
            tryCompare(peripherals, "opened", true)
            const slider = openSlider(peripherals, 1)
            compare(slider.value, 100)
            keyClick(Qt.Key_Home)
            compare(slider.value, 10)
            keyClick(Qt.Key_End)
            compare(slider.value, 300)
            mouseDrag(slider, slider.width - 16, slider.height / 2, -120, 0)
            tryVerify(() => slider.value < 300 && slider.value > 10)
            compare(slider.value, Math.round(slider.value))
            compare(testBridge.gameMouseSpeedPercent, 100)
            const preview = slider.value
            const apply = findChild(peripherals.menuAt(1), "applyButton")
            verify(!!apply, "Object exists")
            mouseClick(apply)
            tryCompare(testBridge, "gameMouseSpeedPercent", preview)
            compare(menu.chainVisible, true)
            compare(peripherals.menuAt(1).opened, true)
            compare(testBridge.requests.length, 0)
            mouseClick(peripherals.itemAt(2))
            tryCompare(testBridge, "gameMouseSpeedPercent", 100)
            compare(menu.chainVisible, true)
            clickOutside(menu)
        }
        function test_smallWindowScrolling() {
            root.Window.window.height = 360
            const menu = openMenu()
            const quality = qualityMenu(menu)
            verify(quality.height <= 344)
            mouseWheel(quality.contentItem, 100, 150, 0, -1200)
            tryVerify(() => quality.contentItem.contentY > 0)
            tryCompare(quality.contentItem, "moving", false)
            const item = quality.itemAt(11)
            const position = item.mapToItem(quality.contentItem, 0, 0)
            verify(position.y >= 0 && position.y + item.height <= quality.contentItem.height)
            mouseClick(item)
            tryCompare(testBridge, "videoSettingsPending", true)
            compare(testBridge.requests, [["fps", 144]])
        }
        function cleanup() {
            root.Window.window.height = root.normalHeight
        }
        function test_keyboardAndRightEdge() {
            const menu = openMenu(root.width - 30)
            menu.forceActiveFocus()
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Right)
            const quality = menu.menuAt(1)
            tryCompare(quality, "opened", true)
            const pos = quality.contentItem.mapToItem(root, 0, 0)
            verify(pos.x >= 0)
            verify(pos.x + quality.contentItem.width <= root.width)
            keyClick(Qt.Key_Escape)
            tryCompare(quality, "visible", false)
            compare(menu.chainVisible, true)
            keyClick(Qt.Key_Escape)
            tryCompare(menu, "chainVisible", false)
        }
    }
}
