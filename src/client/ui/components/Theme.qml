pragma Singleton
import QtQuick

/// 颜色 token —— UI 里所有颜色都从这里取，不再在 QML 里写字面量。
/// 命名按**语义**（角色），不按数值；同一语义只用一处定义，换配色/换主题时只改这里。
/// 2026-12-01 统一：原先 35 个散落色值收敛到这张表（数值逐字节保留，仅少数合并）。
QtObject {
    // ── 前景 ────────────────────────────────────────────────────────
    readonly property color text: "#e0e0e0"          // 主文字
    readonly property color textSecondary: "#b0b0b0" // 次要文字（时长、计数）
    readonly property color textMuted: "#808080"     // 分组标题、提示
    readonly property color textDisabled: "#5a5a5a"  // 禁用文字/图标/箭头
    readonly property color textStrong: "#ffffff"    // 悬停文字、滑块把手
    readonly property color icon: "#c8c8c8"          // 图标常态
    readonly property color textOutline: "#c0000000" // 压在画面上的文字描边

    // ── 强调 ────────────────────────────────────────────────────────
    readonly property color accent: "#ffcc00"        // 当前播放 / 选中 / 悬停强调
    readonly property color accentSoft: "#33ffcc00"  // 强调色 20% 底

    // ── 控件交互（所有按钮共用；三态 = 常态 / 悬停 / 按下）────────────
    readonly property color controlBase: "#26ffffff"    // 需要底色的控件（中心播放按钮）
    readonly property color controlHover: "#33ffffff"   // 悬停底
    readonly property color controlPressed: "#4dffffff" // 按下底

    // ── 表面 ────────────────────────────────────────────────────────
    readonly property color surface: "#d9111111"       // 弹窗 / 面板底
    readonly property color surfaceOsd: "#cc111111"    // OSD / 帮助覆盖层底
    readonly property color surfaceActive: "#dd1c1c14" // 拖放激活底
    readonly property color surfaceRaised: "#dd202020" // Toast / 消息条
    readonly property color imageOverlay: "#4d000000"  // 压在画面上的章节名底
    readonly property color scrim: "#cc000000"         // 顶/底渐变
    readonly property color black: "#000000"           // 预览时间条底（纯黑）

    // ── 线条与轨道 ──────────────────────────────────────────────────
    readonly property color divider: "#22ffffff"       // 分隔线 / 边框
    readonly property color hairline: "#0fffffff"      // 极淡分隔
    readonly property color track: "#44ffffff"         // 进度条轨道
    readonly property color thumb: "#ffffff"           // 滚动条滑块（不透明度表达状态）
    readonly property color borderSelected: "#55ffffff" // 选中框
    // The seek bar's hover marker (triangle) uses `accent` directly — no separate token.

    // ── 3D OSD scaling ──────────────────────────────────────────────
    // Transient 3D OSD panels are designed for a 720p-tall window. Scaling
    // by window height in QML logical pixels makes the rendered physical
    // size proportional to the physical window height (1080p-tall output
    // = 1.5x the 720p design). 3D glasses are full height per eye (usually
    // a 32:9 window), so height — not the per-eye width — is the baseline.
    // Normal 2D playback OSD must NOT use this: it keeps Qt's normal DPI
    // scaling (logical pixels), with no extra height factor.
    readonly property real osdDesignHeight: 720
    function osdScale(windowHeight) {
        return Math.max(0.05, windowHeight / osdDesignHeight)
    }
}
