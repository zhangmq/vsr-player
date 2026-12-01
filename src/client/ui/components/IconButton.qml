import QtQuick
import "."
import QtQuick.Controls

Item {
    id: root
    property string codepoint
    property real size: 22
    property string tooltip: ""
    property bool highlighted: false
    property string label: ""
    signal clicked()
    implicitWidth: label ? label.length * 12 + 20 : size + 16
    implicitHeight: size + 16

    // 禁用态（`enabled: false`，如"该文件只能软解"时的解码切换按钮）：
    // 不响应点击/悬停、文字转灰。用 QQuickItem 内置 enabled，不新增属性。
    Rectangle {
        id: ibBg; anchors.fill: parent; radius: 4
        color: root.enabled && (ibHover.hovered || root.highlighted) ? Theme.controlHover : "transparent"
        Behavior on color { ColorAnimation { duration: 150 } }
    }
    Text {
        anchors.centerIn: parent
        font.family: label ? "" : iconFont
        font.pixelSize: label ? 13 : size   // label 固定 13（统一字号）；字形随 size
        text: label ? label : codepoint
        color: !root.enabled ? Theme.textDisabled
                             : (ibHover.hovered || root.highlighted ? Theme.textStrong : Theme.icon)
        Behavior on color { ColorAnimation { duration: 150 } }
        renderType: Text.NativeRendering
    }
    MouseArea {
        anchors.fill: parent
        enabled: root.enabled
        cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor
        hoverEnabled: true; onClicked: root.clicked()
    }
    HoverHandler { id: ibHover }
    ToolTip {
        // ⚠ 层级：ToolTip 是 Popup，在窗口 overlay 里按 Popup.z 排序；默认 0
        // 会被面板（PlaylistPanel Drawer z:10）盖住。工具提示一律 z=100。
        z: 100
        visible: ibHover.hovered && tooltip !== ""; text: tooltip
        delay: 600; font.pixelSize: 13
        background: Rectangle { color: Theme.surface; radius: 4; border { width: 1; color: Theme.divider } }
        contentItem: Text { text: tooltip; color: Theme.text; font.pixelSize: 13 }
    }
}
