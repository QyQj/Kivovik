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
            deviceId: "workstation-id"
            listening: true
        }
    }
    SignalSpy { id: forgetSpy; signalName: "forgetRequested" }
    SignalSpy { id: revokeSpy; signalName: "revokeRequested" }

    TestCase {
        name: "PairedDeviceRow"
        when: windowShown

        function openConfirmation(row, revoke = false) {
            const button = findChild(row, revoke ? "revokeButton" : "forgetButton")
            verify(!!button, "Object exists")
            mouseClick(button)
            const dialog = findChild(row, revoke ? "revokeDialog" : "unpairDialog")
            verify(!!dialog, "Object exists")
            tryCompare(dialog, "opened", true)
            return dialog
        }

        function test_forgetNeedsConfirmation() {
            const row = createTemporaryObject(rowComponent, root)
            verify(!!row, "Component exists")
            forgetSpy.target = row
            forgetSpy.clear()
            let dialog = openConfirmation(row)
            compare(forgetSpy.count, 0)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !findChild(row, "unpairDialog"))
            compare(forgetSpy.count, 0)
            dialog = openConfirmation(row)
            const keep = findChild(dialog, "keepPairing")
            verify(!!keep, "Object exists")
            mouseClick(keep)
            tryVerify(() => !findChild(row, "unpairDialog"))
            compare(forgetSpy.count, 0)
            dialog = openConfirmation(row)
            const confirm = findChild(dialog, "confirmUnpair")
            verify(!!confirm, "Object exists")
            mouseClick(confirm)
            tryCompare(forgetSpy, "count", 1)
        }

        function test_deviceChangeClosesConfirmation() {
            const row = createTemporaryObject(rowComponent, root)
            verify(!!row, "Component exists")
            forgetSpy.target = row
            forgetSpy.clear()
            openConfirmation(row)
            row.deviceId = "other-device-id"
            tryVerify(() => !findChild(row, "unpairDialog"))
            compare(forgetSpy.count, 0)
        }

        function test_revokeNeedsConfirmation() {
            const row = createTemporaryObject(rowComponent, root)
            verify(!!row, "Component exists")
            revokeSpy.target = row
            revokeSpy.clear()
            forgetSpy.target = row
            forgetSpy.clear()
            const dialog = openConfirmation(row, true)
            tryCompare(findChild(dialog, "keepPermission"), "activeFocus", true)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !findChild(row, "revokeDialog"))
            openConfirmation(row, true)
            row.allowed = false
            tryVerify(() => !findChild(row, "revokeDialog"))
            compare(revokeSpy.count, 0)
            row.allowed = true
            mouseClick(findChild(openConfirmation(row, true), "confirmRevoke"))
            tryCompare(revokeSpy, "count", 1)
            compare(forgetSpy.count, 0)
        }
    }
}
