// StereoMessage.qml — 瞬态提示（键位操作反馈：画面比例 / 每眼比例等）
//
// 与 StereoProgress / StereoVolume **同一套布局**：底部居中小面板、1.5s 自动隐藏；
// 3D 下每一眼各一份 + ±12px 交叉视差。2D 用同一组件（active=false 时只画一份、
// 无视差、文案用 "Aspect …"）。
//
// ⚠ 3D 的每一份必须画在**各自那一半**里（delegate 宽 = 窗口一半、面板在本半
// 居中）。曾经写成"两份都在窗口中心、只偏 ±12px"——面板横跨中缝，每只眼只看
// 到半个面板（2026-11-03 用户报"比例 OSD 没有左右眼分别显示"）。
//
// 触发源 = viewModel.messageFlashed(value)；文案在这里组合（qsTr，便于 lupdate）。
import QtQuick
import "components"

Item {
    id: root
    property bool active: false          // 这一份是否值班（2D 主那份 / 3D 每眼那份）
    /// true = 3D：左右两半各画一份（±12px 视差）。⚠ 必须与 active 分开：
    /// 2D 值班时 active 也是 true，早先两者共用一个属性 → 2D 会画成
    /// 左右各一个半宽面板（2026-11-28 加 Toast 时发现的同类问题）。
    property bool perEye: false
    property bool shown: false
    property string value: ""            // "no" | "16:9" | "4:3" | "2.35:1"
    property string perEyeLabel: qsTr("Per-eye aspect %1")
    property string label: qsTr("Aspect %1")

    visible: active
    opacity: shown ? 1 : 0
    Behavior on opacity { NumberAnimation { duration: 150 } }

    readonly property string text: value === "no"
        ? (active ? qsTr("Per-eye aspect: no override") : qsTr("Aspect: no override"))
        : (perEye ? perEyeLabel.arg(value) : label.arg(value))

    function flash(v) {
        if (!active)
            return
        root.value = v
        root.shown = true
        hideTimer.restart()
    }

    Timer {
        id: hideTimer
        interval: 1500
        onTriggered: root.shown = false
    }

    Repeater {
        model: 2
        delegate: Item {
            // 2D：只留一份、占满整宽、居中；3D：左右两半各一份
            visible: root.perEye || index === 0
            x: root.perEye ? index * root.width / 2 : 0
            width: root.perEye ? root.width / 2 : root.width
            height: root.height

            // Height scaling is for the 3D per-eye panels only; the 2D
            // instance keeps Qt's normal DPI scaling (scale 1).
            Item {
                anchors.fill: parent
                scale: root.perEye ? Theme.osdScale(root.height) : 1
                transformOrigin: Item.Bottom

                Rectangle {
                    id: panel
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.horizontalCenterOffset: root.perEye ? (index === 0 ? 1 : -1) * 12 : 0
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 96
                    width: msg.implicitWidth + 32
                    height: 56
                    radius: 6
                    color: Theme.surfaceRaised
                    border.width: 1
                    border.color: Theme.controlHover
                    Text {
                        id: msg
                        anchors.centerIn: parent
                        text: root.text
                        color: Theme.text
                        font.pixelSize: 18
                    }
                }
            }
        }
    }
}
