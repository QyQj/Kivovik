import QtQuick
import QtQuick.Layouts

RowLayout {
    id: actions

    required property QtObject bridge
    required property ScreenTabs screenTabs
    required property bool fullScreen
    readonly property var options: bridge.videoOptions
    readonly property bool settingsAvailable: bridge.controlling && options.codecs.length > 0
    readonly property bool menuOpen: bitrate.chainVisible || frameRate.chainVisible || resolution.chainVisible
    readonly property alias dragRegion: drag
    readonly property int valuesWidth: bitrateButton.labeledWidth + frameRateButton.labeledWidth
                                       + resolutionButton.labeledWidth + 16
    readonly property int iconValuesWidth: 3 * bitrateButton.iconWidth + 16
    readonly property int budget: width - drag.Layout.minimumWidth
    readonly property int minimumTabs: Math.min(screenTabs.denseWidth, screenTabs.pickerWidth)
    readonly property bool canExpand: budget >= minimumTabs + commands.labeledWidth
    readonly property bool compact: !canExpand || bridge.actionLabelMode === 2
                                    || (bridge.actionLabelMode !== 1 && budget < screenTabs.denseWidth + commands.labeledWidth)
    readonly property int room: budget - commands.implicitWidth
    readonly property int tabsWidth: {
        if (room >= screenTabs.normalWidth + valuesWidth) return screenTabs.normalWidth
        if (room >= screenTabs.denseWidth + valuesWidth) return screenTabs.denseWidth
        if (room >= screenTabs.normalWidth + iconValuesWidth) return screenTabs.normalWidth
        if (room >= screenTabs.denseWidth + iconValuesWidth) return screenTabs.denseWidth
        if (room >= screenTabs.normalWidth) return screenTabs.normalWidth
        if (room >= screenTabs.denseWidth) return screenTabs.denseWidth
        return screenTabs.pickerWidth
    }
    readonly property bool denseValues: room - tabsWidth < valuesWidth
    readonly property bool showValues: room - tabsWidth >= iconValuesWidth
    readonly property int preferredWidth: screenTabs.normalWidth + valuesWidth + drag.Layout.minimumWidth
                                          + (bridge.actionLabelMode === 2 ? commands.iconsWidth : commands.labeledWidth)
    signal filesRequested()
    signal fullScreenRequested()
    signal controlCenterRequested(Item button)

    spacing: 0

    function dismiss() {
        bitrate.dismiss()
        frameRate.dismiss()
        resolution.dismiss()
    }

    Item {
        visible: actions.screenTabs.available
        Layout.preferredWidth: actions.tabsWidth
        Layout.preferredHeight: 34
        LayoutItemProxy {
            anchors.fill: parent
            target: actions.screenTabs
        }
    }
    Item {
        id: drag
        objectName: "remoteTitleDrag"
        visible: !actions.fullScreen
        Layout.minimumWidth: actions.fullScreen ? 0 : 24
        Layout.fillWidth: true
        Layout.fillHeight: true
        Accessible.ignored: true
    }
    RowLayout {
        visible: actions.showValues
        spacing: 0
        TitleBarButton {
            id: resolutionButton
            objectName: "resolutionButton"
            text: resolution.displayText
            hint: resolution.loginPrimary ? qsTr("登录期间显示主屏") : actions.options.virtualDisplay
                  ? qsTr("%1 · %2 · %3 Hz · %4 %5 位").arg(actions.options.privacy ? qsTr("隐私模式") : qsTr("虚拟屏"))
                      .arg(resolution.mode?.label || text).arg(actions.options.refreshMilliHz / 1000)
                      .arg(actions.options.hdr ? qsTr("HDR") : qsTr("SDR")).arg(actions.options.bitsPerChannel)
                  : qsTr("分辨率 · %1").arg(resolution.mode?.label || text)
            glyph: "M2 4 Q2 3 3 3 H17 Q18 3 18 4 V13 Q18 14 17 14 H3 Q2 14 2 13 Z M10 14 V17 M6 17 H14 M7 11 L13 6 M10 6 H13 V9"
            compact: actions.denseValues
            enabled: actions.settingsAvailable && resolution.canChange
            KeyNavigation.right: frameRateButton
            menu: ResolutionMenu { id: resolution; bridge: actions.bridge }
        }
        TitleBarButton {
            id: frameRateButton
            objectName: "frameRateButton"
            text: qsTr("%1 FPS").arg(actions.options.frameRate)
            hint: qsTr("帧率上限 · %1 FPS").arg(actions.options.frameRate)
            glyph: "M2 7 Q2 6 3 6 H14 Q15 6 15 7 V16 Q15 17 14 17 H3 Q2 17 2 16 Z M5 3 H17 Q18 3 18 4 V14 M7 9 L11 11.5 L7 14 Z"
            compact: actions.denseValues
            enabled: actions.settingsAvailable && actions.options.canSelectFrameRate
            KeyNavigation.right: bitrateButton
            menu: FrameRateMenu { id: frameRate; bridge: actions.bridge }
        }
        TitleBarButton {
            id: bitrateButton
            objectName: "bitrateButton"
            text: qsTr("%1 Mbps").arg(actions.options.bitrateMbps)
            hint: qsTr("码率上限 · %1 Mbps").arg(actions.options.bitrateMbps)
            glyph: "M2 15 V11 M6 15 V8 M10 15 V5 M16 3 V17 M13 6 L16 3 L19 6 M13 14 L16 17 L19 14"
            compact: actions.denseValues
            enabled: actions.settingsAvailable
            menu: BitrateMenu { id: bitrate; bridge: actions.bridge }
        }
        Rectangle {
            Layout.leftMargin: 7
            Layout.rightMargin: 8
            implicitWidth: 1
            implicitHeight: 20
            color: Qt.alpha(palette.windowText, 0.16)
        }
    }
    SessionCommands {
        id: commands
        objectName: "sessionCommands"
        fullScreen: actions.fullScreen
        compact: actions.compact
        dense: !actions.fullScreen && actions.budget < 680
        canExpand: actions.canExpand
        filesAvailable: !actions.options.signInDesktop
        onFilesRequested: actions.filesRequested()
        onFullScreenRequested: actions.fullScreenRequested()
        onControlCenterRequested: button => actions.controlCenterRequested(button)
        onLabelsRequested: show => actions.bridge.actionLabelMode = show ? 1 : 2
    }
}
