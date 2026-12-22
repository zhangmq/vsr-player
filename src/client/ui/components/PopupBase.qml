import QtQuick
import "."
import QtQuick.Controls

/// 统一弹窗外观 + 按钮定位助手（组件化：定位逻辑从 overlay 收拢到此处）。
/// 子类设置 anchorTarget 后 open() 时自动水平居中于目标、显示在其上方，
/// 屏幕边缘自动钳制；上方空间不足时自动移到下方。
Popup {
    id: root

    property Item anchorTarget: null
    property real targetMarginY: 8
    property real screenMargin: 8

    padding: 16
    // 非 modal（2026-12-01 复核后保留）：`modal: true` 虽然能让 overlay 吞掉
    // "点外部"那一下（`QQuickPopupPrivate::blockInput()` 只对 modal 返回 true），
    // 但它连 **hover 一起挡**（blockInput 对 Hover/HoverMove/HoverLeave 同样生效），
    // 而且会让所有弹窗变成"点一下只关窗"的墙——音量弹窗开着时点画质按钮要按两次、
    // 调参时想拖进度条对比也要按两次。
    // "关弹窗那一下不能顺手把播放切成暂停"改用下面两条更窄的规则解决：
    //   1) 弹窗自己的表面（背景/内边距/行间空白）吃掉点击——见 background 里的
    //      MouseArea，点击不会漏到窗口的画面热区；
    //   2) 点**外部**关闭弹窗的那一下，由 PopupRegistry::closed 打一次性标记，
    //      main.qml 的 videoClickArea 吞掉本次按压（见那里的注释）。
    modal: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    /// **不压暗画面**（用户 2026-10-18 要求）：弹窗里的参数要能立刻看到画面
    /// 效果，半透明遮罩会干扰判断。`modal: true` 的子类（About/Url/TrueHDR 高级
    /// 弹框）保留"挡住外部点击"的语义，只是把默认调暗层换成空 Item；空 Item
    /// 仍由 overlay 铺满窗口，所以是"完全透明的遮罩"（2026-12-01 用户确认可以）。
    Overlay.modal: Item {}

    background: Rectangle {
        color: Theme.surface; radius: 8
        border { width: 1; color: Theme.divider }
        // 弹窗的空白表面也是 UI：点内边距/行间空白不能漏到窗口的画面热区
        //（否则关不掉什么、却把播放切成暂停）。内容在 contentItem 里，压在这层之上。
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.LeftButton }
    }

    onOpened: positionToTarget()
    onAnchorTargetChanged: if (opened) positionToTarget()
    // Keep an open popup inside the window when the window or the content
    // changes size (for example when the quality panel's rows wrap).
    onWidthChanged: if (opened) positionToTarget()
    onHeightChanged: if (opened) positionToTarget()
    Connections {
        target: root.parent
        enabled: root.parent !== null
        function onWidthChanged() { if (root.opened) root.positionToTarget() }
        function onHeightChanged() { if (root.opened) root.positionToTarget() }
    }

    /// 登记到全局弹窗计数（KeyRouter 据此在弹窗打开时让位）。
    /// 用 watch() 而不是在这里写 onOpened/onClosed：那两条 handler 会被实例
    /// 自己的 `onOpened: uiLayer.closeOtherPopups(...)` 覆盖掉（main.qml 里
    /// 每个弹窗都写了），计数就会漏。watch 挂在 `opened` 属性变化上，不受影响。
    Component.onCompleted: popups.watch(root)

    function positionToTarget() {
        if (!anchorTarget || !parent) return
        var p = anchorTarget.mapToItem(parent, 0, 0)
        var maxX = Math.max(screenMargin, parent.width - root.width - screenMargin)
        var nx = p.x + anchorTarget.width / 2 - root.width / 2
        nx = Math.min(Math.max(nx, screenMargin), maxX)
        var ny = p.y - root.height - targetMarginY
        if (ny < screenMargin)
            ny = p.y + anchorTarget.height + targetMarginY
        // Neither above nor below may fit in a small window; never leave the
        // popup off-screen. (A popup that is taller than the window is sized
        // and scrolled by its own content, see QualityPopup/TrueHdrAdvanced.)
        var maxY = Math.max(screenMargin, parent.height - root.height - screenMargin)
        ny = Math.min(Math.max(ny, screenMargin), maxY)
        root.x = nx
        root.y = ny
    }
}
