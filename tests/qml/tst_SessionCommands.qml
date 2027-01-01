import QtQuick
import QtQuick.Controls
import QtTest
import "../../qml/remote"

Item {
    id: root
    width: 1440
    height: 460

    Window { id: target; width: root.width; height: root.height }
    Component {
        id: panel

        Item {
            id: fixture
            width: root.width
            height: root.height
            property alias bridge: stub
            property alias commands: commands
            property alias tabs: tabs
            property alias titleBar: titleBar
            property alias floatingBar: floatingBar
            property bool fullScreen: false
            property int statusWidth: 156
            property string lastAction: ""

            QtObject {
                id: stub
                property string peerName: "Studio"
                property int actionLabelMode: 0
                property bool controlling: true
                property bool videoSettingsPending: false
                property int releases: 0
                property var selected: []
                property var videoOptions: ({
                    screens: [], codecs: [{}], display: "1080p",
                    resolutions: [{label: "1920 × 1080", value: "1080p", width: 1920, height: 1080}],
                    canSelectFrameRate: true, minFrameRate: 30, maxFrameRate: 120,
                    frameRate: 60, bitrateMbps: 30, canUseVirtualDisplay: true, virtualCount: 0
                })
                function release() { ++releases }
                function selectRemoteScreen(number, slot) { selected = [number, slot] }
            }
            ScreenTabs { id: tabs; bridge: stub }
            TitleBarActions {
                id: commands
                bridge: stub
                screenTabs: tabs
                fullScreen: fixture.fullScreen
                onFullScreenRequested: fixture.fullScreen = !fixture.fullScreen
                onFilesRequested: fixture.lastAction = "files"
                onControlCenterRequested: fixture.lastAction = "center"
            }
            RemoteTitleBar {
                id: titleBar
                width: parent.width
                targetWindow: target
                quickActions: commands
                statusWidth: fixture.statusWidth
                menuOpen: commands.menuOpen || tabs.menuOpen
                visible: !fixture.fullScreen
            }
            FullScreenBar {
                id: floatingBar
                quickActions: commands
                released: false
                visible: fixture.fullScreen
                onResumeRequested: released = false
            }
        }
    }

    TestCase {
        name: "SessionCommands"
        when: windowShown

        function screens(count) {
            return Array.from({length: count}, (_, i) => ({
                number: i + 1, slot: -1, primary: i === 0, current: i === 0,
                width: 1920, height: 1080, refreshMilliHz: 60000
            }))
        }
        function setOptions(panel, changes) {
            panel.bridge.videoOptions = Object.assign({}, panel.bridge.videoOptions, changes)
        }
        function makePanel(count) {
            const view = createTemporaryObject(panel, root)
            verify(!!view, "Component exists")
            setOptions(view, {screens: screens(count)})
            return view
        }
        function button(view, name) {
            const item = findChild(view, name)
            verify(!!item, "Object exists")
            return item
        }

        function test_layout_data() {
            return [
                {tag: "minimum", width: 580, status: 86, count: 3},
                {tag: "minimum-menu", width: 580, status: 86, count: 4, menu: true},
                {tag: "bottom", width: 580, status: 0, count: 2},
                {tag: "middle", width: 760, status: 138, count: 4},
                {tag: "normal", width: 1120, status: 156, count: 2},
                {tag: "wide", width: 1920, status: 230, count: 7},
                {tag: "full", width: 1440, status: 0, count: 2, fullScreen: true},
                {tag: "full-menu", width: 580, status: 0, count: 16, fullScreen: true, menu: true}
            ]
        }
        function test_layout(data) {
            const view = makePanel(data.count)
            view.width = data.width
            view.statusWidth = data.status
            view.bridge.peerName = "工作室主机 - Workstation-001"
            view.fullScreen = !!data.fullScreen
            const commands = button(view, "sessionCommands")
            verify(waitForRendering(view.fullScreen ? view.floatingBar : view.titleBar))
            tryVerify(() => commands.x >= view.tabs.width && commands.x + commands.width <= view.commands.width)
            if (!view.fullScreen) {
                tryVerify(() => view.titleBar.dragRegion.width >= 24 && view.titleBar.dragRegion.height === 48)
                tryVerify(() => view.commands.mapToItem(view.titleBar, 0, 0).x >= view.titleBar.statusX + data.status)
            }
            if (data.width >= 1120) {
                tryCompare(view.commands, "showValues", true)
                tryCompare(view.commands, "denseValues", false)
            }
            tryCompare(view.tabs, "overflow", !!data.menu)
        }

        function test_commandPreference() {
            const view = makePanel(2)
            const full = button(view, "fullScreenButton")
            const files = button(view, "fileTransferButton")
            const center = button(view, "controlCenterButton")
            const toggle = button(view, "actionLabelToggle")
            tryCompare(full, "compact", false)
            tryVerify(() => full.x < files.x && files.x < center.x && center.x < toggle.x)
            mouseClick(toggle)
            tryCompare(view.bridge, "actionLabelMode", 2)
            for (const command of [full, files, center]) {
                tryCompare(command, "compact", true)
                verify(command.Accessible.name.includes(command.text))
                verify(command.ToolTip.text.includes(command.text))
            }
            toggle.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Return)
            tryCompare(view.bridge, "actionLabelMode", 1)
            view.width = 580
            view.statusWidth = 86
            tryCompare(toggle, "visible", false)
            tryCompare(center, "compact", true)
            tryCompare(view.bridge, "actionLabelMode", 1)
            view.width = 1120
            tryCompare(center, "compact", false)
            tryCompare(toggle, "visible", true)
            full.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Right)
            tryCompare(files, "activeFocus", true)
            keyClick(Qt.Key_Return)
            tryCompare(view, "lastAction", "files")
            keyClick(Qt.Key_Tab)
            tryCompare(center, "activeFocus", true)
            keyClick(Qt.Key_Space)
            tryCompare(view, "lastAction", "center")
        }

        function test_screenPicker() {
            const view = makePanel(3)
            view.width = 580
            view.statusWidth = 86
            const picker = button(view, "screenPicker")
            const tab = button(view, "screenTab0")
            tryCompare(tab, "visible", true)
            tryCompare(picker, "visible", false)
            tryVerify(() => view.titleBar.dragRegion.width >= 24 && view.titleBar.dragRegion.height === 48)
            setOptions(view, {screens: screens(5)})
            tryCompare(picker, "visible", true)
            picker.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Down)
            tryCompare(picker.menu, "opened", true)
            tryCompare(view.bridge, "releases", 1)
            tryCompare(view.tabs, "menuOpen", true)
            const second = picker.menu.itemAt(1)
            verify(!!second, "Object exists")
            second.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Return)
            tryCompare(view.bridge, "selected", [2, -1])
            tryCompare(view.tabs, "menuOpen", false)
            tryCompare(view.tabs, "current", 0)
            view.bridge.videoSettingsPending = true
            tryCompare(picker, "enabled", false)
            view.bridge.videoSettingsPending = false
            mouseClick(picker)
            tryCompare(picker.menu, "opened", true)
            tryCompare(picker.menu.itemAt(0), "checked", true)
            tryCompare(picker.menu.itemAt(1), "checked", false)
            setOptions(view, {signInDesktop: true})
            tryCompare(view.tabs, "menuOpen", false)
            tryCompare(view.tabs, "visible", false)
            tryCompare(button(view, "fileTransferButton"), "enabled", false)
        }

        function test_restrictedPicker() {
            const view = makePanel(6)
            view.width = 580
            view.statusWidth = 86
            const displays = screens(6)
            displays[1].slot = 0
            displays[1].width = 1921
            setOptions(view, {screens: displays, supportsOddSize: false})
            const picker = button(view, "screenPicker")
            tryCompare(picker, "visible", true)
            verify(waitForRendering(picker))
            mouseClick(picker)
            tryCompare(picker.menu, "opened", true)
            const odd = picker.menu.itemAt(1)
            verify(!!odd, "Object exists")
            verify(odd.text.includes(qsTr("软件编码")))
            mouseClick(odd)
            tryCompare(view.tabs, "menuOpen", false)
            tryCompare(view.bridge, "selected", [])
            setOptions(view, {privacy: true})
            mouseClick(picker)
            tryCompare(picker.menu, "opened", true)
            tryCompare(picker.menu.itemAt(1), "enabled", false)
            keyClick(Qt.Key_Escape)
            tryCompare(view.tabs, "menuOpen", false)
            setOptions(view, {privacy: false, supportsOddSize: true})
            mouseClick(picker)
            tryCompare(picker.menu, "opened", true)
            mouseClick(picker.menu.itemAt(1))
            tryCompare(view.bridge, "selected", [2, 0])
            tryCompare(view.tabs, "current", 0)
        }

        function test_fullScreenPin() {
            const view = makePanel(2)
            const full = button(view, "fullScreenButton")
            const pin = button(view, "pinFullScreenBar")
            const toggle = button(view, "actionLabelToggle")
            const resume = button(view, "resumeInput")
            mouseClick(toggle)
            tryCompare(view.bridge, "actionLabelMode", 2)
            mouseClick(full)
            tryCompare(view, "fullScreen", true)
            tryCompare(full, "text", qsTr("退出全屏"))
            tryCompare(full, "compact", true)
            tryCompare(pin, "visible", true)
            tryCompare(view.floatingBar, "pinned", false)
            verify(waitForRendering(pin))
            mouseClick(pin)
            tryCompare(view.floatingBar, "pinned", true)
            pin.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(view.floatingBar, "pinned", false)
            view.floatingBar.released = true
            tryCompare(resume, "visible", true)
            verify(waitForRendering(resume))
            mouseClick(resume)
            tryCompare(view.floatingBar, "released", false)
            verify(waitForRendering(full))
            mouseClick(full)
            tryCompare(view, "fullScreen", false)
            tryCompare(view.bridge, "actionLabelMode", 2)
        }
    }
}
