import QtQuick
import QtQuick.Dialogs
import QtQuick.Window
import VSR 1.0
import "ui/components"
import "ui"

/// UI 根：渲染层（Video）+ UI 层叠放。
/// benchmark 模式（benchmarkMode context property）下 UI 层整体隐藏。
Item {
    id: root
    anchors.fill: parent

    // ── 缩略图：组件按逻辑尺寸，图片按 DPR 渲染（用户 2026-11-15）───────
    // 面板高固定 `PlayerViewModel::kThumbLogicalHeight`(108) 逻辑 px、宽随画面宽高比，
    // 预览实例实际
    // 渲染宽 = 192 × DPR —— dpr=2 的屏上必须给 384 px 的纹理，否则 Image 被放大
    // 两倍显示、缩略图发糊。
    // ⚠ 只在"显示底栏/预览面板"的窗口上报：2D 是播放窗口，3D 是桌面 control 窗口；
    // presentation 窗口没有进度条，别让它把自己那块屏的 dpr 覆盖进来。
    readonly property bool ownsUiChrome: controlMode || !stereo.active
    Component.onCompleted: {
        if (ownsUiChrome)
            viewModel.noteDevicePixelRatio(Screen.devicePixelRatio);
    }
    Screen.onDevicePixelRatioChanged: {
        if (ownsUiChrome)
            viewModel.noteDevicePixelRatio(Screen.devicePixelRatio);
    }
    Connections {
        target: stereo
        function onActiveChanged() {
            if (ownsUiChrome)
                viewModel.noteDevicePixelRatio(Screen.devicePixelRatio);
        }
    }

    /// 最后一次鼠标位置（键盘打开右键菜单时用它定位；没记录过就开在窗口中间）
    property point lastMenuPos: Qt.point(-1, -1)

    // ── 渲染层（z 最低）────────────────────────────────────────────
    // controlMode = 桌面 UI 窗口：不创建 Video（视频只在 presentation 主窗口）。
    Loader {
        id: videoLoader
        anchors.fill: parent
        active: !controlMode
        sourceComponent: Component {
            Video {
                id: video
                anchors.fill: parent
            }
        }
    }

    // ── Click the picture = play/pause (mpv semantics) ─────────────
    // Declared **below** uiLayer so every button, bar, popup and the disc-menu
    // layer keeps priority — only bare picture area reaches this. It also covers
    // the 3D presentation window (uiLayer is hidden there, this is not); the
    // desktop control window has no picture, so it stays disabled there.
    // The bars consume their own clicks (TopBar/BottomBar), the popups consume
    // theirs (background MouseArea), and the centre icon is a pure indicator
    // (CenterPlayBtn has no MouseArea), so "click the picture" means the picture.
    MouseArea {
        id: videoClickArea
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton
        enabled: !benchmarkMode && !controlMode && viewModel.hasMedia

        /// 刚被"点外部"关掉的弹窗：那一下按压只用来关窗，不能再切播放。
        /// ⚠ 只能靠一次性标记：Qt 在把 press 交给下面的 item 之前就关掉了弹窗
        ///（qquickpopup.cpp: handlePress → tryClose → blockInput），按下时
        /// `popups.anyOpen` 已经是 false。标记在**本次事件循环结束**时清掉
        ///（Qt.callLater），只覆盖正在派发的这一下按压。
        property bool swallowingDismissClick: false
        function swallowDismissClick() {
            swallowingDismissClick = true
            Qt.callLater(function() { swallowingDismissClick = false })
        }
        onPressed: function(mouse) {
            if (swallowingDismissClick)
                mouse.accepted = false    // 不抢 grab → 不会合成 clicked
        }
        onClicked: viewModel.togglePlayPause()
    }

    Connections {
        target: popups
        function onClosed() { videoClickArea.swallowDismissClick() }
    }
    Connections {
        // 播放列表面板是 Drawer，不在 PopupRegistry 里（它不参与"弹窗打开时
        // 键位让位"的计数），但它的"点外部关闭"同样不能再切播放。
        // ⚠ 必须挂 `opened` 而不是 `closed`：Drawer 的关闭是一条 **exit
        // transition**（滑出动画），`closed()` 要等动画结束（~250 ms）才发，
        // 那时这一下按压早就派发完了。`opened` 在 close() 起步时立即变 false
        //（QQuickPopup::isOpened() = 无 transition 且在显示）。
        target: playlistPanel
        function onOpenedChanged() {
            if (!playlistPanel.opened)
                videoClickArea.swallowDismissClick()
        }
    }

    // ── UI 层（benchmark 模式隐藏）────────────────────────────────
    Item {
        id: uiLayer   // 信号处理器作用域不含父对象——弹窗互斥须经 uiLayer 显式调用
        // presentation 主窗口在 3D 时只留 Video + OSD；桌面 control 窗口
        // 载入同一份 UI，主 UI 始终在桌面可用。
        anchors.fill: parent
        visible: !benchmarkMode && (controlMode || !stereo.active)
        enabled: !benchmarkMode

        // ── Auto-hide ───────────────────────────────────────────────
        // 显示 = 底部区域 hover（bottomBar.mouseInRegion：热区+进度条+
        // bottombar 一体）或顶部区域 hover（topBar.mouseInRegion：渐变条
        // + 下方 40px 热区——鼠标靠近顶缘即显示，否则顶部打开按钮
        // 不可达）或音量/画质/倍速弹窗打开。播放列表打开不阻止消失
        //（侧边栏独立，不依赖底部 UI）。状态翻转即写回 viewModel——
        // 移出热区立即隐藏，无计时器。启动即按当前状态应用（onCompleted
        // 写回初始值；onChanged 只在翻转时触发），鼠标不在热区则初始
        // 隐藏。弹窗注册表化：新增弹窗只需在 Component.onCompleted 的
        // _popups 数组中登记一行。
        // Disc menus are the one case where the chrome must not sit on top of the
        // picture: the menu *is* the content, its buttons live all over the frame and
        // the bars would cover them (and eat their clicks). Compromise: while a menu
        // is on screen and playback is running, keep the chrome out of the way
        // entirely; as soon as playback is paused, behave like normal playback again
        // (bars on hover, centre play button) so the user can drive the player.
        // Pausing is reachable while the chrome is hidden -- Space is routed to the
        // player, not to the disc.
        // ⚠ "hidden" must also mean "not interactive": an opacity-0 item still owns
        // its hit area, and the disc menu's own buttons sit exactly where our chrome
        // would be. Every chrome element that takes input therefore consumes this
        // single flag (centre play button, bottom bar); without it the invisible
        // 72×72 centre button swallowed clicks meant for the menu (user 2026-11-29).
        readonly property bool discMenuPlaying: viewModel.discMenuActive && viewModel.playing
        property bool showUi: (bottomBar.mouseInRegion || topBar.mouseInRegion
                               || anyPopupOpen)
                              && !discMenuPlaying
        onShowUiChanged: viewModel.overlaysVisible = showUi
        property var _popups: []
        readonly property bool anyPopupOpen: {
            for (var i = 0; i < _popups.length; i++)
                if (_popups[i].visible) return true
            return false
        }
        /// 互斥：打开一个 popup 时关闭其他（非 modal 下多开会叠放）。
        function closeOtherPopups(exclude) {
            for (var i = 0; i < _popups.length; i++)
                if (_popups[i] !== exclude) _popups[i].close()
        }
        Component.onCompleted: {
            _popups = [volumePopup, qualityPopup, trueHdrAdvancedPopup, speedPopup,
                       aspectPopup, contextMenu, urlPopup, aboutPopup, vfxInstallPopup]
            // 启动即按当前状态应用 auto-hide（onShowUiChanged 只在翻转时触发）
            viewModel.overlaysVisible = showUi
        }

        // 右键菜单触发器（最底层：右击未被按钮/弹窗消费时到达此处）
        MouseArea {
            id: menuTrigger
            anchors.fill: parent
            acceptedButtons: Qt.RightButton
            hoverEnabled: true
            /// 键盘打开右键菜单时没有鼠标位置——用这里记录的最后位置，
            /// 没记录过就开在窗口中间。
            onPositionChanged: function(mouse) { lastMenuPos = Qt.point(mouse.x, mouse.y) }
            // 3D presentation（主窗口在眼镜屏）不响应右键；此时 UI 在 control 窗口。
            enabled: controlMode || !stereo.active
            onClicked: function(mouse) {
                if (mouse.button === Qt.RightButton) {
                    lastMenuPos = Qt.point(mouse.x, mouse.y)
                    uiLayer.closeOtherPopups(contextMenu)
                    contextMenu.showAt(uiLayer, mouse.x, mouse.y)
                }
            }
        }

        // ── Mouse forwarding for disc menus (Blu-ray HDMV / BD-J, DVD) ──
        // The menu picture is an OSD bitmap mpv draws into the video frame
        // (player/discnav.c -> OSDTYPE_DISC_MENU); the disc does its own hit testing and
        // we only hand over the position. Coordinates are **window-normalized**
        // (0..1, 0,0 top-left); PlayerViewModel::discNavMouse() converts them to
        // picture-normalized ones through osd-dimensions, because mpv bakes the
        // letterbox bars into the frame while its `discnav` hit test only covers the
        // picture (4:3 content in a 16:9 window keeps 1/8 of the width as bars per
        // side, so the raw ratio would miss most buttons).
        // Only present while a menu is on screen -- otherwise it would steal
        // "click to play/pause". Declared *before* the bars so the chrome stays
        // reachable on top of it (the disc menu keeps every other pixel).
        MouseArea {
            id: discNavArea
            anchors.fill: parent
            enabled: viewModel.discMenuActive
            visible: enabled
            acceptedButtons: Qt.LeftButton
            hoverEnabled: true
            onPositionChanged: function(mouse) {
                if (!viewModel.discMenuActive) return
                viewModel.discNavMouse("mouse-move", mouse.x / width, mouse.y / height)
            }
            onClicked: function(mouse) {
                viewModel.discNavMouse("mouse-click", mouse.x / width, mouse.y / height)
            }
        }

        // ── Top Bar ────────────────────────────────────────────────
        TopBar {
            id: topBar
            anchors { left: parent.left; right: parent.right; top: parent.top }
            videoInfo: viewModel.videoInfo
            overlaysVisible: viewModel.overlaysVisible
        }

        // ── Center play indicator ──────────────────────────────────
        CenterPlayBtn {
            anchors.fill: parent
            playing: viewModel.playing
            overlaysVisible: viewModel.overlaysVisible
            // Without media the IdleScreen owns the centre (its "continue last
            // playback" row is the same action), otherwise the two overlap. In a 3D
            // session the video lives on the glasses screen and the control window
            // puts the glasses hint in the centre, so the icon would overlap that.
            // 光盘菜单播放中：整个 chrome 让位（uiLayer.discMenuPlaying）。
            // 图标本身**不接受任何事件**（用户 2026-12-01）：点击画面任意非 UI
            // 区域就是切播放/暂停（见下面的 videoClickArea），它只是状态指示。
            visible: viewModel.hasMedia && !controlMode && !uiLayer.discMenuPlaying
        }

        // ── 无媒体：dropzone + 初始操作提示（用户 2026-11-15）────────
        // 真正的拖放落点仍是窗口级 DropArea（这里只做视觉引导 + 快捷入口）。
        IdleScreen {
            id: idleScreen
            anchors.fill: parent
            // 任何 popup（含右键菜单）打开时让位：它是"空状态引导"，
            // 菜单盖上来时还透出面板文字会显脏（菜单是半透明的）。
            // 播放态（mediaPhase 2）整体让位；1=正在打开、3=无法播放 也走这张卡
            // In a 3D session the centre belongs to the glasses hint below: the card
            // would be drawn under it and the two would overlap.
            visible: viewModel.mediaPhase !== 2 && !benchmarkMode && !uiLayer.anyPopupOpen
                     && !controlMode
            dragActive: dropArea.containsDrag
            phase: viewModel.mediaPhase
            detail: viewModel.mediaPhaseDetail
            title: viewModel.mediaPhaseTitle
            failedIsFolder: viewModel.mediaPhaseIsFolder
            canRetry: viewModel.canRetryOpen
            canContinue: viewModel.playlistModel.count > 0
            onOpenFilesRequested: { fileDialog.mode = 0; fileDialog.open() }
            onOpenFolderRequested: { folderDialog.mode = 0; folderDialog.open() }
            onOpenUrlRequested: urlPopup.open()
            onContinueRequested: viewModel.togglePlayPause()
            onRetryRequested: viewModel.retryOpen()
        }

        // ── Bottom Bar（热区 + 进度条 + bottombar 一体）────────────
        BottomBar {
            id: bottomBar
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            // 同上：进度条/按钮在 chrome 让位时仍是透明但可点的区域（进度条很宽，
            // 菜单底部的按钮会被它吃掉），所以整条让出输入。正常播放不受影响。
            enabled: !uiLayer.discMenuPlaying
            playing: viewModel.playing
            fullscreen: viewModel.fullscreen
            hwDecoding: viewModel.hwDecoding
            hwDecodeAvailable: viewModel.hwDecodeAvailable
            aiAvailable: viewModel.aiAvailable
            vfxUnavailable: viewModel.vfxUnavailable
            muted: viewModel.muted
            currentTime: viewModel.currentTime
            duration: viewModel.duration
            overlaysVisible: viewModel.overlaysVisible
            loopMode: viewModel.loopMode
            volumePopupOpen: volumePopup.visible
            qualityPopupOpen: qualityPopup.visible
            speedPopupOpen: speedPopup.visible
            aspectPopupOpen: aspectPopup.visible
            playlistOpen: playlistPanel.visible
            onSeeked: function(ms) { viewModel.seekAbsolute(ms) }
            onScrubbed: function(ms) { viewModel.scrubTo(ms) }
            onSeekRelative: function(ms) { viewModel.seekRelative(ms) }
            onPlayPauseClicked: viewModel.togglePlayPause()
            onPrevClicked: viewModel.playlistPrev()
            onNextClicked: viewModel.playlistNext()
            onStopClicked: viewModel.stop()
            onVolumeClicked: volumePopup.visible ? volumePopup.close() : volumePopup.open()
            onQualityClicked: qualityPopup.visible ? qualityPopup.close() : qualityPopup.open()
            onHwaccelClicked: viewModel.toggleHwaccel()
            onSpeedClicked: speedPopup.visible ? speedPopup.close() : speedPopup.open()
            onAspectClicked: aspectPopup.visible ? aspectPopup.close() : aspectPopup.open()
            onFullscreenClicked: viewModel.toggleFullscreen()
            onPlaylistClicked: root.togglePlaylist()
            onLoopClicked: viewModel.toggleLoop()
        }

        // ── URL 输入弹窗（Ctrl+L 触发）──────────────────────────────
        UrlPopup {
            id: urlPopup
            onUrlEntered: function(url) { viewModel.openFiles([url], 4) }
            onOpened: uiLayer.closeOtherPopups(urlPopup)
        }

        // ── Popups（PopupBase.anchorTarget 定位）────────────────────
        VolumePopup {
            id: volumePopup
            anchorTarget: bottomBar.volumeBtn
            volume: viewModel.volume
            muted: viewModel.muted
            onVolAdjusted: function(v) { viewModel.setVolume(v) }
            onMuteToggled: viewModel.toggleMute()
            onOpened: uiLayer.closeOtherPopups(volumePopup)
        }

        QualityPopup {
            id: qualityPopup
            anchorTarget: bottomBar.qualityBtn
            aiAvailable: viewModel.aiAvailable
            vfxUnavailable: viewModel.vfxUnavailable
            scal: viewModel.scale
            quality: viewModel.quality
            denoiseQuality: viewModel.denoiseQuality
            frucFps: viewModel.frucFps
            frucModel: viewModel.frucModel   // 档位标签随编译后端分支（C++ 单一来源）
            frucQuality: viewModel.frucQuality
            frucQualityModel: viewModel.frucQualityModel  // 同上（仅 VFG 分支有档）
            frucQualityAvailable: viewModel.frucQualityAvailable  // RIFE 分支隐藏该排
            frucMaxFps: viewModel.frucMaxFps
            frucMaxFpsModel: viewModel.frucMaxFpsModel    // 48/60/120 fps
            frucMaxFpsAvailable: viewModel.frucMaxFpsAvailable  // RIFE 分支隐藏该排
            frucPortraitRotate: viewModel.frucPortraitRotate
            frucPortraitRotateAvailable: viewModel.frucPortraitRotateAvailable
            onScalPicked: function(v) { viewModel.setScale(v) }
            onQualityPicked: function(v) { viewModel.setQuality(v) }
            onDenoiseQualityPicked: function(v) { viewModel.setDenoiseQuality(v) }
            onFrucFpsPicked: function(v) { viewModel.setFrucFps(v) }
            onFrucQualityPicked: function(v) { viewModel.setFrucQuality(v) }
            onFrucMaxFpsPicked: function(v) { viewModel.setFrucMaxFps(v) }
            onFrucPortraitRotatePicked: function(v) { viewModel.setFrucPortraitRotate(v) }
            upHdrEnabled: viewModel.upHdrEnabled
            upHdrEffective: viewModel.upHdrEffective
            vfxRuntimeInstalled: vfxInstaller.runtimeInstalled
            vfxHardwareSupported: vfxInstaller.hardwareSupported
            vfxPreflightError: vfxInstaller.preflightError
            onUpHdrEnabledPicked: function(v) { viewModel.setUpHdrEnabled(v) }
            // 高级参数独立弹框（modal 居中）：打开时**关掉 QualityPopup**
            onAdvancedRequested: {
                uiLayer.closeOtherPopups(trueHdrAdvancedPopup)
                trueHdrAdvancedPopup.open()
            }
            onOpened: uiLayer.closeOtherPopups(qualityPopup)
            onDownloadVfxRequested: {
                qualityPopup.close()
                Qt.callLater(function() { vfxInstallPopup.open() })
            }
        }

        // ── TrueHDR（SDR→HDR10）参数弹框 ─────────────────────────────
        TrueHdrAdvancedPopup {
            id: trueHdrAdvancedPopup
            upHdrOn: viewModel.upHdrEnabled
            upHdrEffective: viewModel.upHdrEffective
            lumOverride: viewModel.upHdrLuminanceOverride
            lum: viewModel.upHdrLuminance
            lumAuto: viewModel.upHdrAutoLuminance
            saturation: viewModel.upHdrSaturation
            contrast: viewModel.upHdrContrast
            middleGray: viewModel.upHdrMiddleGray
            debanding: viewModel.upHdrDebanding
            limits: viewModel.upHdrLimits
            onLumOverrideToggled: function(on) { viewModel.setUpHdrLuminanceOverride(on) }
            onLumMoved: function(v) { viewModel.setUpHdrLuminance(v) }
            onSaturationMoved: function(v) { viewModel.setUpHdrSaturation(v) }
            onContrastMoved: function(v) { viewModel.setUpHdrContrast(v) }
            onMiddleGrayMoved: function(v) { viewModel.setUpHdrMiddleGray(v) }
            onDebandingToggled: function(on) { viewModel.setUpHdrDebanding(on) }
        }

        SpeedPopup {
            id: speedPopup
            anchorTarget: bottomBar.speedBtn
            speed: viewModel.speed
            onSpeedAdjusted: function(v) { viewModel.setSpeed(v) }
            onSpeedStep: function(dir) { viewModel.stepSpeed(dir) }
            onOpened: uiLayer.closeOtherPopups(speedPopup)
        }

        AspectPopup {
            id: aspectPopup
            anchorTarget: bottomBar.aspectBtn
            aspect: viewModel.aspect
            onAspectPicked: function(v) { viewModel.setAspect(v) }
            onOpened: uiLayer.closeOtherPopups(aspectPopup)
        }

        // ── Playlist Panel ─────────────────────────────────────────
        PlaylistPanel {
            id: playlistPanel
        }

        // ── Context Menu（右键，showAt 定位 = 鼠标位置）──────────────
        ContextMenu {
            id: contextMenu
            // 仅主 UI 窗口可用；presentation 窗口不挂 context menu。
            enabled: controlMode || !stereo.active
            onOpenFilesRequested: function() { fileDialog.mode = 0; fileDialog.open() }
            onOpenFolderRequested: function() { folderDialog.mode = 0; folderDialog.open() }
            onOpenUrlRequested: urlPopup.open()
            onAppendFilesRequested: function() { fileDialog.mode = 1; fileDialog.open() }
            onAppendFolderRequested: function() { folderDialog.mode = 1; folderDialog.open() }
            onRemoveFromPlaylistRequested: viewModel.removeCurrentFromPlaylist()
            onDeleteFileRequested: viewModel.deleteCurrentFile()
            // 「界面」二级项：可 toggle 的界面元素（0 = 缩略图；关闭后悬停
            // 只显示时间小气泡）。菜单保持打开，可连续切换。
            onUiElementToggled: function(id) { viewModel.toggleUiElement(id) }
            onDeinterlaceSelected: function(mode) { viewModel.setDeintMode(mode) }
            onRotateSelected: function(mode) { viewModel.setRotMode(mode) }
            // ── 轨道 / 流（底栏轨道弹窗已移除，2026-11-02）──────────────
            // value == -2 = "自动"（vid/aid auto）；字幕 -1 = 关（sid no）
            onVideoTrackPicked: function(id) {
                if (id === -2) viewModel.selectTrackAuto("video")
                else viewModel.selectTrack("video", id)
            }
            onAudioTrackPicked: function(id) {
                if (id === -2) viewModel.selectTrackAuto("audio")
                else viewModel.selectTrack("audio", id)
            }
            onSubtitlePicked: function(id) { viewModel.selectTrack("sub", id) }
            onSubtitleFilePickRequested: { fileDialog.mode = 2; fileDialog.open() }
            onExternalSubtitleRemoveRequested: function(id) { viewModel.removeTrack("sub", id) }
            onNearbySubtitlePicked: function(path) { viewModel.loadExternalSubtitle(path) }
            onEditionPicked: function(id) { viewModel.setEdition(id) }
            onEditionAutoPicked: { viewModel.setEditionAuto() }
            // Preferences -> Network video: persistent stream matching toggles
            onNetworkAutoMatchToggled: viewModel.networkAutoMatch = !viewModel.networkAutoMatch
            onNetworkLowFpsToggled: viewModel.networkLowFpsDowngrade = !viewModel.networkLowFpsDowngrade
            // "Title" submenu: a disc title = mpv edition (in-place jump, no reload)
            onTitlePicked: function(id) { viewModel.setEdition(id) }
            // "Chapter" submenu: exact seek to the chapter start (same entry point as
            // the seek bar, so the vf seek-target marker is applied and VSR does not
            // burn frames)
            onChapterPicked: function(index) {
                var ch = viewModel.chapters
                if (index >= 0 && index < ch.length)
                    viewModel.seekAbsolute(Math.round(ch[index].time * 1000))
            }
            // Preferences -> Disc: flip "boot into disc menu"
            onDiscMenuBootToggled: viewModel.discMenuBoot = !viewModel.discMenuBoot
            // 延迟：UI 立即乐观更新，PlayerViewModel 内 500ms debounce 后写 mpv
            onSubDelayNudged: function(d) { viewModel.adjustSubDelay(d) }
            onSubDelayResetRequested: { viewModel.resetSubDelay() }
            onAudioDelayNudged: function(d) { viewModel.adjustAudioDelay(d) }
            onAudioDelayResetRequested: { viewModel.resetAudioDelay() }
            onStereoSelected: function(mode, group) {
                // group 0 = 输出方式（0 关闭 / 1 眼镜 3D / 2 单眼 2D）
                // group 1 = 片源格式（0 左右·全 / 1 左右·半 / 2 上下·全 / 3 上下·半）
                // group 2 = 输出选项（单眼：0 左 / 1 右；眼镜：0 正常 / 1 交换眼序）
                if (group === 1) {
                    const tab = mode >= 2
                    const half = (mode & 1) !== 0
                    stereo.setLayout(tab ? 1 : 0)
                    stereo.setHalf(half)
                    viewModel.setStereoMap(stereo.active, stereo.layout, stereo.half ? 1 : 0)
                    viewModel.setEyeState(viewModel.eyeMode, stereo.layout, stereo.half ? 1 : 0)
                    return
                }
                if (group === 2) {
                    // 输出选项 = 只看"单眼输出用哪只眼"这一个独立状态
                    viewModel.setEyePref(mode)
                    return
                }
                // group 0：三种输出方式互斥
                // ContextMenu 是 Popup.Item，内容挂在窗口 overlay 上；打开另一个
                // Popup 不会自动关它（Qt 文档/源码无此语义），必须先显式关闭，
                // 否则它会留在选择器下面，随后跟着主窗口一起移到眼镜屏。
                contextMenu.close()
                if (mode === 0) {
                    stereo.stop()
                    viewModel.setEyeState(0, stereo.layout, stereo.half ? 1 : 0)
                } else if (mode === 1) {
                    // 进 3D 前先关单眼（互斥），再开选择器。
                    viewModel.setEyeState(0, stereo.layout, stereo.half ? 1 : 0)
                    // 等当前 popup 的 close 处理完再开选择器，避免两个 popup
                    // 同帧叠放/抢 grab。
                    Qt.callLater(function() { stereoPicker.openForMode(1) })
                } else {
                    // 单眼 2D：不进 3D 独占模式、不动眼镜屏，只让滤镜链裁成
                    // "输出选项"里选的那只眼。
                    stereo.stop()
                    viewModel.setStereoMap(false, 0, 0)
                    viewModel.setEyeState(viewModel.eyePref === 1 ? 2 : 1,
                                          stereo.layout, stereo.half ? 1 : 0)
                }
            }
            // 不要用 Qt.quit()：QQuickView 的 QQmlEngine 没把 quit 信号接到
            // QCoreApplication（QGuiApplication/QQmlApplicationEngine 才接），
            // 3D 下更会变成"只关掉眼镜窗口"（2026-11-03 实测）。
            onQuitRequested: keys.quitApplication()
            // 「关于」：图标/名称/版本/许可/仓库（AboutPopup.qml）。
            onAboutRequested: {
                uiLayer.closeOtherPopups(aboutPopup)
                aboutPopup.open()
            }
        }

        // 「关于」弹窗（modal 居中；内容全在 AboutPopup.qml）
        AboutPopup {
            id: aboutPopup
            onOpened: uiLayer.closeOtherPopups(aboutPopup)
        }

        // Optional NVIDIA VFX runtime: startup prompt (C++ emits only while
        // the runtime is missing and hardware supports it) and the manual
        // download entry from the Quality/VFX panel share this one dialog.
        VfxInstallPopup {
            id: vfxInstallPopup
        }

        Connections {
            target: vfxInstaller
            enabled: !controlMode
            function onPromptRequested() {
                if (!vfxInstallPopup.opened)
                    vfxInstallPopup.open()
            }
        }

        // 片源格式自动判定（宽/高 ≥2.6 → 左右·全；≤0.8 → 上下·全；其它不猜）。
        // 只改"片源格式"，不动 3D/单眼模式。判定是**粘性属性**（可能在 QML
        // 就绪前就发生），所以变化时应用 + 组件完成时补一次。
        Connections {
            target: viewModel
            function onSourceLayoutHintChanged() { applySourceHint() }
            Component.onCompleted: applySourceHint()
            function applySourceHint() {
                const hint = viewModel.sourceLayoutHint
                if (hint < 0)
                    return
                stereo.setLayout(hint)
                stereo.setHalf(false)
                viewModel.setStereoMap(stereo.active, stereo.layout, 0)
                viewModel.setEyeState(viewModel.eyeMode, stereo.layout, 0)
            }
        }

        StereoPicker { id: stereoPicker }

        // ── Fullscreen 双向同步 + 键盘（快捷键单点）─────────────────
        Connections { target: window
            enabled: !controlMode
            function onVisibilityChanged() { viewModel.fullscreen = (window.visibility === Window.FullScreen) } }
        Connections { target: viewModel
            enabled: !controlMode
            function onFullscreenChanged() {
                var wantFs = viewModel.fullscreen
                var isFs = (window.visibility === Window.FullScreen)
                if (wantFs !== isFs) window.visibility = wantFs ? Window.FullScreen : Window.Windowed
            } }

        // 3D 启动时主窗口会移到眼镜屏；Popup.Item 没有独立窗口，会跟着窗口
        // 一起过去。这里在主窗口移动前把主窗口里的 popup 全部关掉（不是靠
        // uiLayer.visible，overlay 里的 popup 不受它影响）。
        Connections {
            target: stereo
            function onActiveChanged() {
                if (stereo.active) {
                    uiLayer.closeOtherPopups(null)
                    playlistPanel.close()
                    stereoPicker.close()
                }
            }
        }

        // 及时关闭：窗口失活/隐藏、UI 层隐藏（自动隐藏或进入 3D）时，
        // Popup.Item 不会收到“窗口外”的点击，必须显式关。
        Connections {
            target: uiLayer
            function onVisibleChanged() {
                if (!uiLayer.visible) {
                    contextMenu.close()
                    stereoPicker.close()
                }
            }
        }
        Connections {
            target: window
            function onActiveChanged() {
                if (!window.active) {
                    contextMenu.close()
                    stereoPicker.close()
                }
            }
            function onVisibleChanged() {
                if (!window.visible) {
                    contextMenu.close()
                    stereoPicker.close()
                }
            }
        }

        focus: true

        // ── 按键（键位表驱动，C++ KeyRouter）─────────────────────────
        // 35 条手写 Shortcut 已删除（2026-11-03）：键位定义只在
        // src/client/Keymap.cpp，执行在 KeyRouter（应用级事件过滤器）。
        // 这里只保留**必须 QML 上下文**的动作（对话框/播放列表面板/右键菜单）。
        //
        // 两个窗口加载同一份 main.qml，但只有"当前给人看的那一个"执行：
        // 2D = 主窗口，3D = 桌面 control 窗口（presentation 只有画面）。
        readonly property bool handlesActions: stereo.active === controlMode

        Connections {
            target: keys
            function onActionRequested(id) {
                if (!uiLayer.handlesActions) return
                uiLayer.runAction(id)
            }
        }

        function runAction(id) {
            if (id === "escape") {
                // 全屏 → 退全屏；播放列表打开 → 关闭；其余不响应。Esc 不控制播放停止。
                if (viewModel.fullscreen) viewModel.toggleFullscreen()
                else if (playlistPanel.visible) playlistPanel.close()
                return
            }
            if (id === "open-menu") {
                // 键盘打开：用最后记录的鼠标位置，没记录过就开在窗口中间
                var x = root.lastMenuPos.x >= 0 ? root.lastMenuPos.x : window.width / 2
                var y = root.lastMenuPos.y >= 0 ? root.lastMenuPos.y : window.height / 2
                closeOtherPopups(contextMenu)
                contextMenu.showAt(uiLayer, x, y)
                return
            }
            if (id === "open-file") { fileDialog.mode = 0; fileDialog.open(); return }
            if (id === "open-folder") { folderDialog.mode = 0; folderDialog.open(); return }
            if (id === "open-url") { urlPopup.open(); return }
            if (id === "toggle-playlist") { root.togglePlaylist(); return }
        }
    }

    // ── 文件夹对话框（同一实例服务"打开文件夹"与"追加文件夹到播放列表"：
    //     mode 0 = replace（打开，与拖入窗口同通路）；mode 1 = append（追加，
    //     目录作为条目留在列表、点击才由 mpv 展开）；目录路径都不扫描）──────
    FolderDialog {
        id: folderDialog
        property int mode: 0
        title: folderDialog.mode === 1 ? qsTr("Add folder to playlist")
                                       : qsTr("Open folder")
        onAccepted: viewModel.openFiles([folderDialog.selectedFolder.toString()],
                                        folderDialog.mode)
    }

    // ── 文件打开（FileDialog，TopBar 按钮 / Ctrl+O 触发）──────────
    FileDialog {
        id: fileDialog
        title: qsTr("Open media")
        fileMode: FileDialog.OpenFiles
        /// 过滤器按 mode 切换：加载字幕（2）时字幕优先，否则媒体优先
        nameFilters: fileDialog.mode === 2 ? [
            qsTr("Subtitle files (*.srt *.ass *.ssa *.vtt *.sub *.sbv)"),
            qsTr("All files (*)")
        ] : [
            qsTr("Media files (*.mp4 *.mkv *.webm *.avi *.mov *.ts *.m2ts *.mts *.flv *.wmv *.iso *.mp3 *.flac *.wav *.ogg *.m4a)"),
            qsTr("Video files (*.mp4 *.mkv *.webm *.avi *.mov *.ts *.m2ts *.mts *.flv *.wmv)"),
            // 蓝光镜像：默认列表里必须能看见，否则从 UI 根本没机会打开 ISO
            //（Blu-ray 的 title 枚举/URL 生成只发生在 openFiles 收到 .iso 时）。
            qsTr("Blu-ray images (*.iso)"),
            qsTr("Audio files (*.mp3 *.flac *.wav *.ogg *.m4a)"),
            qsTr("Subtitle files (*.srt *.ass *.ssa *.vtt *.sub *.sbv)"),
            qsTr("All files (*)")
        ]
        /// 打开方式：0=replace+queue（打开/拖放）1=append（追加到列表）
        /// 2=加载字幕（sub-add，后续入口用）
        property int mode: 0
        onAccepted: {
            var paths = []
            for (var i = 0; i < selectedFiles.length; i++)
                paths.push(selectedFiles[i].toString())
            viewModel.openFiles(paths, mode)
        }
    }

    // ── 拖放区 A（窗口级）= 完全重置播放列表：首条 replace 载入并播放，
    //    其余 append 排队（mode 0）。字幕文件仍按扩展名走 sub-add。
    //    拖放区 B（追加）= PlaylistPanel 的 DropArea（mode 1）——面板打开时
    //    它在 popup overlay 里、叠在本区之上，Qt 只把 drop 交给最上层接受者，
    //    所以拖到面板=追加、拖到面板外=重置。两个区的差别只在 mode。
    DropArea {
        id: dropArea
        anchors.fill: parent
        // benchmark 模式无 UI——拖入不触发 loadfile
        enabled: !benchmarkMode
        onEntered: function(drag) { drag.accepted = true }
        onDropped: function(drop) {
            var paths = []
            for (var i = 0; i < drop.urls.length; i++)
                paths.push(drop.urls[i].toString())
            viewModel.openFiles(paths, 0)
        }
    }

    // ── root 级函数（uiLayer 之外）─────────────────────────────────
    // togglePlaylist 必须定义在 root 上：调用方是 root.togglePlaylist()
    //（BottomBar onPlaylistClicked / P 键）。若定义在 uiLayer 内，
    // root 上找不到该函数 → 运行时 TypeError → 点击无反应。
    function togglePlaylist() {
        playlistPanel.visible ? playlistPanel.close() : playlistPanel.open()
    }
    // 测试/调试入口：RPC 在指定位置打开右键菜单（正常从右键进入）。
    // 用于截图核对菜单排版/分组（RPC `open-menu <x> <y>`）。
    /// RPC `open-menu` 用：写这个属性即打开菜单（属性写入不依赖 QML 方法
    /// 签名匹配，比 invokeMethod 调 QML 函数可靠——后者会静默失败）。
    property var pendingMenuOpen: null
    /// RPC menu-key 用：写这个属性即模拟一次键盘操作（测试导航状态机）
    property string pendingMenuKey: ""
    onPendingMenuKeyChanged: {
        if (pendingMenuKey === "") return
        // 3D 下菜单在桌面 UI 窗口里，presentation 不该响应（RPC 已定向到 UI 窗口）
        if (!uiLayer.handlesActions) { pendingMenuKey = ""; return }
        if (contextMenu) contextMenu.handleKey(pendingMenuKey)
        pendingMenuKey = ""
    }
    onPendingMenuOpenChanged: {
        if (!pendingMenuOpen) return
        var p = pendingMenuOpen
        pendingMenuOpen = null
        if (!uiLayer.handlesActions) return
        openMenuAt(p[0], p[1], p[2])
    }

    /// 菜单结构快照（RPC get-menu-state 读取，验证分组/高度不用截图）
    property string menuDebugInfo: {
        var c = contextMenu
        if (!c) return ""
        var parts = ["ctxVisible=" + (c.visible ? 1 : 0),
                     "anyPopup=" + (uiLayer.anyPopupOpen ? 1 : 0),
                     "popups=" + popups.count,
                     "playlist=" + (playlistPanel.visible ? 1 : 0),
                     "keysMode=" + (stereo.active ? "3d" : "2d"),
                     "winActive=" + (window ? (window.active ? 1 : 0) : -1),
                     "ctlWin=" + (controlMode ? 1 : 0),
                     "subOpen=" + (c.subVisible ? 1 : 0),
                     "subPopup=" + (c.subPopupOpened ? 1 : 0),
                     "pos=" + Math.round(c.x) + "," + Math.round(c.y),
                     // 钳位输入（首次打开"没按窗口适配"要能看到这些值）：
                     // layer = 宿主 uiLayer 尺寸，h = 菜单实际高度，
                     // estH = 行模型估算高度（首次布局前用它钳位）
                     "layer=" + Math.round(uiLayer.width) + "x" + Math.round(uiLayer.height),
                     "h=" + Math.round(c.height) + " estH=" + Math.round(c.estimatedPanelH())
                            + " size=" + Math.round(c.width) + "x" + Math.round(c.height),
                     "subGeom=" + (c.subGeom ? c.subGeom.x + "," + c.subGeom.y
                                             + "," + c.subGeom.w + "x" + c.subGeom.h : "-"),
                     "subIdx=" + c.currentIndex,
                     "contentH=" + Math.round(c.subContentH),
                     c.navState]
        // 逐行几何（排查"分隔线粗细不一"这类排版问题：直接看 y/height）
        var rg = c.rowGeom
        for (var k = 0; k < rg.length; k++)
            parts.push("r" + rg[k].idx + "{y=" + rg[k].y + ",h=" + rg[k].h
                       + ",v=" + (rg[k].vis ? 1 : 0) + "}")
        var gs = c.subGroups
        parts.push("groups=" + gs.length)
        if (c.subScrolls)
            for (var q = 0; q < c.subScrolls.length; q++)
                parts.push("scroll" + q + "=" + Math.round(c.subScrolls[q]))
        for (var i = 0; i < gs.length; i++)
            parts.push("g" + i + "{sec=" + (gs[i].section === "" ? "-" : gs[i].section)
                       + ",n=" + gs[i].items.length
                       + ",h=" + Math.round(c.groupHeight(gs[i])) + "}")
        return parts.join(" ")
    }

    /// RPC `open-menu` 用：根对象上的信号 → 调 openMenuAt。
    /// 直接用 QMetaObject::invokeMethod(rootItem, "openMenuAt", Q_ARG(QVariant…))
    /// 调 QML 函数不可靠（参数类型对不上时静默失败）；信号名是 moc 生成的
    /// 方法，invokeMethod 触发它 = emit，稳定。
    signal menuOpenRequested(int x, int y, int sub)
    onMenuOpenRequested: openMenuAt(x, y, sub)

    function openMenuAt(x, y, subIndex) {
        contextMenu.showAt(uiLayer, x, y)
        // 可选：直接展开第 subIndex 个条目的二级面板（截图核对分组排版用）。
        // 必须 callLater：ContextMenu.onAboutToShow 会把当前行/面板收起，
        // 而它在 open() 期间（异步）才触发 → 立刻赋值会被覆盖掉。
        if (typeof subIndex === "number" && subIndex >= 0) {
            Qt.callLater(function () { contextMenu.setCurrentRow(subIndex, true) })
        }
    }

    // 测试/调试入口：RPC 打开 3D 选择器（正常从右键菜单进入）。
    property int stereoPickerMode: 1
    function openStereoPicker() {
        stereoPicker.openForMode(stereoPickerMode)
    }


    // Volume OSD: separate from the 3D hotkey help panel and only shown for
    // keyboard volume changes (volumeNudged). 2D and 3D use separate instances;
    // only the 3D instance scales with the window height.
    StereoVolume {
        id: volumeOsd2d
        anchors.fill: parent
        z: 90
        active: !controlMode && !stereo.active
        perEye: false
        volume: viewModel.volume
        muted: viewModel.muted
    }
    StereoVolume {
        id: volumeOsd3d
        anchors.fill: parent
        z: 90
        active: !controlMode && stereo.active
        perEye: true
        volume: viewModel.volume
        muted: viewModel.muted
    }

    // ── 3D 管线状态 OSD（Tab 切显隐；调试用）────────────────────────
    // mpv 的 OSD 在 3D 下会被合成分屏切成两半（每行只剩一半字），所以 3D
    // 改由 QML 画 —— 文本来自 viewModel.osdText（与 mpv 用的同一份）。
    // 左右眼各一份、**无视差**（零视差 = 落在屏幕平面，长时间看最舒服）。
    Item {
        id: pipelineOsd
        anchors.fill: parent
        z: 90
        visible: !controlMode && stereo.active && viewModel.osdVisible
        Repeater {
            model: 2
            delegate: Item {
                x: index * pipelineOsd.width / 2
                width: pipelineOsd.width / 2
                height: pipelineOsd.height
                Text {
                    x: 24
                    y: 24
                    width: parent.width - 48
                    text: viewModel.osdText
                    // 文本按显示宽度补空格对齐（osdTextString 的约定）→ 等宽字体
                    font.family: "monospace"
                    font.pixelSize: 15
                    color: Theme.text
                    style: Text.Outline
                    styleColor: Theme.textOutline
                    wrapMode: Text.NoWrap
                }
            }
        }
    }

    // ── 3D 进行中提示（桌面 control 窗口中心）──────────────────────
    // 视频在眼镜屏上，桌面这块是空的（controlMode 不创建 Video）。
    Column {
        anchors.centerIn: parent
        spacing: 24
        visible: controlMode && stereo.active
        z: 90
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: "󰊪"   // mdi-glasses U+F02AA（字面字符；\uXXXX 只吃 4 位）
            font.family: iconFont
            font.pixelSize: 96
            color: Theme.text
        }
        Text {
            anchors.horizontalCenter: parent.horizontalCenter
            text: qsTr("请戴上眼镜观看")
            font.pixelSize: 18
            color: Theme.text
        }
    }

    // 瞬态提示（画面比例/每眼比例等键位操作反馈）。2D 用主 UI，3D 用
    // presentation 内那一份（下面 progressOsd 旁边）。
    StereoMessage {
        id: messageOsd2d
        anchors.fill: parent
        z: 90
        active: !controlMode && !stereo.active
        perEye: false
    }
    Connections {
        target: viewModel
        function onMessageFlashed(value) {
            if (!stereo.active) messageOsd2d.flash(value)
        }
    }

    // 画质档位提示（VSR / FRUC / SDR→HDR10 开关）：与 StereoMessage 同款
    // 底部小面板。2D 一份、3D 每眼一份（`眼睛屏`上也要看得到）。
    Toast {
        id: toastOsd2d
        anchors.fill: parent
        z: 90
        active: !controlMode && !stereo.active
        perEye: false
    }
    Toast {
        id: toastOsd3d
        anchors.fill: parent
        z: 90
        active: !controlMode && stereo.active
        perEye: true
    }
    Connections {
        target: viewModel
        function onToastFlashed(text) {
            if (stereo.active) toastOsd3d.flash(text)
            else toastOsd2d.flash(text)
        }
    }

    // 进度提示：快捷键快进/快退时短暂显示当前进度（机制同音量提示）。
    // 只在 3D 显示——2D 桌面 UI 本身有进度条。
    StereoProgress {
        id: progressOsd
        anchors.fill: parent
        z: 90
        active: !controlMode && stereo.active
        position: viewModel.currentTime
        duration: viewModel.duration
    }

    StereoMessage {
        id: messageOsd3d
        anchors.fill: parent
        z: 90
        active: !controlMode && stereo.active
        perEye: true
    }
    Connections {
        target: viewModel
        function onMessageFlashed(value) {
            if (stereo.active) messageOsd3d.flash(value)
        }
    }

    // 3D 快捷键帮助面板：presentation 内覆盖层（不是独立窗口）；H 只切显示。
    Loader {
        id: stereoHotkeyHelpOverlay
        anchors.fill: parent
        z: 100
        active: !controlMode && stereo.active
        visible: active
        source: "StereoHotkeyHelp.qml"
    }
}
