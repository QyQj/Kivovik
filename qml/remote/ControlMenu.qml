pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls

Menu {
    id: root
    popupType: Popup.Item
    property QtObject inputBridge: null
    modal: inputBridge !== null
    dim: false
    cascade: true
    overlap: 2
    margins: 8
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: Math.max(240, implicitWidth)
    height: Math.min(implicitHeight, parent && parent.Window.window ? parent.Window.window.height - 16 : implicitHeight)

    property QtObject outsideTap: null
    onAboutToShow: {
        if (!inputBridge)
            return
        inputBridge.release()
        if (!outsideTap)
            outsideTap = outsideTapComponent.createObject(Overlay.overlay)
    }
    onClosed: clearOutsideTap()
    Component.onDestruction: clearOutsideTap()

    function clearOutsideTap() {
        if (outsideTap) {
            outsideTap.destroy()
            outsideTap = null
        }
    }

    Component {
        id: outsideTapComponent
        TapHandler {
            acceptedButtons: Qt.AllButtons
            onTapped: if (!root.containsOverlayPoint(point.position)) root.dismiss()
        }
    }

    function containsOverlayPoint(point) {
        const local = contentItem.mapFromItem(Overlay.overlay, point.x, point.y)
        if (visible && local.x >= -leftPadding && local.y >= -topPadding
                && local.x <= contentItem.width + rightPadding
                && local.y <= contentItem.height + bottomPadding)
            return true
        for (let i = 0; i < count; ++i) {
            const child = menuAt(i)
            if (child && child.containsOverlayPoint(point))
                return true
        }
        return false
    }

    readonly property bool chainVisible: {
        if (visible)
            return true
        for (let i = 0; i < count; ++i) {
            const child = menuAt(i)
            if (child && child.chainVisible)
                return true
        }
        return false
    }
}
