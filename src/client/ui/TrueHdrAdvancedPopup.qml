import QtQuick
import QtQuick.Controls
import "components"

/// SDR→HDR10 上变换（VFX TrueHDR）的**参数**弹框——由 QualityPopup 的
/// "Advanced…" 打开（modal 居中）。
///
/// 参数全部来自 C++（viewModel.upHdr*），区间/默认值来自 viewModel.upHdrLimits
///（单一来源 `src/client/TrueHdrParams.h` = SDK 参数文档串）。SDK **没有**预设概念，
/// 所以每个参数的 Reset = 回 SDK 默认值；Luminance 例外：Reset = 回当前面板峰值
///（它默认就是"自动跟面板"）。
///
/// ⚠ **UI 上不写说明文案**（用户 2026-10-18）：项目其它选项也都没有解释文字——
/// 只留控件标签/标题；参数含义、默认值这类信息留在代码注释与本文件里。
///
/// 交互约束：滑块实时提交但节流（120 ms），滤镜侧走 SetU32 热更新、零引擎重建。
PopupBase {
    id: root
    padding: 16
    modal: true
    // 滑块拖动期间只下发 vf-command（不写配置：每次 sync 约 6 ms，卡画面）；
    // 收起弹窗时统一落盘。
    onClosed: viewModel.persistUpHdrParams()
    readonly property real maxPopupWidth: root.parent
        ? Math.max(0, root.parent.width - 2 * root.screenMargin) : 420
    readonly property real maxPopupHeight: root.parent
        ? Math.max(0, root.parent.height - 2 * root.screenMargin) : 0
    width: Math.min(420, maxPopupWidth)
    readonly property real fullHeight: contentColumn.implicitHeight
        + topPadding + bottomPadding
    height: Math.min(fullHeight, maxPopupHeight > 0 ? maxPopupHeight : fullHeight)
    // modal centered, clamped into the window (Popup defaults to x/y = 0)
    x: root.parent
        ? Math.min(Math.max((root.parent.width - width) / 2, root.screenMargin),
                   Math.max(root.screenMargin, root.parent.width - width - root.screenMargin))
        : 0
    y: root.parent
        ? Math.min(Math.max((root.parent.height - height) / 2, root.screenMargin),
                   Math.max(root.screenMargin, root.parent.height - height - root.screenMargin))
        : 0

    // ── 数据（main.qml 绑定 viewModel）─────────────────────────────
    property bool  upHdrOn: false          // 总开关（策略 opt-in）
    property bool  upHdrEffective: false   // 策略实际生效
    property bool  lumOverride: false
    property int   lum: 650                // 用户值（覆盖打开时生效）
    property int   lumAuto: 400            // 面板自动峰值（只读显示）
    property int   saturation: 100
    property int   contrast: 100
    property int   middleGray: 50
    property bool  debanding: true
    property var   limits: ({})

    signal lumOverrideToggled(bool on)
    signal lumMoved(int v)
    signal saturationMoved(int v)
    signal contrastMoved(int v)
    signal middleGrayMoved(int v)
    signal debandingToggled(bool on)

    readonly property int _satDef:    limits.satDef !== undefined ? limits.satDef : 100
    readonly property int _conDef:    limits.conDef !== undefined ? limits.conDef : 100
    readonly property int _mgDef:     limits.mgDef  !== undefined ? limits.mgDef  : 50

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
            spacing: 10

            Text {
                text: qsTr("SDR → HDR10")
                color: Theme.text; font.pixelSize: 14
            }

            // ── Luminance：覆盖开关 + 滑块（覆盖关时滑块/Reset 禁用）─────────
            Row {
                spacing: 8
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Target peak (Luminance)")
                    color: Theme.textSecondary; font.pixelSize: 13
                }
                SegToggle {
                    value: root.lumOverride
                    offLabel: qsTr("Auto")
                    onLabel: qsTr("Manual")
                    onToggled: function(v) { root.lumOverrideToggled(v) }
                }
            }
            ParamSliderRow {
                width: parent.width
                label: ""
                value: root.lumOverride ? root.lum : root.lumAuto
                from: root.limits.lumMin !== undefined ? root.limits.lumMin : 400
                to:   root.limits.lumMax !== undefined ? root.limits.lumMax : 2000
                valueSuffix: qsTr(" nit")
                enabled: root.lumOverride
                onMoved: function(v) { root.lumMoved(v) }
                onResetRequested: {
                    // Luminance 的 Reset = 回**面板自动值**（不是 SDK 650）：
                    // 这个参数默认就是"跟面板"，用户按 Reset 想要的是回到自动结果。
                    root.lumMoved(root.lumAuto)
                }
            }

            ParamSliderRow {
                width: parent.width
                label: qsTr("Saturation")
                value: root.saturation
                from: root.limits.satMin !== undefined ? root.limits.satMin : 0
                to:   root.limits.satMax !== undefined ? root.limits.satMax : 200
                onMoved: function(v) { root.saturationMoved(v) }
                onResetRequested: root.saturationMoved(root._satDef)
            }
            ParamSliderRow {
                width: parent.width
                label: qsTr("Contrast")
                value: root.contrast
                from: root.limits.conMin !== undefined ? root.limits.conMin : 0
                to:   root.limits.conMax !== undefined ? root.limits.conMax : 200
                onMoved: function(v) { root.contrastMoved(v) }
                onResetRequested: root.contrastMoved(root._conDef)
            }
            ParamSliderRow {
                width: parent.width
                label: qsTr("Middle gray")
                value: root.middleGray
                from: root.limits.mgMin !== undefined ? root.limits.mgMin : 10
                to:   root.limits.mgMax !== undefined ? root.limits.mgMax : 100
                onMoved: function(v) { root.middleGrayMoved(v) }
                onResetRequested: root.middleGrayMoved(root._mgDef)
            }

            // ── 抗色带（SDK DebandingOff 的反相；默认开）─────────────────
            Row {
                spacing: 8
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: qsTr("Debanding")
                    color: Theme.textSecondary; font.pixelSize: 13
                }
                SegToggle {
                    value: root.debanding
                    onToggled: function(v) { root.debandingToggled(v) }
                }
            }
        }
    }
}
