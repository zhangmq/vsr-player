import QtQuick
import QtQuick.Controls
import "components"

PopupBase {
    id: root
    property int scal: 0
    property int quality: 3
    property int denoiseQuality: -1
    property int frucFps: -1
    property int frucQuality: 1
    property int frucMaxFps: 120
    property bool frucPortraitRotate: false
    signal scalPicked(int v)
    signal qualityPicked(int v)
    signal denoiseQualityPicked(int v)
    signal frucFpsPicked(int v)
    signal frucQualityPicked(int v)
    signal frucMaxFpsPicked(int v)
    signal frucPortraitRotatePicked(bool v)

    // Keep the panel inside the window: it is 360 px wide and as tall as its
    // content at normal sizes, but narrows and scrolls in a small window.
    readonly property real maxPopupWidth: root.parent
        ? Math.max(0, root.parent.width - 2 * root.screenMargin) : 360
    readonly property real maxPopupHeight: root.parent
        ? Math.max(0, root.parent.height - 2 * root.screenMargin) : 0
    width: Math.min(360, maxPopupWidth)
    readonly property real fullHeight: contentColumn.implicitHeight
        + topPadding + bottomPadding
    height: Math.min(fullHeight, maxPopupHeight > 0 ? maxPopupHeight : fullHeight)

    readonly property var scaleModel: [
        {label: qsTr("Off"), value: -1},
        {label: qsTr("Auto"), value: 0},
        {label: qsTr("2×"), value: 2},
        {label: qsTr("3×"), value: 3},
        {label: qsTr("4×"), value: 4}
    ]
    readonly property var levelModel: [
        {label: qsTr("Low"), value: 1},
        {label: qsTr("Medium"), value: 2},
        {label: qsTr("High"), value: 3},
        {label: qsTr("Ultra"), value: 4}
    ]
    readonly property var denoiseModel: [
        {label: qsTr("Off"), value: -1},
        {label: qsTr("Low"), value: 8},
        {label: qsTr("Medium"), value: 9},
        {label: qsTr("High"), value: 10},
        {label: qsTr("Ultra"), value: 11}
    ]
    // 插帧档位模型：数据来源改为 C++（PlayerViewModel::frucModel，随编译
    // 后端分支产出标签——VFG = Off/×2/×3/×4，RIFE = Off/40 fps/48 fps/60 fps），
    // 由 main.qml 绑定注入；消费方（modelData.label/value）不变。
    property var frucModel: []
    // 插帧质量档（VFG VideoFrameGeneration 的 mode）：模型同样来自 C++
    //（PlayerViewModel::frucQualityModel = Low/Medium/High）；RIFE 分支
    // frucQualityAvailable=false → 该排隐藏（后端无此参数）。
    property var frucQualityModel: []
    property bool frucQualityAvailable: true
    // 输出帧率上限（VFG）：模型来自 C++（48/60/120 fps）；RIFE 分支隐藏
    //（其 --fruc 本身就是输出帧率，无此概念）。
    property var frucMaxFpsModel: []
    property bool frucMaxFpsAvailable: true
    // VFG portrait staging rotation (VFG-only; RIFE hides this row).
    property bool frucPortraitRotateAvailable: true

    // ── SDR→HDR10 上变换（VFX TrueHDR）：这里只放**总开关 + 高级入口** ——
    // 参数细节（峰值/饱和/对比/中灰/抗色带）在 TrueHdrAdvancedPopup.qml。
    property bool upHdrEnabled: false
    /// 当前 Vulkan 设备能否跑 AI（超分/插帧/上变换都是 CUDA+Vulkan 同一张卡）。
    /// false → 整个弹窗禁用+变淡（内容全是 AI 设置），并在 Quality 按钮的
    /// tooltip 上说明原因；**不改用户设置**，换到可用设备启动即恢复。
    property bool aiAvailable: true
    /// VFX SDK 载入失败（滤镜 reason=sdk）：内容全部依赖 SDK → 整体禁用，
    /// 原因显示在 Quality 按钮的 tooltip 上（与 AI 不可用同一套做法）。
    property bool vfxUnavailable: false
    property bool vfxRuntimeInstalled: true
    property bool vfxHardwareSupported: true
    property string vfxPreflightError: ""
    property bool upHdrEffective: false
    signal upHdrEnabledPicked(bool v)
    signal advancedRequested()
    signal downloadVfxRequested()

    Flickable {
        id: flick
        anchors.fill: parent
        contentWidth: width
        contentHeight: contentColumn.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {
            policy: ScrollBar.AsNeeded
            visible: size > 0 && size < 1.0
            contentItem: Rectangle {
                implicitWidth: 6
                radius: 3
                color: Theme.thumb
                opacity: parent.pressed ? 1.0 : (parent.hovered ? 0.7 : 0.5)
            }
        }

        Column {
            id: contentColumn
            width: flick.width
            spacing: 12

            // The optional NVIDIA runtime is missing: show the user-level
            // download entry instead of AI settings that cannot work yet.
            Column {
                visible: !root.vfxRuntimeInstalled && root.aiAvailable
                width: parent.width
                spacing: 12
                Text {
                    text: qsTr("NVIDIA VFX runtime")
                    color: Theme.textSecondary
                    font.pixelSize: 13
                }
                Text {
                    visible: root.vfxPreflightError.length > 0
                    width: parent.width
                    text: root.vfxPreflightError
                    color: Theme.accent
                    font.pixelSize: 13
                    wrapMode: Text.WordWrap
                }
                Rectangle {
                    visible: root.vfxHardwareSupported
                             && root.vfxPreflightError.length === 0
                    width: downloadLabel.implicitWidth + 24
                    height: 32
                    radius: 4
                    color: downloadHover.containsMouse ? Theme.controlHover : Theme.accentSoft
                    Text {
                        id: downloadLabel
                        anchors.centerIn: parent
                        text: qsTr("Download VFX runtime")
                        color: Theme.accent
                        font.pixelSize: 13
                    }
                    MouseArea {
                        id: downloadHover
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: root.downloadVfxRequested()
                    }
                }
            }

            Column {
                id: controlsColumn
                width: parent.width
                spacing: 12
                visible: root.vfxRuntimeInstalled || !root.aiAvailable
                enabled: root.aiAvailable && !root.vfxUnavailable
                         && root.vfxHardwareSupported
                opacity: (root.aiAvailable && !root.vfxUnavailable
                          && root.vfxHardwareSupported) ? 1.0 : 0.4

            Text { text: qsTr("Scale"); color: Theme.textSecondary; font.pixelSize: 13 }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                Repeater {
                    model: root.scaleModel
                    delegate: Rectangle {
                        width: 56; height: 32; radius: 4
                        color: sHover.containsMouse ? Theme.controlHover
                             : (root.scal === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.scal === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: sHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.scalPicked(modelData.value); } }
                    }
                }
            }

            Rectangle { width: parent.width; height: 1; color: Theme.hairline }

            Text { text: qsTr("Upscale quality"); color: Theme.textSecondary; font.pixelSize: 13 }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                Repeater {
                    model: root.levelModel
                    delegate: Rectangle {
                        width: 70; height: 32; radius: 4
                        color: qHover.containsMouse ? Theme.controlHover
                             : (root.quality === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.quality === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: qHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.qualityPicked(modelData.value); } }
                    }
                }
            }

            Rectangle { width: parent.width; height: 1; color: Theme.hairline }

            Text { text: qsTr("Force denoise (active when scale=1)"); color: Theme.textSecondary; font.pixelSize: 13 }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                Repeater {
                    model: root.denoiseModel
                    delegate: Rectangle {
                        width: 56; height: 32; radius: 4
                        color: dHover.containsMouse ? Theme.controlHover
                             : (root.denoiseQuality === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.denoiseQuality === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: dHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.denoiseQualityPicked(modelData.value); } }
                    }
                }
            }

            Rectangle { width: parent.width; height: 1; color: Theme.hairline }

            Text { text: qsTr("Frame interpolation"); color: Theme.textSecondary; font.pixelSize: 13 }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                Repeater {
                    model: root.frucModel
                    delegate: Rectangle {
                        width: 64; height: 32; radius: 4
                        color: fHover.containsMouse ? Theme.controlHover
                             : (root.frucFps === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.frucFps === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: fHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.frucFpsPicked(modelData.value); } }
                    }
                }
            }

            // ── 插帧质量档（仅 VFG 分支可见）：markup/样式逐字复用上面的
            // "Upscale quality" 排（Text/Row/delegate 的尺寸、配色、字体）；
            // 仅排标题、绑定属性与 MouseArea id 不同。RIFE 无 mode → 整排隐藏
            //（可见性绑定 frucQualityAvailable，隐藏项不参与 Column 布局）。
            Rectangle { width: parent.width; height: 1; color: Theme.hairline
                visible: root.frucQualityAvailable }

            Text { text: qsTr("Interpolation quality"); color: Theme.textSecondary; font.pixelSize: 13
                visible: root.frucQualityAvailable }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                visible: root.frucQualityAvailable
                Repeater {
                    model: root.frucQualityModel
                    delegate: Rectangle {
                        width: 70; height: 32; radius: 4
                        color: fqHover.containsMouse ? Theme.controlHover
                             : (root.frucQuality === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.frucQuality === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: fqHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.frucQualityPicked(modelData.value); } }
                    }
                }
            }

            // ── 输出帧率上限（仅 VFG 分支可见）：markup/样式复用上面的
            // "Interpolation quality" 排。语义 = 以当前倍率插帧后帧率超过它就
            // 直通（不是性能自动降级）；RIFE 无此概念 → 整排隐藏。
            Rectangle { width: parent.width; height: 1; color: Theme.hairline
                visible: root.frucMaxFpsAvailable }

            Text { text: qsTr("Max interpolation frame rate"); color: Theme.textSecondary; font.pixelSize: 13
                visible: root.frucMaxFpsAvailable }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                visible: root.frucMaxFpsAvailable
                Repeater {
                    model: root.frucMaxFpsModel
                    delegate: Rectangle {
                        width: 70; height: 32; radius: 4
                        color: fmHover.containsMouse ? Theme.controlHover
                             : (root.frucMaxFps === modelData.value ? Theme.accentSoft : "transparent")
                        Text { anchors.centerIn: parent
                            text: modelData.label
                            color: root.frucMaxFps === modelData.value ? Theme.accent : Theme.text
                            font.pixelSize: 13 }
                        MouseArea { id: fmHover; anchors.fill: parent; hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: { root.frucMaxFpsPicked(modelData.value); } }
                    }
                }
            }

            // ── Portrait staging rotation (VFG only) ───────────────────
            // VFG internally rotates portrait frames to landscape before the
            // engine and rotates them back on output.  Hidden on RIFE.
            Rectangle { width: parent.width; height: 1; color: Theme.hairline
                visible: root.frucPortraitRotateAvailable }

            Text { text: qsTr("Portrait interpolation"); color: Theme.textSecondary; font.pixelSize: 13
                visible: root.frucPortraitRotateAvailable }
            Flow { spacing: 6; anchors { left: parent.left; right: parent.right }
                visible: root.frucPortraitRotateAvailable
                SegToggle {
                    value: root.frucPortraitRotate
                    onToggled: function(v) { root.frucPortraitRotatePicked(v) }
                }
            }

            // ── SDR→HDR10（VFX TrueHDR 上变换）─────────────────────────────
            // 只暴露总开关 + 高级入口（用户定的 UI 结构）：参数判断不该由我们代劳，
            // 但总量控制留在一级弹窗。生效条件 = 总开关 ∧ HDR10 上屏 ∧ 内容 SDR，
            // 所以开关打开后在 SDR 屏/SDR 输出下也不会有画面变化 —— 用下面一行小字
            // 说清"现在到底有没有在跑"。
            Rectangle { width: parent.width; height: 1; color: Theme.hairline }

            Text { text: qsTr("SDR → HDR10"); color: Theme.textSecondary; font.pixelSize: 13 }
            Flow {
                spacing: 6
                anchors { left: parent.left; right: parent.right }
                SegToggle {
                    value: root.upHdrEnabled
                    onToggled: function(v) { root.upHdrEnabledPicked(v) }
                }
                // 高级参数入口：图标按钮（mdi-tune，见 docs/icon-cheatsheet.html）。
                // ⚠ 码点必须写**字面字符**：QML/JS 的 `\uXXXX` 只吃 4 位十六进制，
                // MDI 码点普遍 > 0xFFFF（tune = U+F062E）——写 "\uF062E" 会解析成
                // U+F062 + 字母 E（实测：按钮显示成豆腐块 + E）。项目其余图标同样
                // 直接写字形。size 16 → 隐式高 32，与左侧分段开关同高。
                IconButton {
                    size: 16
                    codepoint: "󰘮"   // mdi-tune (U+F062E)
                    tooltip: qsTr("Advanced")
                    onClicked: root.advancedRequested()
                }
            }
        }
        }
    }
}
