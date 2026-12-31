import QtQuick
import QtQuick.Layouts

RowLayout {
    id: actions

    required property QtObject bridge
    required property bool compact
    required property bool fullScreen
    required property real availableWidth
    readonly property real valuesWidth: bitrateButton.labeledWidth + frameRateButton.labeledWidth
                                        + resolutionButton.labeledWidth
    readonly property real labeledWidth: valuesWidth + filesButton.labeledWidth
                                         + fullScreenButton.labeledWidth + 4 * buttonSpacing
    readonly property bool denseValues: availableWidth < 400
    readonly property bool hideValues: compact && valuesWidth + filesButton.implicitWidth
                                        + fullScreenButton.implicitWidth > availableWidth
    readonly property real buttonSpacing: 2
    readonly property var options: bridge.videoOptions
    readonly property bool settingsAvailable: bridge.controlling && options.codecs.length > 0
    readonly property bool menuOpen: bitrate.chainVisible || frameRate.chainVisible || resolution.chainVisible
    signal filesRequested()
    signal fullScreenRequested()

    spacing: compact ? 0 : buttonSpacing

    function dismiss() {
        bitrate.dismiss()
        frameRate.dismiss()
        resolution.dismiss()
    }

    TitleBarButton {
        id: bitrateButton
        objectName: "bitrateButton"
        text: (actions.denseValues ? qsTr("%1M") : qsTr("%1 Mbps")).arg(actions.options.bitrateMbps)
        hint: qsTr("码率上限 · %1 Mbps").arg(actions.options.bitrateMbps)
        glyph: "M2 15 V11 M6 15 V8 M10 15 V5 M16 3 V17 M13 6 L16 3 L19 6 M13 14 L16 17 L19 14"
        compact: actions.hideValues
        dense: actions.denseValues
        enabled: actions.settingsAvailable
        menu: BitrateMenu { id: bitrate; bridge: actions.bridge }
    }
    TitleBarButton {
        id: frameRateButton
        objectName: "frameRateButton"
        text: qsTr("%1 FPS").arg(actions.options.frameRate)
        hint: qsTr("帧率上限 · %1 FPS").arg(actions.options.frameRate)
        glyph: "M2 7 Q2 6 3 6 H14 Q15 6 15 7 V16 Q15 17 14 17 H3 Q2 17 2 16 Z M5 3 H17 Q18 3 18 4 V14 M7 9 L11 11.5 L7 14 Z"
        compact: actions.hideValues
        dense: actions.denseValues
        enabled: actions.settingsAvailable && actions.options.canSelectFrameRate
        menu: FrameRateMenu { id: frameRate; bridge: actions.bridge }
    }
    TitleBarButton {
        id: resolutionButton
        objectName: "resolutionButton"
        readonly property bool loginPrimary: !!actions.options.signInDesktop && !!actions.options.screens?.length
        readonly property var mode: actions.options.resolutions.find(option => option.value === actions.options.display)
        readonly property string modeLabel: mode?.label || actions.options.display || qsTr("—")
        text: {
            if (loginPrimary) return qsTr("主屏")
            if (mode && mode.width === 0 && mode.height === 0)
                return qsTr("跟随被控机")
            if (actions.denseValues && mode)
                return qsTr("%1×%2").arg(mode.width).arg(mode.height)
            return modeLabel
        }
        hint: loginPrimary ? qsTr("登录期间显示主屏") : actions.options.virtualDisplay
              ? qsTr("%1 · %2 · %3 Hz · %4 %5 位").arg(actions.options.privacy ? qsTr("隐私模式") : qsTr("虚拟屏"))
                  .arg(modeLabel).arg(actions.options.refreshMilliHz / 1000)
                  .arg(actions.options.hdr ? qsTr("HDR") : qsTr("SDR")).arg(actions.options.bitsPerChannel)
              : qsTr("分辨率 · %1").arg(modeLabel)
        glyph: "M2 4 Q2 3 3 3 H17 Q18 3 18 4 V13 Q18 14 17 14 H3 Q2 14 2 13 Z M10 14 V17 M6 17 H14 M7 11 L13 6 M10 6 H13 V9"
        compact: actions.hideValues
        dense: actions.denseValues
        enabled: actions.settingsAvailable && actions.options.resolutions.length > 0
                 && (actions.options.canChangeResolution !== false
                     || (!!actions.options.virtualDisplay && actions.options.canConfigureVirtual !== false))
        menu: ResolutionMenu { id: resolution; bridge: actions.bridge }
    }
    TitleBarButton {
        id: filesButton
        objectName: "fileTransferButton"
        text: qsTr("文件传输")
        glyph: "M6 16 H3 Q2 16 2 15 V4 Q2 3 3 3 H7 L9 5 H17 Q18 5 18 6 V7 M9 10 H18 M16 8 L18 10 L16 12 M18 15 H9 M11 13 L9 15 L11 17"
        compact: actions.compact
        dense: actions.denseValues
        enabled: !actions.options.signInDesktop
        onClicked: actions.filesRequested()
    }
    TitleBarButton {
        id: fullScreenButton
        objectName: actions.fullScreen ? "exitFullScreen" : "fullScreenButton"
        text: actions.fullScreen ? qsTr("退出全屏") : qsTr("全屏")
        hint: qsTr("%1 · Ctrl+Alt+Shift+X").arg(text)
        glyph: actions.fullScreen ? "M3 8 H8 V3 M12 3 V8 H17 M17 12 H12 V17 M8 17 V12 H3"
                                  : "M3 8 V3 H8 M12 3 H17 V8 M17 12 V17 H12 M8 17 H3 V12"
        compact: actions.compact && !actions.fullScreen
        dense: actions.denseValues
        onClicked: actions.fullScreenRequested()
    }
}
