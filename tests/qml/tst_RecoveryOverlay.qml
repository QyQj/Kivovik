import QtQuick
import QtTest
import "../../qml/remote" as Remote

Item {
    id: root
    width: 640
    height: 400

    Component {
        id: component
        Remote.RecoveryOverlay {
            width: 640
            height: 400
            bridge: QtObject {
                property string recoveryStage: "waiting"
                property int recoverySeconds: 57
                property int reconnectAttempts: 0
                property int cancellations: 0
                function retryConnection() { recoveryStage = "reconnecting" }
                function disconnectSession() { cancellations++ }
            }
        }
    }

    TestCase {
        name: "RecoveryOverlay"
        when: windowShown

        function test_countdownAndCancel() {
            const overlay = createTemporaryObject(component, root)
            verify(!!overlay, "Component exists")
            const details = findChild(overlay, "recoveryDetails")
            verify(!!details, "Object exists")
            compare(details.text, qsTr("剩余 57 秒"))
            overlay.bridge.recoveryStage = "reconnecting"
            overlay.bridge.reconnectAttempts = 3
            overlay.bridge.recoverySeconds = 44
            compare(details.text, qsTr("第 3 次尝试 · 剩余 44 秒"))
            const cancel = findChild(overlay, "cancelRecovery")
            verify(!!cancel, "Object exists")
            mouseClick(cancel)
            tryCompare(overlay.bridge, "cancellations", 1)
        }
        function test_upgradeWaitAndCancel() {
            const overlay = createTemporaryObject(component, root)
            verify(!!overlay)
            overlay.bridge.recoveryStage = "upgrading"
            overlay.bridge.recoverySeconds = 300
            const title = findChild(overlay, "recoveryTitle")
            compare(title.text, qsTr("被控端正在升级，等待重新连接…"))
            compare(findChild(overlay, "recoveryDetails").text, qsTr("剩余 300 秒"))
            compare(findChild(overlay, "retryConnection").visible, false)
            overlay.bridge.reconnectAttempts = 2
            compare(title.text, qsTr("被控端正在升级，等待重新连接…"))
            mouseClick(findChild(overlay, "cancelRecovery"))
            tryCompare(overlay.bridge, "cancellations", 1)
        }
        function test_timeoutAndRetry() {
            const overlay = createTemporaryObject(component, root)
            verify(!!overlay, "Component exists")
            const retry = findChild(overlay, "retryConnection")
            verify(!!retry, "Object exists")
            compare(retry.visible, false)
            overlay.bridge.recoveryStage = "expired"
            const title = findChild(overlay, "recoveryTitle")
            verify(!!title, "Object exists")
            compare(title.text, qsTr("重连超时"))
            tryCompare(retry, "visible", true)
            waitForRendering(overlay)
            mouseClick(retry)
            tryCompare(overlay.bridge, "recoveryStage", "reconnecting")
            tryCompare(retry, "visible", false)
        }
    }
}
