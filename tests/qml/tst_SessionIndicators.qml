import QtQuick
import QtTest
import "../../qml/remote"

Item {
    id: window
    width: 1280
    height: 660

    MouseArea {
        id: desktop
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        hoverEnabled: true
        property int presses
        property int wheels
        onPressed: presses++
        onWheel: wheels++
    }

    Item {
        id: surface
        height: window.height
    }
    Component {
        id: factory
        SessionIndicators {
            fullScreen: false
            titleHeight: 48
            titleX: 120
            toolbarBottom: 0
            videoRect: Qt.rect(45, 70, width - 90, height - 120)
            expanded: false
            onToggleRequested: expanded = !expanded
            bridge: QtObject {
                property string statusPlacement: "title"
                property bool controlling: true
                property bool capturing: false
                property bool gameMouse: false
                property string mouseBackend: ""
                property string desktopStats: "UDP"
                property string streamDiagnostic: ""
                property int connectionSeconds: 90123
                property real controlRttMs: -1
                property real rttVariationMs: 0
                property real videoLossPercent: 0
                property int bandwidthDeficitPercent: 0
                property int codecFrameRate: 50
                property real peakEncodeMs: 0
                property real peakDecodeMs: 0
                property bool mouseActive: false
                property bool keyboardActive: false
                property bool audioAllowed: false
                property bool audioPlaying: false
                property bool audioRequested: false
                property string audioStatus: ""
                property var audioRequests: []
                function requestAudio(value) { audioRequests = [...audioRequests, value] }
                property string displayedVideoFormat: ""
                property var videoOptions: ({ videoEncrypted: true, signInDesktop: false })
            }
        }
    }

    TestCase {
        name: "SessionIndicators"
        when: windowShown
        property var overlay
        property var bridge
        property var bar
        property var alerts

        function part(name) {
            const item = findChild(overlay, name)
            verify(!!item, "Object exists")
            return item
        }

        function init() {
            surface.width = window.width
            overlay = createTemporaryObject(factory, surface)
            verify(!!overlay, "Object exists")
            bridge = overlay.bridge
            bar = part("connectionStatusBar")
            alerts = part("connectionAlerts")
            desktop.presses = desktop.wheels = 0
            tryVerify(() => bar.width > 200)
        }

        function showAlerts() {
            bridge.controlRttMs = 128
            bridge.rttVariationMs = 52
            bridge.videoLossPercent = 12.4
            bridge.bandwidthDeficitPercent = 50
            bridge.peakEncodeMs = 90
            bridge.peakDecodeMs = 132
            tryCompare(alerts, "width", 188)
        }

        function test_titleAndFooter() {
            const time = part("connectionTime")
            compare(bar.x, overlay.titleX)
            compare(overlay.titleWidth, bar.width)
            compare(overlay.bottomHeight, 0)
            compare(time.text, "25:02:03")
            const occupied = bar.width
            showAlerts()
            compare(bar.width, occupied)
            const latency = part("connectionLatency")
            verify(!latency.truncated && latency.width > 0)
            surface.width = 580
            tryVerify(() => bar.width <= 86 && !time.visible)
            mouseClick(part("connectionSignal"))
            tryCompare(overlay, "expanded", true)
            const summary = part("connectionSummary")
            verify(summary.text.includes("128 ms") && summary.text.includes(time.text))
            mouseClick(part("closeConnectionDetails"))
            tryCompare(overlay, "expanded", false)

            bridge.statusPlacement = "bottom"
            tryVerify(() => time.visible && bar.width >= occupied)
            compare(overlay.titleWidth, 0)
            compare(overlay.bottomHeight, 32)
            compare(bar.y + bar.height / 2, overlay.height - 16)
            const format = part("streamFormat")
            const encryption = part("videoEncryption")
            compare(format.text, qsTr("等待画面"))
            compare(encryption.text, qsTr("加密 UDP"))
            bridge.displayedVideoFormat = "AV1 · 4:4:4"
            bridge.videoOptions = {videoEncrypted: false, codec: 0, frameRate: 120, width: 2560, height: 1440}
            compare(format.text, "AV1 · 4:4:4")
            compare(encryption.text, qsTr("明文 UDP"))
            verify(format.mapToItem(overlay, 0, 0).x > bar.x + bar.width)
            mouseClick(part("connectionSignal"))
            tryCompare(overlay, "expanded", true)
            const details = part("connectionDetails")
            verify(details.mapToItem(overlay, 0, details.height).y < bar.y)
            overlay.fullScreen = true
            tryCompare(bar, "floating", true)
            compare(overlay.bottomHeight, 0)
            verify(!format.visible)
            overlay.fullScreen = false
            tryCompare(overlay, "bottomHeight", 32)
            verify(format.visible && time.visible)
        }

        function test_audio() {
            const button = part("connectionAudio")
            const icon = part("audioActivity")
            verify(!button.enabled)
            verify(icon.width >= 17)
            mouseClick(button)
            tryCompare(bridge, "audioRequests", [])
            bridge.audioAllowed = true
            mouseClick(button)
            tryCompare(bridge, "audioRequests", [true])
            verify(!icon.active && !button.Accessible.checked)
            bridge.audioRequested = true
            verify(!icon.active && button.Accessible.checked)
            bridge.audioPlaying = true
            verify(icon.active)
            bridge.statusPlacement = "floating"
            button.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(bridge, "audioRequests", [true, false])
            bridge.videoOptions = {videoEncrypted: true, signInDesktop: true}
            verify(!button.enabled)
        }

        function test_alerts() {
            const names = ["latencyAlert", "variationAlert", "lossAlert", "bandwidthAlert", "encodeAlert", "decodeAlert"]
            const levels = [1, 2, 3, 1, 2, 3]
            compare(alerts.width, 0)
            showAlerts()
            compare(alerts.x + alerts.width, overlay.videoRect.x + overlay.videoRect.width - 16)
            compare(alerts.y, overlay.videoRect.y + 16)
            for (const [i, name] of names.entries()) {
                const button = part(name)
                compare(button.severity, levels[i])
                compare(button.width, 28)
                mouseMove(button, 12, 12)
                tryCompare(button, "hovered", true)
                compare(button.background.color.a, 0)
                verify(!desktop.containsMouse)
                mouseClick(button)
                tryCompare(overlay, "expanded", true)
                compare(part("connectionDetails").alerts.length, 6)
                mouseClick(button)
                tryCompare(overlay, "expanded", false)
                mouseClick(button, 12, 12, Qt.RightButton)
                mouseWheel(button, 12, 12, 0, 120)
            }
            tryCompare(desktop, "presses", 0)
            tryCompare(desktop, "wheels", 0)
            const point = part("latencyAlert").mapToItem(overlay, 12, 12)
            bridge.controlRttMs = bridge.rttVariationMs = bridge.videoLossPercent = 0
            bridge.bandwidthDeficitPercent = bridge.peakEncodeMs = bridge.peakDecodeMs = 0
            tryCompare(alerts, "width", 0)
            mouseClick(overlay, point.x, point.y)
            tryCompare(desktop, "presses", 1)
        }

        function test_alertColorsAndThresholds() {
            const delay = part("latencyAlert")
            const variation = part("variationAlert")
            const loss = part("lossAlert")
            const bandwidth = part("bandwidthAlert")
            const encode = part("encodeAlert")
            const decode = part("decodeAlert")
            for (const [level, ms, jitter, percent, deficit, peak] of [
                    [0, 99, 29, 2.99, 39, 39.99], [1, 100, 30, 3, 40, 40],
                    [2, 140, 45, 5, 60, 80], [3, 180, 60, 10, 80, 120]]) {
                bridge.controlRttMs = ms
                bridge.rttVariationMs = jitter
                bridge.videoLossPercent = percent
                bridge.bandwidthDeficitPercent = deficit
                bridge.peakEncodeMs = bridge.peakDecodeMs = peak
                for (const button of [delay, variation, loss, bandwidth, encode, decode])
                    compare(button.severity, level)
            }
            showAlerts()
            const scheme = Application.styleHints.colorScheme
            try {
                for (const [theme, mild, moderate, severe] of [
                        [Qt.Light, "#846100", "#a84400", "#bd132b"], [Qt.Dark, "#ffe067", "#ff983f", "#ff626e"]]) {
                    Application.styleHints.colorScheme = theme
                    tryCompare(delay, "ink", mild)
                    tryCompare(variation, "ink", moderate)
                    tryCompare(loss, "ink", severe)
                }
            } finally {
                Application.styleHints.colorScheme = scheme
            }
        }

        function test_portraitAndUltrawide() {
            bridge.statusPlacement = "floating"
            showAlerts()
            overlay.videoRect = Qt.rect(200, 60, 170, 570)
            tryVerify(() => alerts.x >= 208 && alerts.x + alerts.width === 362)
            tryVerify(() => bar.x >= 208 && bar.x + bar.width <= 362 && bar.y > alerts.y + alerts.height)
            overlay.videoRect = Qt.rect(130, 200, 580, 82)
            tryVerify(() => alerts.width === 188 && bar.width > 200)
            const grip = part("connectionGrip")
            grip.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Right)
            tryVerify(() => bar.x + bar.width + 8 <= alerts.x)
            verify(bar.y >= 200 && bar.y + bar.height <= 282)
        }

        function dragGrip(grip, dx, dy) {
            const start = grip.mapToItem(overlay, 10, 14)
            mouseDrag(overlay, start.x, start.y, dx, dy)
        }

        function test_moveAndResize() {
            bridge.statusPlacement = "floating"
            showAlerts()
            const grip = part("connectionGrip")
            tryCompare(bar, "y", alerts.y)
            tryVerify(() => bar.x + bar.width + 8 <= alerts.x)
            waitForRendering(bar, 1000)
            const start = Qt.point(bar.x, bar.y)
            grip.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Left)
            tryCompare(bar, "x", start.x - 24)
            keyClick(Qt.Key_Down)
            tryCompare(bar, "y", start.y + 24)
            keyClick(Qt.Key_Space)
            tryCompare(bar, "x", start.x)
            tryCompare(bar, "y", start.y)
            dragGrip(grip, -220, 190)
            tryVerify(() => bar.x < start.x - 200 && bar.y > start.y + 170)
            mouseDoubleClickSequence(grip)
            tryCompare(bar, "x", start.x)
            tryCompare(bar, "y", start.y)
            dragGrip(grip, 230, 0)
            tryVerify(() => bar.y >= alerts.y + alerts.height + 8)
            compare(desktop.presses, 0)
            overlay.fullScreen = true
            overlay.toolbarBottom = 112
            tryVerify(() => alerts.y >= 120 && bar.y >= alerts.y + alerts.height + 8)
            surface.width = 580
            overlay.videoRect = Qt.rect(100, 70, 360, 480)
            tryVerify(() => alerts.x + alerts.width === 452 && bar.x + bar.width <= 452)
            dragGrip(grip, -400, 500)
            tryCompare(bar, "x", 108)
            tryCompare(bar, "y", 542 - bar.height)
            mouseClick(bar, bar.width - 3, 10, Qt.RightButton)
            mouseWheel(bar, bar.width - 3, 10, 0, 120)
            tryCompare(desktop, "presses", 0)
            tryCompare(desktop, "wheels", 0)
        }
    }
}
