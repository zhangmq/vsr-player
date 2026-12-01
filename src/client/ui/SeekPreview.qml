import QtQuick
import "components"

/// 进度条悬停预览：缩略图 + 时间（底部）+ 章节名（顶部）。
///
/// 形态（用户 2026-11-15）：缩略图**无边框、无圆角、铺满整个组件**
/// （不再有外圈深色面板与内边距）；文字一律 overlay 在图片上、不额外占高度：
///   - **时间**：纯黑底（`#000000`）文字块，**横向居中、贴图片底边**；
///   - **章节名**：**半透明黑底**（`#4d000000`，30% 不透明（用户 2026-11-30 两次要求更透明））、**占满图片宽度**、**贴图片顶部、
///     左对齐**（用户 2026-11-15 第三次调整：章节名不再和时间挤在同一行）；
///     没有章节时整条不显示。
/// 两处文本超出可用宽度都右侧省略（`elide: ElideRight`）。
///
/// 位置：悬浮在进度条上方、跟随指针水平移动、左右按窗口边缘夹取；垂直按**当前
/// 面板高度**往上长（高度随画面宽高比变），顶到窗口顶部才停。
/// ⚠ 别写死 "至少 y=4" 这类常量：面板本来就画在组件外（组件贴在窗口底部），
/// 那样会把它压回底栏/屏幕外（2026-11-30 踩过）。
/// 没有缩略图时（网络流/纯音频/首帧未到）退化成只显示时间的小气泡——
/// 用户要求"始终能看到指针在进度条上位置的时间"（2026-11-15）。
///
/// 数据全部来自 PlayerViewModel（缩略图经 image://vthumb/<serial> 提供，
/// 每次出新图 serial +1 → 换 URL，绕开 Image 的 URL 缓存）。
Item {
    id: root

    /// 指针在父坐标系里的 x（BottomBar 传 progress.x + hoverX）
    property real cursorX: 0
    property int hoverMs: 0

    // Closing the panel drops the picture: the next hover is at another position, so a
    // retained frame only misleads (user 2026-12-01). cancelPreview() clears the stored
    // image and bumps the serial, so the panel starts blank until the new position
    // produces its frame.
    onVisibleChanged: if (!visible) viewModel.cancelPreview()

    /// "有图"必须是**真的有图**：previewReady/serial 在换源、关闭面板之后仍然成立
    /// （序列号只会增加），只有 previewImageSize 能说明宿主手里还有没有像素。否则
    /// 那个空档会按有图布局画一个空面板 + 章节条 + 时间条（用户 2026-12-01）。
    readonly property bool hasImage: viewModel.previewReady && viewModel.previewSerial > 0
                                      && viewModel.previewImageSize.width > 0
    /// 面板/组件几何一律按 **Qt 逻辑像素**；实际渲染尺寸由 PlayerViewModel 按
    /// "逻辑尺寸 × DPR" 算好，QML 这边的 Image 用逻辑尺寸显示。
    /// 用户 2026-11-30：按**短边**定尺寸——横屏固定高度、竖屏固定宽度，长边随画面
    /// 宽高比（这样两种方向的缩略图面积一致；只固定宽度会让竖屏太小）。
    readonly property int shortEdge: viewModel.previewThumbLogicalShortEdge
    /// 长边上限（用户 2026-11-30："短边 216、长边封顶 516"，逻辑就是 258）：
    /// 宽高比超过 2.39 的画面整体缩小、保持比例，免得面板拉成一条。
    readonly property int maxLongEdge: viewModel.previewThumbLogicalMaxLongEdge
    readonly property real imgRatio: {
        var s = viewModel.previewImageSize
        if (!s || s.width <= 0 || s.height <= 0)
            return 16 / 9
        return s.width / s.height
    }
    readonly property real rawW: imgRatio >= 1 ? shortEdge * imgRatio : shortEdge
    readonly property real rawH: imgRatio >= 1 ? shortEdge : shortEdge / imgRatio
    readonly property real imgFit: Math.min(1, maxLongEdge / Math.max(rawW, rawH))
    readonly property real imgW: Math.round(rawW * imgFit)
    readonly property real imgH: Math.round(rawH * imgFit)
    readonly property string timeText: viewModel.formatTime(root.hoverMs)
    readonly property string chapter: viewModel.chapterTitleAt(root.hoverMs)
    /// 取不到图时在气泡里补一句"无法获取"（用户 2026-11-15：失败也要给气泡，
    /// 最多写"无法获取"；面板不隐藏、尺寸不变）。章节名照常显示。
    readonly property string unavailableText: qsTr("Thumbnail unavailable")
    /// 取不到图时气泡补一句"无法获取缩略图"（用户 2026-11-15：失败也要给
    /// 气泡，最多写"无法获取缩略图"；面板不隐藏、尺寸随文字走）。
    /// 无图时的气泡：章节（如果有）+ 时间（取不到图时再补一句"无法获取"）。
    readonly property string bubbleText: {
        var t = viewModel.previewUnavailable ? timeText + " · " + unavailableText : timeText
        return chapter.length > 0 ? chapter + " · " + t : t
    }
    /// 底部黑底文字块的内边距（横向居中、贴图片底边）
    readonly property int capPadX: 6
    readonly property int capPadY: 2

    implicitWidth: hasImage
        ? imgW
        : Math.min(maxLongEdge, Math.max(40, bubbleLabel.implicitWidth + 16))
    implicitHeight: hasImage ? imgH : 22
    /// 水平：以指针为中心，左右夹在窗口内。面板宽度随画面宽高比变（…258 逻辑 px），
    /// 所以两端都要按**当前宽度**算，且窗口比面板还窄时不能变成负 x。
    x: Math.max(0, Math.min(cursorX - width / 2,
                           parent ? parent.width - width : cursorX - width / 2))

    // ── 缩略图：无边框、无圆角、铺满 ──────────────────────────────
    // crop 而非 fit：输出图宽高比就是按 imgW/imgH 算出来的（同一套取整），
    // 两者一致，crop 只吃掉可能的 1px 取整差 → 永远不会出现 letterbox 缝。
    Image {
        id: thumb
        visible: root.hasImage
        anchors.fill: parent
        source: root.hasImage ? "image://vthumb/" + viewModel.previewSerial : ""
        cache: false
        asynchronous: false
        smooth: true
        fillMode: Image.PreserveAspectCrop
        clip: true
    }

    // ── 章节名：半透明黑底、占满图片宽度、贴图片顶部、左对齐 ──────
    // 用户 2026-11-15：章节名**不再**和时间挤在同一行（时间留在底部）。
    // 没有章节时整条不显示（不占高度，也不留空条）。
    Rectangle {
        id: chapterBar
        visible: root.hasImage && root.chapter.length > 0
        anchors {
            left: parent.left
            right: parent.right
            top: parent.top
        }
        height: chapterLabel.implicitHeight + 2 * root.capPadY
        color: Theme.imageOverlay     // 半透明黑（30% 不透明；用户 2026-11-30 要求再透）

        Text {
            id: chapterLabel
            anchors.fill: parent
            anchors {
                leftMargin: root.capPadX
                rightMargin: root.capPadX
                topMargin: root.capPadY
                bottomMargin: root.capPadY
            }
            text: root.chapter
            color: Theme.text
            font.pixelSize: 13
            horizontalAlignment: Text.AlignLeft
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.NoWrap
            elide: Text.ElideRight
        }
    }

    // ── 时间：纯黑底、横向居中、overlay 在图片底部 ────────────────
    Rectangle {
        id: captionBar
        visible: root.hasImage
        color: Theme.black
        // 宽度按文字自然宽度取，但不超过图片宽（超过就交给 elide）
        width: Math.min(root.width, caption.implicitWidth + 2 * root.capPadX)
        height: caption.implicitHeight + 2 * root.capPadY
        x: Math.round((root.width - width) / 2)
        y: root.height - height

        Text {
            id: caption
            anchors.fill: parent
            anchors {
                leftMargin: root.capPadX
                rightMargin: root.capPadX
                topMargin: root.capPadY
                bottomMargin: root.capPadY
            }
            text: root.timeText
            color: Theme.text
            font.pixelSize: 13
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.NoWrap
            elide: Text.ElideRight
        }
    }

    // ── 只有时间的小气泡（无缩略图时）────────────────────────────
    Rectangle {
        visible: !root.hasImage
        anchors.fill: parent
        color: Theme.surface; radius: 4
        border { width: 1; color: Theme.divider }

        Text {
            id: bubbleLabel
            anchors.centerIn: parent
            width: Math.min(implicitWidth, root.maxLongEdge - 2 * root.capPadX)
            text: root.bubbleText
            color: Theme.text
            font.pixelSize: 13
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
        }
    }
}
