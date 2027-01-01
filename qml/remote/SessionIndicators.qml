pragma ComponentBehavior: Bound

import QtQuick

Item {
    id: root

    required property QtObject bridge
    required property bool fullScreen
    required property real titleHeight
    required property real titleX
    required property real toolbarBottom
    required property rect videoRect
    required property bool expanded
    signal toggleRequested()

    anchors.fill: parent
    readonly property bool floating: fullScreen || bridge.statusPlacement === "floating"
    readonly property bool inFooter: !fullScreen && bridge.statusPlacement === "bottom"
    readonly property real titleWidth: bar.inTitle ? bar.implicitWidth : 0
    readonly property real bottomHeight: inFooter ? 32 : 0
    readonly property real header: fullScreen ? toolbarBottom : titleHeight
    readonly property rect picture: videoRect.width > 0 && videoRect.height > 0 ? videoRect
                                    : Qt.rect(0, header, width, height - header - bottomHeight)
    readonly property real inset: picture.width < 640 ? 8 : 16
    readonly property real rightEdge: picture.x + picture.width - inset
    readonly property real topEdge: Math.max(picture.y + inset, header + 8)
    readonly property real spanX: Math.max(0, picture.width - bar.width - 16)
    readonly property real spanY: Math.max(0, picture.height - bar.height - 16)
    property point positionRatio: Qt.point(-1, -1)
    property bool openedFromAlert: false

    function fraction(value: real, span: real): real {
        return Math.max(0, Math.min(1, value / Math.max(1, span)))
    }

    readonly property point floatingPosition: {
        const autoPlace = positionRatio.x < 0
        const left = picture.x + 8
        const top = picture.y + 8
        const beside = warnings.x - bar.width - 8
        let x = autoPlace ? rightEdge - bar.width : left + positionRatio.x * spanX
        let y = autoPlace ? topEdge : Math.max(header + 8, top + positionRatio.y * spanY)
        y = Math.min(top + spanY, y)
        if (warnings.width > 0) {
            const below = warnings.y + warnings.height + 8
            if (autoPlace && beside >= picture.x + inset) x = beside
            if (x > beside && y < below && y + bar.height + 8 > warnings.y) {
                if (below > top + spanY && beside >= left) x = beside
                else y = below
            }
        }
        return Qt.point(Math.max(left, x), y)
    }

    onVisibleChanged: if (!visible) positionRatio = Qt.point(-1, -1)

    Rectangle {
        id: footer
        objectName: "connectionFooter"
        visible: root.inFooter
        y: root.height - height
        height: root.bottomHeight
        width: root.width
        color: palette.window

        Rectangle {
            width: parent.width
            height: 1
            color: Qt.alpha(bar.foreground, 0.14)
        }
        Row {
            anchors.right: parent.right
            anchors.rightMargin: 16
            anchors.verticalCenter: parent.verticalCenter
            spacing: 14
            Text {
                objectName: "streamFormat"
                text: root.bridge.displayedVideoFormat || qsTr("等待画面")
                textFormat: Text.PlainText
                font.pixelSize: 12
                color: Qt.alpha(bar.foreground, 0.75)
            }
            Rectangle {
                width: 1
                height: 16
                color: Qt.alpha(bar.foreground, 0.16)
            }
            Row {
                spacing: 5
                Text {
                    text: root.bridge.videoOptions.videoEncrypted ? "\ue72e" : "\ue785"
                    font.family: "Segoe Fluent Icons"
                    font.pixelSize: 14
                    color: encryption.color
                    Accessible.ignored: true
                }
                Text {
                    id: encryption
                    objectName: "videoEncryption"
                    text: root.bridge.videoOptions.videoEncrypted ? qsTr("加密 UDP") : qsTr("明文 UDP")
                    font.pixelSize: 12
                    color: root.bridge.videoOptions.videoEncrypted ? Qt.alpha(bar.foreground, 0.75) : bar.warningText
                    Accessible.name: qsTr("视频传输 · %1").arg(text)
                }
            }
        }
    }

    ConnectionStatusBar {
        id: bar
        objectName: "connectionStatusBar"
        x: floating ? root.floatingPosition.x : inTitle ? root.titleX : 11
        y: floating ? root.floatingPosition.y : inTitle ? Math.round((root.titleHeight - height) / 2)
                                                        : footer.y + (footer.height - height) / 2
        bridge: root.bridge
        availableWidth: floating ? root.picture.width : root.width
        floating: root.floating
        inTitle: !floating && !root.inFooter
        expanded: root.expanded
        onMoveRequested: (left, top) => {
            root.positionRatio = Qt.point(root.fraction(left - root.picture.x - 8, root.spanX),
                                          root.fraction(top - root.picture.y - 8, root.spanY))
        }
        onResetRequested: root.positionRatio = Qt.point(-1, -1)
        onToggleRequested: {
            root.openedFromAlert = false
            root.toggleRequested()
        }
    }

    ConnectionAlerts {
        id: warnings
        objectName: "connectionAlerts"
        x: root.rightEdge - width
        y: root.topEdge
        availableWidth: root.picture.width - 2 * root.inset
        bridge: root.bridge
        latency: bar.latency
        dark: bar.dark
        onToggleRequested: {
            root.openedFromAlert = true
            root.toggleRequested()
        }
    }

    Loader {
        active: root.expanded
        width: Math.min(376, root.width - 16)
        x: Math.max(8, Math.min(root.width - width - 8, root.openedFromAlert ? root.rightEdge - width : bar.x))
        readonly property real upperBound: Math.max(root.header, warnings.width > 0 && x + width > warnings.x
                                             ? warnings.y + warnings.height : 0) + 6
        readonly property real below: Math.max(upperBound, bar.y + bar.height + 6)
        readonly property real lowerBound: root.height - root.bottomHeight - 8
        readonly property bool above: root.inFooter || root.floating && bar.y - 6 - upperBound > lowerBound - below
        height: Math.max(0, Math.min(implicitHeight, above ? bar.y - 6 - upperBound : lowerBound - below))
        y: above ? bar.y - height - 6 : below
        sourceComponent: ConnectionDetails {
            objectName: "connectionDetails"
            summary: bar.summary
            stats: root.bridge.desktopStats
            diagnostic: root.bridge.streamDiagnostic
            capturing: root.bridge.capturing
            gameMouse: root.bridge.gameMouse
            mouseBackend: root.bridge.mouseBackend
            quality: bar.quality
            signalColor: bar.signalColor
            alerts: warnings.alerts
            onCloseRequested: root.toggleRequested()
        }
    }
}
