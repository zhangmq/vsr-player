#pragma once

#include <QString>

/// 面板长边 / 短边的上限比例：逻辑尺寸 108 短边、**258 长边**（用户 2026-11-30 定：
/// 长边封顶 516 渲染像素 = dpr2；换 DPR 时两者一起缩放）。宽高比超过这个值的画面
/// 整体缩小、保持比例（例如 4:1 → 258×64 逻辑），不会被拉成一条。
inline constexpr double kPreviewMaxLongOverShort = 258.0 / 108.0;

/// 预览实例的参数（进程内预览与 worker 预览共用）。
/// 由 PlayerViewModel::updatePreviewSource() 填好后交给当前生效的后端。
struct PreviewParams {
    QString path;      ///< 空 = 无媒体（卸载）
    /// 目标**短边**（渲染像素，= 横向画面的高 / 竖向画面的宽）。长边按画面宽高比算。
    /// 用户 2026-11-30：按短边定尺寸——横屏看高度、竖屏看宽度，两种方向的缩略图
    /// 面积一致；按宽度定会让竖屏小得看不清，按高度定会让竖屏只剩一条。
    int shortEdge = 216;
    int eye = -1;      ///< -1 = 不裁；0 = 左/上眼；1 = 右/下眼
    int layout = 0;    ///< 0 = 左右（SBS）；1 = 上下（TAB）
    bool half = false; ///< true = 源里每眼已被压扁一半（裁完要还原宽高比）
    int rotate = 0;    ///< 菜单旋转角（叠加在文件元数据之上，交给 mpv）
    bool hdr = false;  ///< 内容 HDR → 插 tonemap 链
    /// 源是 yt-dlp 解析出来的（`stream-open-filename` 与 path 不同，
    /// 如 YouTube）：预览实例要自己跑一次 yt-dlp，否则拿不到可播的直链。
    bool ytdl = false;
    /// 主实例的 HTTP 头（ytdl_hook 会按站点设 `user-agent` /
    /// `http-header-fields` 的**文件级**选项）：预览实例必须带同样的头，
    /// 否则 bilibili 这类 CDN 直接 403（2026-11-15 实测）。
    QString userAgent;
    QString headers;
};
