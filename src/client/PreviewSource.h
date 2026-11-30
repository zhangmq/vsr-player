#pragma once

#include <QImage>
#include <QObject>

#include "PreviewParams.h"

/// 缩略图取帧实现（`PreviewThumbnailer`：第二个 libmpv + 软件渲染）暴露给
/// **子进程宿主**（`PreviewWorker`）的契约：参数/请求/取消/成图/状态，仅此而已。
///
/// 客户端要的东西（serial / imageSize / servedEpoch / waitForServe / latency…）
/// 全在 `PreviewWorker` 上——它们不是取帧实现该关心的事，别往这里加。
///
/// 为什么一律进程隔离（用户 2026-11-30 定）：预览实例是第二份 libmpv/解复用，
/// 谁也不知道它还会踩到什么上游缺陷，而它崩掉不该带走正在播放的窗口。DVD 另有
/// 硬理由：libdvdread <= 7.1.1 的输入后端（dvdinput_open/seek/read）是进程级
/// 全局的，同进程第二个实例开同一张盘必踩 `dvdcss_seek(NULL)`（上游修复提交
/// 21ba2d46 尚未发布）。
class PreviewSource : public QObject {
    Q_OBJECT
public:
    using Params = PreviewParams;

    explicit PreviewSource(QObject *parent = nullptr) : QObject(parent) {}
    ~PreviewSource() override = default;

    // ── 子进程 → 取帧实现之间的契约（PreviewThumbnailer 实现的全部）──
    virtual void setParams(const Params &p) = 0;
    virtual void request(qint64 ms) = 0;
    virtual void cancel() = 0;

    virtual QImage image() const = 0;
    virtual bool hasSource() const = 0;
    virtual QString sourcePath() const = 0;
    virtual QString lastError() const = 0;
    /// 命中同一时间桶的缓存次数（子进程报给父进程的诊断计数）。
    virtual quint64 cacheHits() const = 0;

signals:
    void imageChanged();
    void stateChanged();
    /// 请求已满足但可能没有新图（同一时间桶命中）——子进程靠它让父进程的
    /// servedEpoch 前进，否则 RPC `preview` 会一直等到超时。
    void served();
};
