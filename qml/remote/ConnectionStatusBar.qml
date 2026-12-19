pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls.FluentWinUI3

Rectangle {
    id: bar

    required property int elapsedSeconds
    required property real rttMs
    required property real variationMs
    required property real lossPercent
    required property int bandwidthDeficitPercent
    required property int codecFrameRate
    required property real peakEncodeMs
    required property real peakDecodeMs
    property bool compact: false
    required property bool floating
    required property bool expanded
    signal toggleRequested()

    readonly property bool dark: floating || signalButton.palette.window.hslLightness < 0.5
    readonly property color foreground: floating ? "#f4f7fb" : signalButton.palette.windowText
    readonly property real latency: rttMs < 1 ? rttMs : Math.round(rttMs)
    readonly property int level: latency < 0 ? 0 : latency <= 30 ? 4 : latency <= 60 ? 3 : latency < 100 ? 2 : 1
    readonly property string quality: [qsTr("等待测量"), qsTr("信号差"), qsTr("信号一般"), qsTr("信号良好"), qsTr("信号优")][level]
    readonly property color signalColor: {
        switch (level) {
        case 4: return dark ? "#50e2aa" : "#06734d"
        case 3: return dark ? "#67cfff" : "#00689a"
        case 2: return dark ? "#ffca68" : "#925100"
        case 1: return dark ? "#ff827c" : "#b42324"
        default: return Qt.alpha(foreground, 0.55)
        }
    }
    readonly property list<ConnectionAlertButton> alerts: [delay, jitter, packetLoss, bandwidth, encode, decode]

    implicitWidth: indicators.implicitWidth + (floating ? 8 : 0)
    implicitHeight: indicators.implicitHeight + (floating ? 8 : 0)
    color: floating ? "#ec141b25" : "transparent"
    radius: 9
    border.width: floating ? 1 : 0
    border.color: "#32ffffff"

    function grade(value: real, mild: real, moderate: real, severe: real): int {
        return value >= severe ? 3 : value >= moderate ? 2 : value >= mild ? 1 : 0
    }

    function codecGrade(peakMs: real): int {
        return grade(peakMs * codecFrameRate / 1000, 2, 4, 6)
    }

    function duration(seconds: int): string {
        const pair = n => String(n).padStart(2, "0")
        return [Math.floor(seconds / 3600), Math.floor(seconds / 60) % 60, seconds % 60].map(pair).join(":")
    }

    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
    }

    Row {
        id: indicators
        anchors.centerIn: parent
        spacing: bar.compact ? 1 : 4

        Item {
            implicitWidth: signalButton.width + (bar.compact ? 0 : indicators.spacing + durationLabel.implicitWidth)
            implicitHeight: signalButton.height

            ToolButton {
                id: signalButton
                objectName: "connectionSignal"
                implicitWidth: 88
                implicitHeight: 28
                hoverEnabled: true
                leftPadding: 0
                rightPadding: 0
                topPadding: 0
                bottomPadding: 0
                text: bar.level === 0 ? qsTr("— ms") : bar.latency < 1 ? qsTr("<1 ms")
                                                                    : qsTr("%1 ms").arg(bar.latency)
                Accessible.name: qsTr("连接信息，%1，控制往返延迟 %2").arg(bar.quality).arg(text)
                Accessible.expanded: bar.expanded
                ToolTip.visible: !bar.expanded && (hovered || visualFocus)
                ToolTip.delay: 350
                ToolTip.text: qsTr("%1 · 查看连接信息").arg(bar.quality)
                onClicked: bar.toggleRequested()

                contentItem: Item {
                    Row {
                        x: 8
                        anchors.verticalCenter: parent.verticalCenter
                        height: 16
                        spacing: 2
                        Repeater {
                            model: 4
                            Rectangle {
                                required property int index
                                y: 16 - height
                                width: 3
                                height: 4 + index * 4
                                radius: 1
                                color: index < bar.level ? bar.signalColor : Qt.alpha(bar.foreground, 0.22)
                            }
                        }
                    }

                    Text {
                        anchors.left: parent.left
                        anchors.leftMargin: 30
                        anchors.right: parent.right
                        anchors.rightMargin: 4
                        horizontalAlignment: Text.AlignHCenter
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.verticalCenterOffset: bar.compact ? -6 : 0
                        text: signalButton.text
                        textFormat: Text.PlainText
                        color: bar.foreground
                        font.pixelSize: bar.compact ? 12 : 13
                        font.weight: Font.DemiBold
                    }
                }
                background: Rectangle {
                    radius: 6
                    color: Qt.alpha(bar.signalColor, signalButton.down ? 0.25
                                    : bar.expanded || signalButton.hovered ? 0.18 : 0.09)
                    border.color: bar.signalColor
                    border.width: signalButton.visualFocus ? 2 : bar.expanded ? 1 : 0
                }
            }

            Text {
                id: durationLabel
                objectName: "connectionTime"
                x: bar.compact ? 28 : signalButton.width + indicators.spacing
                y: bar.compact ? 13 : 0
                height: bar.compact ? 14 : signalButton.height
                leftPadding: bar.compact ? 0 : 5
                rightPadding: leftPadding
                verticalAlignment: Text.AlignVCenter
                text: bar.duration(bar.elapsedSeconds)
                font.family: "Consolas"
                font.pixelSize: bar.compact ? 12 : 14
                color: bar.foreground
                Accessible.name: qsTr("连接时长 %1").arg(text)
            }
        }

        ConnectionAlertButton {
            id: delay
            objectName: "latencyAlert"
            dark: bar.dark
            severity: bar.grade(bar.latency, 100, 140, 180)
            text: qsTr("高延迟 %1 ms").arg(bar.latency)
            glyph: "M3 16 A8 8 0 1 1 17 16 M10 12 L15 7 M4 11 H5 M10 5 V6 M15 11 H16 M9 12 A1 1 0 1 0 11 12 A1 1 0 1 0 9 12"
            onClicked: bar.toggleRequested()
        }

        ConnectionAlertButton {
            id: jitter
            objectName: "variationAlert"
            dark: bar.dark
            severity: bar.grade(bar.variationMs, 30, 45, 60)
            text: qsTr("延迟波动 %1 ms").arg(Math.round(bar.variationMs))
            glyph: "M2 11 H5 L8 3 L12 17 L15 8 L17 11 H18"
            onClicked: bar.toggleRequested()
        }

        ConnectionAlertButton {
            id: packetLoss
            objectName: "lossAlert"
            dark: bar.dark
            severity: bar.grade(bar.lossPercent, 3, 5, 10)
            text: qsTr("丢包 %1%").arg(bar.lossPercent.toFixed(2))
            glyph: "M3 3 H8 V8 H3 Z M12 3 H17 V8 H12 Z M3 12 H8 V17 H3 Z M12 12 L17 17 M17 12 L12 17"
            onClicked: bar.toggleRequested()
        }

        ConnectionAlertButton {
            id: bandwidth
            objectName: "bandwidthAlert"
            dark: bar.dark
            severity: bar.grade(bar.bandwidthDeficitPercent, 40, 60, 80)
            text: qsTr("带宽不足 · 视频预算为上限的 %1%").arg(100 - bar.bandwidthDeficitPercent)
            glyph: "M2 2 L6 7 V13 L2 17 M18 2 L14 7 V13 L18 17 M10 2 V17 M7 14 L10 17 L13 14"
            onClicked: bar.toggleRequested()
        }

        ConnectionAlertButton {
            id: encode
            objectName: "encodeAlert"
            dark: bar.dark
            severity: bar.codecGrade(bar.peakEncodeMs)
            text: qsTr("编码卡顿 · 峰值 %1 ms（%2 fps）").arg(bar.peakEncodeMs.toFixed(1)).arg(bar.codecFrameRate)
            glyph: "M2 5 L7 10 L2 15 M18 5 L13 10 L18 15 M10 3 V17"
            onClicked: bar.toggleRequested()
        }

        ConnectionAlertButton {
            id: decode
            objectName: "decodeAlert"
            dark: bar.dark
            severity: bar.codecGrade(bar.peakDecodeMs)
            text: qsTr("解码卡顿 · 峰值 %1 ms（%2 fps）").arg(bar.peakDecodeMs.toFixed(1)).arg(bar.codecFrameRate)
            glyph: "M7 5 L2 10 L7 15 M13 5 L18 10 L13 15 M10 3 V17"
            onClicked: bar.toggleRequested()
        }
    }
}
