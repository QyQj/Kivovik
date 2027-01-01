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
        property bool allowDecodeSkipping: true
        property bool allowRenderSkipping: true
        property bool videoSettingsPending: false
        property string videoSettingsNotice: ""
        property int shortcutMode: 0
        property string statusPlacement: "title"
        property int preferredMouseMode: 0
        property int gameTurnMode: 3
        property bool cursorTurnAvailable: true
        property bool rawTurnAvailable: true
        property int cursorRendering: 0
        property int gameMouseSpeedPercent: 100
        property int releases: 0
        property var requests: []
        property var videoOptions: ({})
        function release() { releases++ }
        function disconnectSession() { requests = [["disconnect"]] }
        function changeVideoResolution(width, height) { requests = [["resolution", width, height]] }
        function changeCaptureBackend(value) { requests = [["capture", value]] }
        function changeEncodeSkipping(value) { requests = [["encodeSkipping", value]]; videoSettingsPending = true }
        function changeVideoChroma(value) { requests = [["chroma", value]]; videoSettingsPending = true }
        function changeVideoCodec(value) { requests = [["codec", value]]; videoSettingsPending = true }
        function changeVideoEncoder(value) { requests = [["encoder", value]]; videoSettingsPending = true }
        function changeVideoFrameRate(value) { requests = [["fps", value]]; videoSettingsPending = true }
        function changeVideoBitrate(value, custom) { requests = requests.concat([["bitrate", value, custom]]); videoSettingsPending = true }
    }
    Window { id: testWindow; width: 1000; height: 720 }
    Component {
        id: menuComponent
        ControlCenterMenu {
            bridge: testBridge
            targetWindow: testWindow
            inputPaused: false
            screenTabs: ScreenTabs { bridge: testBridge; visible: false }
        }
    }
    Component { id: bitrateComponent; BitrateMenu { bridge: testBridge } }
    Component { id: frameRateComponent; FrameRateMenu { bridge: testBridge } }
    Component { id: resolutionComponent; ResolutionMenu { bridge: testBridge } }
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
            testBridge.preferredMouseMode = 0
            testBridge.allowDecodeSkipping = true
            testBridge.allowRenderSkipping = true
            testBridge.gameTurnMode = 3
            testBridge.cursorTurnAvailable = true
            testBridge.rawTurnAvailable = true
            testBridge.shortcutMode = 0
            testBridge.statusPlacement = "title"
            testBridge.requests = []
            testBridge.gameMouseSpeedPercent = 100
            testBridge.videoSettingsPending = false
            testBridge.videoSettingsNotice = ""
            testBridge.videoOptions = {
                codecs: [{label: "H.264", value: 0, hardware: true, software: true}], codec: 0,
                preference: 0, resolutions: [{label: "1920 × 1080", value: "native", width: 1920, height: 1080}],
                display: "native", capture: 0, canUseDxgi: true, canUseWgc: true,
                bitrateMbps: 12, frameRate: 60, minFrameRate: 15, maxFrameRate: 144, canSelectFrameRate: true,
                chroma444: false, canSelectChroma444: true, roiEnabled: false,
                allowEncodeSkipping: true, canSelectEncodeSkipping: true,
                canUseAmfRoi: true, videoEncrypted: true,
                canSelectVideoEncryption: true, canRenderLocalCursor: true
            }
        }
        function openMenu(component = menuComponent, x = 20) {
            const menu = createTemporaryObject(component, root)
            verify(!!menu, "Component exists")
            menu.popup(x, 20)
            tryCompare(menu, "opened", true)
            return menu
        }
        function openSection(menu, title) {
            for (let i = 0; i < menu.count; ++i) {
                const section = menu.menuAt(i)
                if (!section || section.title !== title) continue
                mouseClick(menu.itemAt(i))
                tryCompare(section, "opened", true)
                return section
            }
            fail("No menu section " + title)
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
            const sound = openSection(menu, qsTr("键鼠与声音"))
            const quality = sound.menuAt(9)
            verify(!!quality, "Audio quality menu exists")
            compare(quality.enabled, false)
            testBridge.adaptiveAudio = true
            tryCompare(quality, "enabled", true)
            mouseClick(sound.itemAt(9))
            tryCompare(quality, "opened", true)
            mouseClick(quality.itemAt(2))
            tryCompare(testBridge, "audioPreference", 2)
            testBridge.audioStatus = "播放中 · 标准 · 128 kbps"
            tryCompare(sound.itemAt(7), "text", testBridge.audioStatus)
            compare(quality.selectedValue, 2)
        }
        function test_audioPermissionAndPlayback_data() {
            return [{ tag: "mute", playing: true }, { tag: "resume", playing: false }]
        }
        function test_audioPermissionAndPlayback(data) {
            const menu = openMenu()
            const sound = openSection(menu, qsTr("键鼠与声音"))
            const toggle = findChild(sound, "playSystemAudio")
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
            const quality = openSection(menu, qsTr("画质与编码"))
            const chroma = quality.menuAt(0)
            verify(!!chroma, "Object exists")
            mouseClick(quality.itemAt(0))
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
            const encoder = openSection(openSection(menu, qsTr("画质与编码")), qsTr("编码"))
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
        function test_mouseModeChoice() {
            testBridge.gameMouseSpeedPercent = 45
            const menu = openMenu()
            const peripherals = openSection(menu, qsTr("键鼠与声音"))
            const modes = peripherals.menuAt(0)
            verify(!!modes, "Object exists")
            tryCompare(modes, "title", qsTr("鼠标模式"))
            mouseClick(peripherals.itemAt(0))
            tryCompare(modes, "opened", true)
            tryCompare(modes, "count", 3)
            tryCompare(modes.itemAt(0), "text", qsTr("自动切换"))
            tryCompare(modes.itemAt(1), "text", qsTr("桌面指针"))
            tryCompare(modes.itemAt(2), "text", qsTr("游戏鼠标"))
            tryCompare(modes.itemAt(0), "checked", true)
            for (const choice of [1, 2, 0]) {
                mouseClick(modes.itemAt(choice))
                tryCompare(testBridge, "preferredMouseMode", choice)
                tryCompare(modes, "opened", true)
                for (let i = 0; i < modes.count; ++i)
                    tryCompare(modes.itemAt(i), "checked", i === choice)
            }
            tryCompare(testBridge, "gameMouseSpeedPercent", 45)
            tryCompare(testBridge, "cursorRendering", 0)
            tryCompare(testBridge, "requests", [])
            clickOutside(menu)
        }
        function test_cursorTurnChoice() {
            testBridge.preferredMouseMode = 2
            testBridge.gameMouseSpeedPercent = 55
            const menu = openMenu()
            const peripherals = openSection(menu, qsTr("键鼠与声音"))
            const turns = peripherals.menuAt(4)
            verify(!!turns, "Object exists")
            tryCompare(turns, "title", qsTr("游戏右键转向"))
            mouseClick(peripherals.itemAt(4))
            tryCompare(turns, "opened", true)
            tryCompare(turns, "count", 2)
            tryCompare(turns.itemAt(0), "text", qsTr("原始相对位移"))
            tryCompare(turns.itemAt(1), "text", qsTr("控制端速度曲线"))
            tryCompare(turns.itemAt(0), "checked", true)
            for (const choice of [1, 0]) {
                mouseClick(turns.itemAt(choice))
                tryCompare(testBridge, "gameTurnMode", choice === 0 ? 3 : 2)
                for (let i = 0; i < turns.count; ++i)
                    tryCompare(turns.itemAt(i), "checked", i === choice)
                tryCompare(testBridge, "preferredMouseMode", 2)
                tryCompare(testBridge, "gameMouseSpeedPercent", 55)
            }
            testBridge.rawTurnAvailable = false
            tryCompare(turns.itemAt(0), "enabled", false)
            tryCompare(turns.itemAt(0), "text", qsTr("原始相对位移（需更新被控端）"))
            tryCompare(turns.itemAt(1), "enabled", true)
            testBridge.cursorTurnAvailable = false
            tryCompare(turns.itemAt(1), "enabled", false)
            tryCompare(turns.itemAt(0), "checked", false)
            tryCompare(turns.itemAt(1), "checked", false)
            tryCompare(testBridge, "gameTurnMode", 3)
            testBridge.cursorTurnAvailable = true
            testBridge.rawTurnAvailable = true
            tryCompare(turns.itemAt(0), "checked", true)
            clickOutside(menu)
        }
        function test_shortcutChoice() {
            const menu = openMenu()
            const peripherals = openSection(menu, qsTr("键鼠与声音"))
            const shortcuts = peripherals.menuAt(5)
            mouseClick(peripherals.itemAt(5))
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
        function test_independentCapture_data() {
            return [{tag: "DXGI", dxgi: true, wgc: false}, {tag: "WGC", dxgi: false, wgc: true},
                    {tag: "both", dxgi: true, wgc: true}, {tag: "GDI", dxgi: false, wgc: false}]
        }
        function test_independentCapture(data) {
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {
                canUseDxgi: data.dxgi, canUseWgc: data.wgc, capture: data.wgc || !data.dxgi ? 0 : 1
            })
            const menu = openMenu()
            const capture = openSection(openSection(menu, qsTr("画质与编码")), qsTr("桌面采集"))
            if (!data.dxgi && !data.wgc) {
                compare(capture.count, 1)
                compare(capture.itemAt(0).text, qsTr("GDI 软件采集"))
                compare(capture.itemAt(0).enabled, false)
            } else {
                compare(capture.itemAt(0).enabled, data.wgc)
                compare(capture.itemAt(1).enabled, data.dxgi)
                if (data.dxgi && data.wgc) {
                    mouseClick(capture.itemAt(1))
                    compare(testBridge.requests, [["capture", 1]])
                }
            }
            menu.dismiss()
        }
        function test_controlCenterContents() {
            const menu = openMenu()
            const groups = []
            for (let i = 0; i < menu.count; ++i) {
                const submenu = menu.menuAt(i)
                if (submenu)
                    groups.push(submenu.title)
            }
            compare(groups, ["分辨率  ·  1920 × 1080", "帧率上限  ·  60 FPS", "码率上限  ·  12 Mbps",
                             "画质与编码", "屏幕与隐私", "键鼠与声音", "工具"])
            compare(findChild(menu, "restoreAllScreens").visible, false)
            compare(findChild(menu, "virtualDisplaySettings").text, qsTr("虚拟屏与隐私…"))
            compare(menu.itemAt(menu.count - 1).text, qsTr("断开连接"))
            const quality = openSection(menu, qsTr("画质与编码"))
            compare(quality.count, 7)
            compare(quality.menuAt(0).title, qsTr("色度采样"))
            compare(quality.itemAt(1).text, qsTr("静止区域优先"))
            clickOutside(menu)
            compare(testBridge.releases, 1)
        }
        function test_statusPlacement() {
            const menu = openMenu()
            const title = findChild(menu, "placement_title")
            const floating = findChild(menu, "placement_floating")
            const bottom = findChild(menu, "placement_bottom")
            verify(!!title && !!floating && !!bottom)
            compare(title.checked, true)
            mouseClick(floating)
            tryCompare(testBridge, "statusPlacement", "floating")
            compare(menu.opened, true)
            floating.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Right)
            tryCompare(bottom, "activeFocus", true)
            keyClick(Qt.Key_Space)
            tryCompare(testBridge, "statusPlacement", "bottom")
            compare(bottom.checked, true)
            compare(floating.checked, false)
            testBridge.statusPlacement = "title"
            tryCompare(title, "checked", true)
            compare(testBridge.requests.length, 0)
        }
        function test_qualityShortcuts_data() {
            return [{tag: "resolution", index: 2, option: 0, request: ["resolution", 1920, 1080]},
                    {tag: "fps", index: 3, option: 1, request: ["fps", 30]},
                    {tag: "bitrate", index: 4, option: 2, request: ["bitrate", 14, false]}]
        }
        function test_qualityShortcuts(data) {
            const menu = openMenu()
            const choices = menu.menuAt(data.index)
            verify(!!choices)
            mouseClick(menu.itemAt(data.index))
            tryCompare(choices, "opened", true)
            mouseClick(choices.itemAt(data.option))
            tryCompare(testBridge, "requests", [data.request])
            compare(testBridge.releases, 1)
        }
        function test_encodeSkipping() {
            const menu = openMenu()
            const quality = openSection(menu, qsTr("画质与编码"))
            const encode = quality.itemAt(2)
            verify(!!encode, "Encode skipping control exists")
            compare(encode.text, qsTr("允许编码跳帧"))
            compare(encode.checked, true)
            mouseClick(encode)
            tryCompare(testBridge, "requests", [["encodeSkipping", false]])
            tryCompare(encode, "enabled", false)
            compare(encode.checked, true)
            compare(quality.itemAt(3).enabled, true)
            compare(quality.itemAt(4).enabled, true)
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {allowEncodeSkipping: false})
            testBridge.videoSettingsPending = false
            tryCompare(encode, "checked", false)
            mouseClick(encode)
            tryCompare(testBridge, "requests", [["encodeSkipping", true]])
            testBridge.videoSettingsPending = false
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {canSelectEncodeSkipping: false})
            tryCompare(encode, "enabled", false)
            compare(testBridge.allowDecodeSkipping, true)
            compare(testBridge.allowRenderSkipping, true)
            clickOutside(menu)
        }
        function test_independentFrameSkipping() {
            const menu = openMenu()
            const quality = openSection(menu, qsTr("画质与编码"))
            const decode = quality.itemAt(3)
            const render = quality.itemAt(4)
            verify(!!decode && !!render, "Both frame skipping controls exist")
            compare(decode.text, qsTr("允许解码跳帧"))
            compare(render.text, qsTr("允许渲染跳帧"))
            compare(decode.checked, true)
            compare(render.checked, true)
            mouseClick(decode)
            tryCompare(testBridge, "allowDecodeSkipping", false)
            tryCompare(decode, "checked", false)
            compare(render.checked, true)
            mouseClick(render)
            tryCompare(testBridge, "allowRenderSkipping", false)
            compare(decode.checked, false)
            mouseClick(decode)
            tryCompare(decode, "checked", true)
            compare(render.checked, false)
            mouseClick(render)
            tryCompare(render, "checked", true)
            compare(testBridge.requests, [])
            clickOutside(menu)
        }
        function test_customAfterPreset() {
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {bitrateMbps: 14, customMbps: 18})
            const menu = openMenu(bitrateComponent)
            const slider = openSlider(menu, 4)
            compare(slider.value, 18)
            compare(menu.itemAt(2).checked, true)
            compare(testBridge.requests.length, 0)
            menu.dismiss()
        }
        function test_programmaticMenuChoice() {
            const menu = openMenu(bitrateComponent)
            const option = menu.itemAt(2)
            verify(!!option, "Object exists")
            option.click()
            tryCompare(testBridge, "requests", [["bitrate", 14, false]])
            compare(option.checked, false)
        }
        function test_confirmedSelectionAndIndependentGroups() {
            const bitrate = openMenu(bitrateComponent)
            compare(bitrate.itemAt(1).text, "8M")
            mouseClick(bitrate.itemAt(2))
            tryCompare(testBridge, "videoSettingsPending", true)
            compare(bitrate.opened, true)
            compare(testBridge.requests, [["bitrate", 14, false]])
            compare(bitrate.itemAt(2).checked, false)
            compare(bitrate.itemAt(4).enabled, false)
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {bitrateMbps: 14})
            testBridge.videoSettingsPending = false
            tryCompare(bitrate.itemAt(2), "checked", true)
            clickOutside(bitrate)

            const frameRate = openMenu(frameRateComponent)
            compare(frameRate.itemAt(1).text, "30 FPS")
            compare(frameRate.itemAt(5).text, "144 FPS")
            compare(frameRate.itemAt(2).checked, true)
            clickOutside(frameRate)
        }
        function test_positionAfterSettingsReply() {
            testBridge.videoSettingsPending = true
            const menu = openMenu()
            const quality = menu.itemAt(2)
            const disconnect = menu.itemAt(menu.count - 1)
            verify(!!quality && !!disconnect, "Menu actions exist")
            const beforeQuality = quality.mapToItem(root, 0, 0)
            const beforeDisconnect = disconnect.mapToItem(root, 0, 0)
            testBridge.videoSettingsPending = false
            verify(waitForRendering(menu.contentItem), "Render the reply")
            compare(quality.mapToItem(root, 0, 0), beforeQuality)
            compare(disconnect.mapToItem(root, 0, 0), beforeDisconnect)
            menu.dismiss()
            tryCompare(menu, "chainVisible", false)
            menu.popup(20, 20)
            tryCompare(menu, "opened", true)
            verify(quality.mapToItem(root, 0, 0).y < beforeQuality.y, "Next opening omits the finished status")
        }
        function test_pendingAndRejectedRequest() {
            const menu = openMenu(frameRateComponent)
            mouseClick(menu.itemAt(3))
            tryCompare(testBridge, "videoSettingsPending", true)
            compare(menu.chainVisible, true)
            compare(menu.opened, true)
            compare(testBridge.requests, [["fps", 90]])
            compare(testBridge.videoOptions.bitrateMbps, 12)
            compare(menu.itemAt(3).enabled, false)
            compare(menu.itemAt(2).checked, true)
            const position = menu.itemAt(1).mapToItem(root, 0, 0)
            testBridge.videoSettingsNotice = "未能应用画面设置"
            testBridge.videoSettingsPending = false
            tryCompare(menu.itemAt(3), "enabled", true)
            verify(waitForRendering(menu.contentItem), "Render the rejected request")
            compare(menu.itemAt(1).mapToItem(root, 0, 0), position)
            compare(menu.itemAt(3).checked, false)
            clickOutside(menu)
        }
        function test_outsideClickIsConsumed() {
            const menu = openMenu()
            const peripherals = openSection(menu, qsTr("键鼠与声音"))
            const slider = openSlider(peripherals, 2)
            keyClick(Qt.Key_End)
            compare(slider.value, 300)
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
            const menu = openMenu(bitrateComponent)
            const slider = openSlider(menu, 4)
            const readout = findChild(menu.menuAt(4), "settingReadout")
            verify(!!readout, "Object exists")
            compare(slider.value, 12)
            keyClick(Qt.Key_Home)
            compare(slider.value, 1)
            keyClick(Qt.Key_End)
            compare(slider.value, 100)
            keyClick(Qt.Key_Left)
            compare(readout.text, "99 Mbps")
            keyClick(Qt.Key_Escape)
            tryCompare(menu.menuAt(4), "visible", false)
            compare(menu.chainVisible, true)
            compare(testBridge.requests.length, 0)
            openSlider(menu, 4)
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
            const peripherals = openSection(menu, qsTr("键鼠与声音"))
            const slider = openSlider(peripherals, 2)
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
            const apply = findChild(peripherals.menuAt(2), "applyButton")
            verify(!!apply, "Object exists")
            mouseClick(apply)
            tryCompare(testBridge, "gameMouseSpeedPercent", preview)
            compare(menu.chainVisible, true)
            compare(peripherals.menuAt(2).opened, true)
            compare(testBridge.requests.length, 0)
            mouseClick(peripherals.itemAt(3))
            tryCompare(testBridge, "gameMouseSpeedPercent", 100)
            compare(menu.chainVisible, true)
            clickOutside(menu)
        }
        function test_smallWindowCommands() {
            root.Window.window.height = 360
            const menu = openMenu()
            verify(menu.height <= 344)
            mouseWheel(menu.contentItem, 100, 150, 0, -1200)
            tryVerify(() => menu.contentItem.contentY > 0)
            tryCompare(menu.contentItem, "moving", false)
            const disconnect = findChild(menu, "disconnectSession")
            const point = disconnect.mapToItem(menu.contentItem, 0, 0)
            verify(point.y >= 0 && point.y + disconnect.height <= menu.contentItem.height)
            mouseClick(disconnect)
            tryCompare(testBridge, "requests", [["disconnect"]])
            compare(root.clicks, 0)
        }
        function test_smallWindowScrolling() {
            root.Window.window.height = 360
            const modes = Array.from({length: 15}, (_, i) => ({
                label: (1280 + i * 16) + " × 720", value: i, width: 1280 + i * 16, height: 720
            }))
            testBridge.videoOptions = Object.assign({}, testBridge.videoOptions, {resolutions: modes})
            const menu = openMenu(resolutionComponent)
            verify(menu.height <= 344)
            mouseWheel(menu.contentItem, 100, 150, 0, -1200)
            tryVerify(() => menu.contentItem.contentY > 0)
            tryCompare(menu.contentItem, "moving", false)
            const item = menu.itemAt(menu.count - 1)
            const position = item.mapToItem(menu.contentItem, 0, 0)
            verify(position.y >= 0 && position.y + item.height <= menu.contentItem.height)
            mouseClick(item)
            tryCompare(testBridge, "requests", [["resolution", 1504, 720]])
        }
        function cleanup() {
            root.Window.window.height = root.normalHeight
        }
        function test_keyboardAndRightEdge() {
            const menu = openMenu(menuComponent, root.width - 30)
            menu.forceActiveFocus()
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Right)
            const resolution = menu.menuAt(2)
            tryCompare(resolution, "opened", true)
            const pos = resolution.contentItem.mapToItem(root, 0, 0)
            verify(pos.x >= 0)
            verify(pos.x + resolution.contentItem.width <= root.width)
            keyClick(Qt.Key_Escape)
            tryCompare(resolution, "visible", false)
            compare(menu.chainVisible, true)
            keyClick(Qt.Key_Escape)
            tryCompare(menu, "chainVisible", false)
        }
    }
}
