import QtQuick
import "components"

Item {
    id: root
    property bool playing: false
    property bool overlaysVisible: true
    signal clicked()

    Rectangle {
        id: centerPlayBtn
        width: 72; height: 72; radius: 36
        x: (parent.width - width) / 2; y: (parent.height - height) / 2
        // 三态与其他按钮同源（2026-12-01 统一）：常态 controlBase、悬停 controlHover、
        // 按下 controlPressed。原来是这套按钮私有的黑色蒙层 20/27/33%，语义上重复。
        color: cpHover.hovered ? (cpMouse.pressed ? Theme.controlPressed : Theme.controlHover)
                               : Theme.controlBase
        opacity: (!root.playing || root.overlaysVisible) ? 1.0 : 0.0
        Behavior on opacity { OpacityAnimator { duration: 200 } }

        Text {
            anchors.centerIn: parent
            font.family: iconFont; font.pixelSize: 36
            text: root.playing ? "󰏤" : "󰐊"; color: Theme.textStrong   // 暂停→播放箭头；播放中→暂停条（overlaysVisible 时可见）
            renderType: Text.NativeRendering
        }
        MouseArea {
            id: cpMouse; anchors.fill: parent
            cursorShape: Qt.PointingHandCursor; hoverEnabled: true
            onClicked: root.clicked()
        }
        HoverHandler { id: cpHover }
    }
}
