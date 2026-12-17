import QtQuick
import QtQuick.Controls

Menu {
    id: root
    popupType: Popup.Item
    modal: false
    dim: false
    cascade: true
    overlap: 2
    margins: 8
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: Math.max(240, implicitWidth)
    height: Math.min(implicitHeight, parent && parent.Window.window ? parent.Window.window.height - 16 : implicitHeight)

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
