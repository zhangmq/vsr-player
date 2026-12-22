import QtQuick
import QtQuick.Controls
import "components"

/// 播放列表面板（数据源：mpv `playlist` 属性 → PlaylistModel 增量镜像）。
/// 点击条目 → viewModel.playlistPlayIndex（mpv playlist-play-index）。
/// 性能：reuseItems 复用 delegate（滚动零创建销毁，ToolTip 实例数 =
/// 可见项数而非条目总数）。ToolTip 用显式实例（attached 共享实例视觉
/// 取系统 palette，无法断开系统配色——2026-08-06）。
/// 显示 basename（model.display），完整路径放 tooltip（model.path）。
/// 列表本身放在 Loader 里、随面板打开/关闭创建/销毁：Drawer(Popup) 关闭时
/// 内容会从场景树摘除，关闭期间的模型增删会让 ListView 的 delegate 几何
/// 变陈旧（重开后视口内没有条目 → 面板空白，2026-10-21 实测），重建即规避。
Drawer {
    id: root
    edge: Qt.RightEdge
    // Drawer 默认 modal:true 会压暗主窗口（mask）——与音量/画质等
    // popup 一致，无需 mask。点击外部/Esc 关闭（与 PopupBase 同款）。
    modal: false
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    width: 320; height: parent ? parent.height : 600; z: 10
    dragMargin: 0
    // Popup 关闭时内容会从场景树摘除；关闭期间的模型增删会让 ListView 的
    // delegate 几何失效（实测重开后 delegate 仍停在旧 y=4326..4872，而
    // contentHeight 已是 840 → 视口内没有任何条目 = 面板空白）。列表改用
    // Loader 随打开/关闭创建/销毁：每次打开都是全新布局，不再继承陈旧几何。
    onOpened: listLoader.active = true
    onClosed: listLoader.active = false
    topPadding: 0; bottomPadding: 0; leftPadding: 0; rightPadding: 0
    // 面板底 #d9111111（无圆角无边框——侧边栏贴边，用户确认 2026-08-06）
    background: Rectangle { color: Theme.surface
        // 面板空白处吃掉点击：否则会漏到画面热区，关面板的同时把播放切了
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.LeftButton }
    }

    Rectangle { anchors { left: parent.left; right: parent.right; top: parent.top }
        height: 48; color: Theme.divider
        Text { anchors { left: parent.left; leftMargin: 16; verticalCenter: parent.verticalCenter }
            text: qsTr("Playlist"); color: Theme.text; font.pixelSize: 13 }
        Text { anchors { right: clearBtn.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            text: viewModel.playlistModel.currentIndex >= 0
                  ? (viewModel.playlistModel.currentIndex + 1) + "/" + viewModel.playlistModel.count
                  : ""
            color: Theme.textSecondary; font.pixelSize: 13 }

        // 清空列表（无确认弹窗——误点损失低，文件可随时重拖入，YAGNI）
        IconButton {
            id: clearBtn
            anchors { right: closeBtn.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            codepoint: "󰆴"; size: 22   // mdi-delete 垃圾箱（清空列表）
            tooltip: qsTr("Clear playlist")
            onClicked: viewModel.playlistClear()
        }

        Item { id: closeBtn; width: 34; height: 34
            anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
            Rectangle { anchors.fill: parent; radius: 4
                color: clHover.hovered ? Theme.controlHover : "transparent"
                Behavior on color { ColorAnimation { duration: 150 } } }
            Text { anchors.centerIn: parent; font.family: iconFont; font.pixelSize: 18
                text: "󰅖"; color: clHover.hovered ? Theme.textStrong : Theme.icon
                Behavior on color { ColorAnimation { duration: 150 } }
                renderType: Text.NativeRendering }
            MouseArea { anchors.fill: parent; cursorShape: Qt.PointingHandCursor; hoverEnabled: true
                onClicked: root.close() }
            HoverHandler { id: clHover }
        }
    }

    Loader {
        id: listLoader
        anchors { left: parent.left; right: parent.right; top: parent.top; topMargin: 48
                  bottom: parent.bottom }
        active: false
        // 每次打开定位到当前播放条目（Center：当前条目居中，前后文可见）。
        // 新建的 ListView 在 onLoaded 时可能还没完成布局，延迟一轮再定位。
        onLoaded: {
            const it = item
            Qt.callLater(function() {
                if (!it) return
                const idx = viewModel.playlistModel.currentIndex
                if (idx >= 0 && idx < it.count)
                    it.positionViewAtIndex(idx, ListView.Center)
                it.clampScroll()
            })
        }
        sourceComponent: Component {
            ListView {
                id: playlistView
                anchors.fill: parent
                model: viewModel.playlistModel
                cacheBuffer: 200
                clip: true
                // 越界 contentY 一律回到边界内（模型缩短/窗口变高后 ListView 不一定
                // 自行拉回）：条数/内容高度/高度变化后延迟一轮再 clamp，避开
                // ListView 同一轮里按被删行高度做的内部调整。
                boundsBehavior: Flickable.StopAtBounds
                function clampScroll() {
                    const maxY = Math.max(0, contentHeight - height)
                    if (contentY > maxY) contentY = maxY
                    else if (contentY < 0) contentY = 0
                }
                onContentHeightChanged: Qt.callLater(clampScroll)
                onHeightChanged: Qt.callLater(clampScroll)
                onCountChanged: Qt.callLater(clampScroll)
                // 滚动条（attached ScrollBar；policy 默认 AsNeeded——条目数
                // 不足一屏时自动隐藏）。thumb 几何由 control 自动设置（宽 =
                // availableWidth × visualSize），但滚动条自身宽度来自
                // implicitContentWidth（Basic 模板 6+padding 2×2=10）——不给
                // implicitWidth 则 thumb 为 0 宽，完全不可见。
                ScrollBar.vertical: ScrollBar {
                    visible: size > 0 && size < 1.0
                    contentItem: Rectangle {
                        implicitWidth: 6
                        radius: 3
                        // 三态 = 同一个 thumb（白）配不透明度，50/70/100%（与改前一致）
                        color: Theme.thumb
                        opacity: parent.pressed ? 1.0 : (parent.hovered ? 0.7 : 0.5)
                    }
                }

                // 滚轮加速：Qt 默认每 120° 滚 wheelScrollLines(3)×24 = 72px
                //（约 1.7 行/格，偏慢）。接管 wheel 事件每格滚 4 行（168px），
                // 即时滚动（无 300ms 缓动动画，消除粘滞感）；触控板平滑滚动
                //（pixelDelta）不加速保持精确。acceptedButtons: NoButton——
                // 只处理滚轮，点击/hover/拖拽全部穿透。
                // contentY 直接赋值不自动钳制（setContentY 只 setValue，fixup
                // 延迟到下一帧）→ 手动 clamp 到 [0, contentHeight-height]。
                MouseArea {
                    anchors.fill: parent
                    acceptedButtons: Qt.NoButton
                    onWheel: function(wheel) {
                        // 全部滚轮帧都 accept（含触控板零增量的 ScrollBegin/End）：
                        // 漏给 Flickable 就会出现“手写 contentY + Qt wheel flick”两套
                        // 滚动互相打断；写入前 cancelFlick()，避免和惯性动画互相覆盖。
                        wheel.accepted = true
                        var delta = 0
                        if (wheel.pixelDelta.y !== 0)
                            delta = wheel.pixelDelta.y
                        else if (wheel.angleDelta.y !== 0)
                            delta = wheel.angleDelta.y / 120.0 * 168
                        if (delta === 0) return
                        playlistView.cancelFlick()
                        var maxY = Math.max(0, playlistView.contentHeight - playlistView.height)
                        playlistView.contentY = Math.max(0, Math.min(maxY, playlistView.contentY - delta))
                    }
                }
                // delegate 实例复用（Qt 5.15+）：滚动只更新绑定不复建对象树。
                // 旧实现无 reuseItems，每滚一行销毁/创建 2 个 delegate（各 7 对象）。
                reuseItems: true

                delegate: Rectangle {
                    id: plDelegate
                    width: ListView.view.width; height: 42; clip: true
                    // 选中/悬停对齐全局方案（选中 #33ffcc00 / 悬停 #33ffffff）
                    color: plMouse.containsMouse ? Theme.controlHover
                         : (index === viewModel.playlistModel.currentIndex ? Theme.accentSoft : "transparent")

                    Row {
                        anchors { left: parent.left; leftMargin: 8; verticalCenter: parent.verticalCenter }

                        Text {
                            // 失败标记来自 mpv 的 end-file 错误码（role errorCode）；
                            // 文案按条目类型区分：目录 → 空文件夹，其它 → 无法播放。
                            readonly property string errorLabel:
                                model.errorCode === 0 ? ""
                                : (model.isFolder ? qsTr(" (empty folder)")
                                                  : qsTr(" (unplayable)"))
                            text: (index + 1) + ". " + model.display + errorLabel
                            width: 260
                            color: model.errorCode !== 0 ? Theme.textSecondary
                                 : (index === viewModel.playlistModel.currentIndex ? Theme.accent : Theme.text)
                            font.pixelSize: 13
                            elide: Text.ElideMiddle
                            renderType: Text.NativeRendering
                        }
                    }

                    // 行尾移除按钮（hover 显示；z 高于 plMouse——否则点击被抢）
                    Text {
                        id: removeBtn
                        z: 2
                        width: 24; height: 24
                        anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                        text: "×"; color: Theme.icon; font.pixelSize: 13
                        horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter
                        visible: plMouse.containsMouse
                        MouseArea {
                            anchors.fill: parent
                            cursorShape: Qt.PointingHandCursor
                            onClicked: viewModel.playlistRemove(index)
                        }
                    }

                    // 点击 + hover 合并一个 MouseArea（去 HoverHandler）：
                    // tooltip 显示完整路径（model.path），列表项只显示文件名。
                    // ToolTip 用附加属性（共享视觉实例，位置由框架跟随鼠标——
                    // 自定义实例需 parent 绑定，无 parent 的 open() 定位异常）。
                    // 附加属性零对象开销，文本按 item 存储。
                    MouseArea {
                        id: plMouse
                        anchors.fill: parent; cursorShape: Qt.PointingHandCursor
                        hoverEnabled: true
                        onClicked: viewModel.playlistPlayIndex(index)
                        // 断开系统配色：attached ToolTip 视觉 = 样式共享实例（系统
                        // palette）且无法自绘——改显式实例（样式自带 parent 上方
                        // 居中定位；reuseItems 复用下实例数 = 可见项数，可接受）
                        ToolTip {
                            // ⚠ 层级：ToolTip 是窗口 overlay 里的 Popup，和面板
                            // 自己（Drawer z:10）按 Popup.z 比较。默认 z=0 会被
                            // 面板盖住（2026-12-01 用户报"tooltip 被播放列表
                            // 遮挡"）——工具提示一律 z=100，高于所有面板。
                            z: 100
                            visible: plMouse.containsMouse
                            text: model.path; delay: 600
                            background: Rectangle { color: Theme.surface; radius: 4
                                border { width: 1; color: Theme.divider } }
                            contentItem: Text { text: model.path; color: Theme.text; font.pixelSize: 13 }
                        }
                    }
                }
            }
        }
    }

    // 拖放区 B（追加）= 本面板：拖入一律追加到列表、不打断当前播放（mode 1）。
    // 它是两个拖放区里的"追加"区，窗口级 DropArea = "完全重置"（mode 0）；
    // 面板打开时本区在 popup overlay 里、叠在窗口区之上，Qt 的拖放只交给
    // 最上层接受者，因此两个区不会同时触发。目录不展开、作为条目留在列表，
    // 点击才由 mpv 展开（详见 PlayerViewModel::openFiles 注释）。
    // DropArea 在 ListView 之后声明，z 更高，拖放优先于 delegate 的点击命中。
    DropArea {
        anchors.fill: parent
        onEntered: function(drag) { drag.accepted = true }
        onDropped: function(drop) {
            var paths = []
            for (var i = 0; i < drop.urls.length; i++)
                paths.push(drop.urls[i].toString())
            viewModel.openFiles(paths, 1)
        }
    }
}
