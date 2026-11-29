#pragma once

#include <QCache>
#include <QImage>

#include "PreviewSource.h"
#include <QObject>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QSize>
#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

class QTimer;

struct mpv_handle;
struct mpv_render_context;
struct mpv_event;

/// 进度条缩略图（seekbar thumbnail）：**第二个 libmpv 实例 + 软件渲染**。
///
/// 这份实现只在**预览子进程**里运行（`vsr-player --preview-worker <sock>`，
/// 见 PreviewWorker.h / PreviewSource.h）；主进程不再创建预览实例。
///
/// 为什么是这个形态（调研见 docs/seekbar-thumbnail-research.md）：
///  - mpv 没有内建的"进度条缩略图"功能，OSC 只定义了 `user-data/osc/draw-preview`
///    的交接口，画面要外部 thumbnailer 画；我们不是 OSC 界面，走不通。
///  - MPC-BE/PotPlayer 的"内置解码器实时解"在本项目里等价于再开一个 libmpv
///    实例（Haruna 同款），不需要新进程、不需要 ffmpeg、不需要 IPC/文件轮询。
///  - 取帧走 `MPV_RENDER_API_TYPE_SW`：CPU 渲染进内存（320×180 级别），
///    不碰 GPU/CUDA，不和主播放器的 VSR/VFG 争资源。
///
/// 线程模型（与 AGENTS.md 的"GUI 线程不得同步调 mpv API"一致）：
///  - GUI 线程只发**异步**命令（mpv_command_async；参数在调用内被复制）与
///    渲染上下文调用（mpv_render_context_update/render，约定只在 GUI 线程）。
///  - 属性读取与 `mpv_wait_event` 全部在 eventThread_（每 handle 只能一个线程）。
///  - 产出的 QImage 由 GUI 线程写、可被 RPC 线程读：用 imageMutex_ 保护。
///  - 帧就绪由渲染上下文的 update 回调驱动（VO 线程 → QueuedConnection 到
///    GUI 线程），不用 QTimer 轮询。
///
/// 请求语义（两级 seek，用户的悬停不能等 4K 精确 seek 的 0.3–0.9 s）：
///  1. 时间落到 `kBucketMs` 桶；先发 `absolute+keyframes`（10–20 ms 出图，
///     偏差最多一个 GOP）；同一桶已有图直接复用。
///  2. 悬停静止 `kExactDelayMs` 后对同一目标补 `absolute+exact` 精修，
///     到达后替换显示（并标记该桶已精确）。
class PreviewThumbnailer : public PreviewSource {
    Q_OBJECT
public:
    using Params = PreviewParams;

    static constexpr qint64 kBucketMs = 2000;   ///< 缓存/请求的时间桶
    static constexpr int kExactDelayMs = 80;    ///< 静止多久后补精确 seek
    static constexpr int kCacheEntries = 64;
    /// 一次性装载失败后的冷却：这段时间内的悬停请求一律忽略（用户 2026-11-15：
    /// "失败一次忽略 3 秒内的所有重试请求"）。过冷却后**由下一次悬停**触发重试，
    /// 不做后台定时重试——每次悬停变更就是一次新机会。
    static constexpr int kReloadCooldownMs = 3000;

    explicit PreviewThumbnailer(QObject *parent = nullptr);
    ~PreviewThumbnailer() override;

    /// GUI 线程：更新参数（路径变化会重新 loadfile；其余参数变化只重建链）。
    void setParams(const Params &p);
    /// GUI 线程：请求某毫秒位置的缩略图（0..duration）。
    void request(qint64 ms);
    /// GUI 线程：指针离开进度条（丢弃未完成的目标；在途命令自然结束）。
    void cancel();

    QImage image() const;

    // ── 统计（RPC/测试）──
    QString sourcePath() const;
    bool hasSource() const { return haveSource_.load(); }
    quint64 cacheHits() const override { return cacheHits_.load(); }
    QString lastError() const;

private:
    // ── 内部（GUI 线程）──
    bool ensureCreated();
    void destroyInstance();
    QString buildChain() const;
    void loadSource(const QString &path);
    void unloadSource();
    void applyChain();
    void applyRotate();
    void pump();
    void startSeek(bool exact);
    void onSeekWatchdog();
    void renderFrame();      // update 回调 → GUI 线程
    void publish(const QImage &img, qint64 bucket, bool exact, qint64 ms);
    void noteServed();
    void showCached(qint64 bucket);
    void clearCache();
    void setError(const QString &e);

    // ── 事件线程 ──
    void eventLoop();
    void onFileLoaded();
    void onVideoReconfig();
    void postToGui(std::function<void()> fn);

    static void updateCallbackTrampoline(void *data);

    // mpv 句柄/渲染上下文（生命周期由 ensureCreated/destroyInstance 管）
    mpv_handle *mpv_ = nullptr;
    mpv_render_context *rctx_ = nullptr;
    std::thread eventThread_;
    std::atomic<bool> eventsRunning_{false};
    bool instanceYtdl_ = false;   ///< 实例创建时用的 ytdl 模式（变了要重建）

    // 参数（GUI 写、事件线程读 → 用互斥量；atoims 只给渲染路径）
    mutable QMutex paramsMutex_;
    Params params_;
    std::atomic<int> chainEye_{-1};
    std::atomic<int> chainLayout_{0};
    std::atomic<bool> chainHalf_{false};
    std::atomic<bool> chainHdr_{false};

    // 源信息（事件线程写）
    std::atomic<int> srcW_{0}, srcH_{0};
    std::atomic<int> srcRotate_{0};
    std::atomic<int> outW_{0}, outH_{0};   // video-out-params dw/dh（含裁剪/旋转后）
    std::atomic<bool> haveSource_{false};

    // 请求状态（GUI 线程）
    qint64 wantMs_ = -1;
    qint64 wantBucket_ = -1;
    qint64 lastSeekMs_ = -1;   ///< 上次实际发出的 seek 目标（同目标 seek 不出帧）
    int seekRetries_ = 0;      ///< 看门狗重试计数（防死循环）
    /// 参数代次：链/旋转/宽度变化会 +1。在途 seek 若属于旧代次，其帧
    /// （旧裁剪/旧尺寸）要丢弃，否则切换 3D 布局时会闪一帧错误构图。
    int seekGen_ = 0;
    int busyGen_ = -1;
    bool busy_ = false;
    bool busyExact_ = false;
    qint64 busyBucket_ = -1;
    bool awaitingFrame_ = false;
    qint64 requestStampMs_ = 0;
    qint64 shownBucket_ = -1;
    QCache<qint64, QImage> cache_;
    QSet<qint64> exactDone_;
    QTimer *exactTimer_ = nullptr;
    QTimer *seekWatchdog_ = nullptr;   ///< 在途 seek 超时兜底

    // 产物（GUI 写；事件线程可读）
    mutable QMutex imageMutex_;
    QImage image_;
    std::atomic<quint64> cacheHits_{0};
    std::atomic<bool> createdFailed_{false};
    mutable QMutex errMutex_;
    QString lastError_;
    /// 最近一次"一次性装载"失败的时刻（ms 单调时钟；<0 = 没有失败）。
    /// 冷却窗口内 request() 直接返回；过冷却后由 request() 触发一次重新 loadfile。
    qint64 failedAtMs_ = -1;
};
