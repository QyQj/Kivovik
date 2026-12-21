import QtQuick
import QtTest
import "../../qml"

Item {
    id: root
    width: 560
    height: 490

    Component {
        id: rowComponent
        PairedDeviceRow {
            width: 360
            deviceName: "Workstation"
            allowed: true
        }
    }
    SignalSpy { id: forgetSpy; signalName: "forgetRequested" }
    SignalSpy { id: revokeSpy; signalName: "revokeRequested" }

    TestCase {
        name: "PairedDeviceRow"
        when: windowShown

        function openConfirmation(row) {
            const more = findChild(row, "moreButton")
            const menu = findChild(row, "deviceMenu")
            const dialog = findChild(row, "unpairDialog")
            verify(!!more, "Object exists")
            verify(!!menu, "Object exists")
            verify(!!dialog, "Object exists")
            mouseClick(more)
            tryCompare(menu, "opened", true)
            compare(menu.count, 1)
            const edge = menu.contentItem.mapToItem(more, menu.contentItem.width + menu.rightPadding, 0)
            verify(Math.abs(edge.x - more.width) <= 2)
            compare(menu.itemAt(0).text, "取消配对…")
            mouseClick(menu.itemAt(0))
            tryCompare(dialog, "opened", true)
            return dialog
        }

        function test_forgetNeedsConfirmation() {
            const row = createTemporaryObject(rowComponent, root)
            verify(!!row, "Component exists")
            forgetSpy.target = row
            forgetSpy.clear()
            const dialog = openConfirmation(row)
            compare(forgetSpy.count, 0)
            keyClick(Qt.Key_Escape)
            tryCompare(dialog, "visible", false)
            compare(forgetSpy.count, 0)
            openConfirmation(row)
            const keep = findChild(dialog, "keepPairing")
            verify(!!keep, "Object exists")
            mouseClick(keep)
            tryCompare(dialog, "visible", false)
            compare(forgetSpy.count, 0)
            openConfirmation(row)
            const confirm = findChild(dialog, "confirmUnpair")
            verify(!!confirm, "Object exists")
            mouseClick(confirm)
            tryCompare(forgetSpy, "count", 1)
        }

        function test_revokeIsDirect() {
            const row = createTemporaryObject(rowComponent, root)
            verify(!!row, "Component exists")
            revokeSpy.target = row
            revokeSpy.clear()
            const revoke = findChild(row, "revokeButton")
            verify(!!revoke, "Object exists")
            mouseClick(revoke)
            tryCompare(revokeSpy, "count", 1)
        }
    }
}
