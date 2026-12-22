// StereoVolume.qml — 3D 音量提示（独立于 3D 快捷键帮助面板）
//
// 参考系统音量 OSD：底部居中的小面板，扬声器图标 + 横向音量条 + 百分比。
// 2D 一份，3D 左右眼各一份（带和帮助面板相同的 ±12px 交叉视差）。
// 2D and 3D use separate instances; only the 3D instance scales with the
// window height, while the 2D instance keeps Qt's normal DPI scaling.
// 只在音量变化时短暂显示，与 helpVisible 完全无关。
import QtQuick
import "components"

Item {
    id: root
    property bool active: false
    /// true = 3D: one panel per eye, scaled with the window height.
    /// false = 2D: a single panel using Qt's normal DPI scaling.
    property bool perEye: false
    property real volume: 1.0
    property bool muted: false
    property bool shown: false
    visible: active
    opacity: shown ? 1 : 0
    Behavior on opacity { NumberAnimation { duration: 150 } }

    function flash() {
        if (!active)
            return
        shown = true
        hideTimer.restart()
    }

    Timer {
        id: hideTimer
        interval: 1500
        onTriggered: root.shown = false
    }

    Connections {
        target: viewModel
        // 只认"快捷键改音量"：UI 滑杆拖动不弹提示。
        function onVolumeNudged() { root.flash() }
    }

    Repeater {
        model: root.perEye ? 2 : 1
        delegate: Item {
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
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.horizontalCenterOffset: root.perEye ? (index === 0 ? 1 : -1) * 12 : 0
                    anchors.bottom: parent.bottom
                    anchors.bottomMargin: 96
                    width: 300
                    height: 56
                    radius: 10
                    color: Theme.surfaceOsd
                    border.width: 1
                    border.color: Theme.controlHover

                    Row {
                        anchors.centerIn: parent
                        spacing: 14

                        Text {
                            text: root.muted ? "󰖁" : "󰕾"
                            color: Theme.text
                            font.family: iconFont
                            font.pixelSize: 26
                            // 固定宽度：两个字形推进宽度不一定相同，否则整行会左右跳
                            width: 28
                            horizontalAlignment: Text.AlignHCenter
                            anchors.verticalCenter: parent.verticalCenter
                        }
                        Rectangle {
                            anchors.verticalCenter: parent.verticalCenter
                            width: 170
                            height: 6
                            radius: 3
                            color: Theme.track

                            Rectangle {
                                width: parent.width * Math.max(0, Math.min(1, root.volume))
                                height: 6
                                radius: 3
                                color: Theme.text
                            }
                        }
                        Text {
                            text: Math.round(root.volume * 100) + "%"
                            color: Theme.text
                            font.pixelSize: 13
                            // 固定宽度 + 右对齐："5%" → "100%" 时 Row 宽度不变，
                            // 图标与进度条不会跟着百分比位数左右移动（用户 2026-11-24 报）。
                            width: 40
                            horizontalAlignment: Text.AlignRight
                            anchors.verticalCenter: parent.verticalCenter
                        }
                    }
                }
            }
        }
    }
}
