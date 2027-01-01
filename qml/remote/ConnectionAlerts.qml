import QtQuick

Grid {
    id: group

    required property QtObject bridge
    required property bool dark
    required property real latency
    required property real availableWidth
    signal toggleRequested()

    readonly property list<ConnectionAlertButton> alerts: [delay, jitter, packetLoss, bandwidth, encode, decode]
    readonly property int activeCount: alerts.filter(button => button.severity > 0).length
    columns: Math.max(1, Math.min(activeCount, Math.floor((availableWidth + spacing) / (delay.implicitWidth + spacing))))
    spacing: availableWidth <= 464 ? 2 : 4
    topPadding: spacing === 2 ? 4 : 6
    bottomPadding: topPadding
    Accessible.role: Accessible.Grouping
    Accessible.name: qsTr("连接告警")

    function grade(value: real, mild: real, moderate: real, severe: real): int {
        return value >= severe ? 3 : value >= moderate ? 2 : value >= mild ? 1 : 0
    }

    function codecGrade(peakMs: real): int {
        return grade(peakMs * bridge.codecFrameRate / 1000, 2, 4, 6)
    }

    ConnectionAlertButton {
        id: delay
        objectName: "latencyAlert"
        dark: group.dark
        severity: group.grade(group.latency, 100, 140, 180)
        text: qsTr("高延迟 %1 ms").arg(group.latency)
        glyph: "M6 4.3A7 7 0 1 1 6 15.7M11 6.3V10l2.7 1.6M2.5 7.2h3M1.4 10h4.1M2.5 12.8h3"
        onClicked: group.toggleRequested()
    }

    ConnectionAlertButton {
        id: jitter
        objectName: "variationAlert"
        dark: group.dark
        severity: group.grade(group.bridge.rttVariationMs, 30, 45, 60)
        text: qsTr("延迟波动 %1 ms").arg(Math.round(group.bridge.rttVariationMs))
        glyph: "M1.75 10h3.1l2.7-6.8 4.1 13.6 2.6-9.5 1.4 2.7h2.6"
        onClicked: group.toggleRequested()
    }

    ConnectionAlertButton {
        id: packetLoss
        objectName: "lossAlert"
        dark: group.dark
        severity: group.grade(group.bridge.videoLossPercent, 3, 5, 10)
        text: qsTr("丢包 %1%").arg(group.bridge.videoLossPercent.toFixed(2))
        glyph: "M4 2.5h2.75a1.5 1.5 0 0 1 1.5 1.5v2.75a1.5 1.5 0 0 1-1.5 1.5H4a1.5 1.5 0 0 1-1.5-1.5V4A1.5 1.5 0 0 1 4 2.5Z"
             + "M13.25 2.5H16a1.5 1.5 0 0 1 1.5 1.5v2.75a1.5 1.5 0 0 1-1.5 1.5h-2.75a1.5 1.5 0 0 1-1.5-1.5V4"
             + "a1.5 1.5 0 0 1 1.5-1.5ZM4 11.75h2.75a1.5 1.5 0 0 1 1.5 1.5V16a1.5 1.5 0 0 1-1.5 1.5H4A1.5 1.5 0 0 1 2.5 16"
             + "v-2.75a1.5 1.5 0 0 1 1.5-1.5Z"
        solidGlyph: "M11.9 11.9a.94 .94 0 0 1 1.33 0l1.52 1.52 1.52-1.52a.94 .94 0 0 1 1.33 1.33l-1.52 1.52 1.52 1.52"
                  + "a.94 .94 0 0 1-1.33 1.33l-1.52-1.52-1.52 1.52a.94 .94 0 0 1-1.33-1.33l1.52-1.52-1.52-1.52"
                  + "a.94 .94 0 0 1 0-1.33Z"
        onClicked: group.toggleRequested()
    }

    ConnectionAlertButton {
        id: bandwidth
        objectName: "bandwidthAlert"
        dark: group.dark
        severity: group.grade(group.bridge.bandwidthDeficitPercent, 40, 60, 80)
        text: qsTr("带宽不足 · 视频预算为上限的 %1%").arg(100 - group.bridge.bandwidthDeficitPercent)
        glyph: "M3.15 15.7a8 8 0 1 1 13.7 0H3.15ZM10 6.5v.85M5.6 8.25l.57.65M14.4 8.25l-.57.65M10 12.25 5.5 11"
        solidGlyph: "M8.75 12.25a1.25 1.25 0 1 1 2.5 0a1.25 1.25 0 1 1-2.5 0Z"
        onClicked: group.toggleRequested()
    }

    ConnectionAlertButton {
        id: encode
        objectName: "encodeAlert"
        dark: group.dark
        severity: group.codecGrade(group.bridge.peakEncodeMs)
        text: qsTr("编码卡顿 · 峰值 %1 ms（%2 fps）").arg(group.bridge.peakEncodeMs.toFixed(1)).arg(group.bridge.codecFrameRate)
        glyph: "M10 15H4a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2h10a2 2 0 0 1 2 2v1"
        solidGlyph: "M7 7.4a.72 .72 0 0 1 1.1-.62l3.22 2.1a.74 .74 0 0 1 0 1.24l-3.22 2.1a.72 .72 0 0 1-1.1-.62ZM14.86 9.25"
                  + "a.9 .9 0 0 1 1.28 0l2.6 2.6a.9 .9 0 0 1-1.28 1.28l-1.06-1.06v5.03a.9 .9 0 0 1-1.8 0v-5.03l-1.06 1.06"
                  + "a.9 .9 0 0 1-1.28-1.28Z"
        onClicked: group.toggleRequested()
    }

    ConnectionAlertButton {
        id: decode
        objectName: "decodeAlert"
        dark: group.dark
        severity: group.codecGrade(group.bridge.peakDecodeMs)
        text: qsTr("解码卡顿 · 峰值 %1 ms（%2 fps）").arg(group.bridge.peakDecodeMs.toFixed(1)).arg(group.bridge.codecFrameRate)
        glyph: "M10.5 13.25H4a2 2 0 0 1-2-2v-6a2 2 0 0 1 2-2h10.5a2 2 0 0 1 2 2V7M8.5 13.25v3.5m-3 0h5.25"
        solidGlyph: "M15.5 9a.9 .9 0 0 1 .9 .9v5.03l1.06-1.06a.9 .9 0 0 1 1.28 1.28l-2.6 2.6a.9 .9 0 0 1-1.28 0l-2.6-2.6"
                  + "a.9 .9 0 0 1 1.28-1.28l1.06 1.06V9.9a.9 .9 0 0 1 .9-.9Z"
        onClicked: group.toggleRequested()
    }
}
