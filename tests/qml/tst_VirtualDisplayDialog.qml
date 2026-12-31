import QtQuick
import QtTest
import "../../qml/remote"

Item {
    id: root
    width: 680
    height: 520

    QtObject {
        id: bridge
        property var videoOptions: ({})
        property bool videoSettingsPending: false
        property var request: []
        function changeVirtualDisplay(w, h, rate, bits, hdr, privacy) { request = [w, h, rate, bits, hdr, privacy] }
        function changeVideoResolution(w, h) { request = [w, h] }
    }

    Component {
        id: dialogComponent
        VirtualDisplayDialog { bridge: testBridge }
    }
    readonly property QtObject testBridge: bridge

    TestCase {
        name: "VirtualDisplayDialog"
        when: windowShown

        function openDialog(options) {
            bridge.videoOptions = options
            bridge.videoSettingsPending = false
            bridge.request = []
            const dialog = createTemporaryObject(dialogComponent, root)
            verify(!!dialog, "Dialog exists")
            dialog.open()
            tryCompare(dialog, "opened", true)
            return dialog
        }

        function control(dialog, name) {
            const item = findChild(dialog, name)
            verify(!!item, name)
            return item
        }

        function test_customOutput() {
            const dialog = openDialog({canUseVirtualDisplay: true})
            control(dialog, "virtualWidth").text = "2026"
            control(dialog, "virtualHeight").text = "1140"
            control(dialog, "virtualRefresh").text = "73.5"
            control(dialog, "virtualColor").currentIndex = 2
            const privacy = control(dialog, "virtualPrivacy")
            mouseClick(privacy)
            tryCompare(privacy, "checked", true)
            mouseClick(control(dialog, "applyVirtualDisplay"))
            tryCompare(bridge, "request", [2026, 1140, 73500, 10, true, true])
        }

        function test_oddDisplay() {
            const dialog = openDialog({canUseVirtualDisplay: true, supportsOddSize: true})
            control(dialog, "virtualWidth").text = "2031"
            control(dialog, "virtualHeight").text = "1111"
            mouseClick(control(dialog, "applyVirtualDisplay"))
            tryCompare(bridge, "request", [2031, 1111, 60000, 8, false, false])
        }

        function test_invalidAndPending() {
            const dialog = openDialog({canUseVirtualDisplay: true})
            const apply = control(dialog, "applyVirtualDisplay")
            const width = control(dialog, "virtualWidth")
            const height = control(dialog, "virtualHeight")
            const refresh = control(dialog, "virtualRefresh")
            width.text = "1921"
            compare(apply.enabled, false)
            width.text = "8192"
            height.text = "8192"
            compare(apply.enabled, false)
            height.text = "4320"
            refresh.text = "1000.001"
            compare(apply.enabled, false)
            refresh.text = "59.94"
            compare(apply.enabled, true)
            bridge.videoSettingsPending = true
            compare(apply.enabled, false)
        }

        function test_editActiveOutput() {
            const dialog = openDialog({canUseVirtualDisplay: true, virtualDisplay: true, width: 2560, height: 1440,
                                      bitsPerChannel: 10, hdr: true, refreshMilliHz: 119880, privacy: true})
            const apply = control(dialog, "applyVirtualDisplay")
            const width = control(dialog, "virtualWidth")
            const height = control(dialog, "virtualHeight")
            const refresh = control(dialog, "virtualRefresh")
            const color = control(dialog, "virtualColor")
            const privacy = control(dialog, "virtualPrivacy")
            compare(width.enabled, true)
            compare(width.text, "2560")
            compare(height.text, "1440")
            compare(refresh.text, "119.88")
            compare(color.enabled, true)
            compare(privacy.checked, true)
            compare(apply.enabled, false)
            color.currentIndex = 1
            compare(apply.enabled, true)
            width.text = "1920"
            height.text = "1080"
            refresh.text = "59.94"
            mouseClick(privacy)
            tryCompare(privacy, "checked", false)
            mouseClick(apply)
            tryCompare(bridge, "request", [1920, 1080, 59940, 10, false, false])
            tryCompare(dialog, "visible", false)

            dialog.open()
            tryCompare(dialog, "opened", true)
            compare(width.text, "2560")
            compare(privacy.checked, true)
            compare(apply.enabled, false)
            mouseClick(privacy)
            tryCompare(apply, "enabled", true)
            mouseClick(apply)
            tryCompare(bridge, "request", [2560, 1440, 119880, 10, true, false])
        }

        function test_restore() {
            const dialog = openDialog({canUseVirtualDisplay: true, virtualDisplay: true, width: 2560, height: 1440,
                                      bitsPerChannel: 10, hdr: false, refreshMilliHz: 120000, privacy: true})
            const apply = control(dialog, "applyVirtualDisplay")
            const restore = control(dialog, "restoreVirtualDisplay")
            const width = control(dialog, "virtualWidth")
            width.text = "1920"
            compare(apply.enabled, true)
            bridge.videoSettingsPending = true
            compare(apply.enabled, false)
            compare(restore.enabled, false)
            bridge.videoSettingsPending = false
            width.text = "0"
            compare(apply.enabled, false)
            compare(restore.enabled, true)
            mouseClick(restore)
            tryCompare(bridge, "request", [0, 0])
            tryCompare(dialog, "visible", false)
        }

        function test_legacyHost() {
            const dialog = openDialog({})
            compare(control(dialog, "applyVirtualDisplay").visible, false)
            compare(control(dialog, "restoreVirtualDisplay").visible, false)
            compare(bridge.request, [])
        }
    }
}
