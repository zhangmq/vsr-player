#include "PreviewThumbnailer.h"

#include "DoviGpu.h"   // GPU Dolby Vision reshape chain (no-CUDA machines)
#include "Log.h"

#include <mpv/client.h>
#include <mpv/render.h>

#include <QDateTime>
#include <QMutexLocker>
#include <QStringList>
#include <QTimer>
#include <QTransform>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

// ─────────────────────────────────────────────────────────────────────
// 为什么是"进程内第二个 libmpv + 软件渲染"
//
// mpv 没有内建的进度条缩略图（0.41 上游也没有 vf=thumbnail 之类），OSC 只
// 定义了 `user-data/osc/draw-preview` 的**交接口**，画面要外部 thumbnailer
// 自己画；我们不是 OSC 界面，那条路用不上。
//
// MPC-BE/PotPlayer 那种"内置解码器实时解"在本项目里等价于再开一个 libmpv
// 实例（Haruna 同款做法）：不引入新进程、不需要 ffmpeg CLI、不需要 IPC 与
// 文件轮询，解码/旋转/色彩都由 mpv 自己处理。
//
// 取帧用 MPV_RENDER_API_TYPE_SW（video/out/libmpv_sw.c）：CPU 渲进 QImage，
// 320×180 级别单帧 ~1ms，不建第二个 GPU/CUDA 上下文，不与主播放器的
// VSR/VFG 抢显存。
//
// 渲染尺寸：SW_SIZE 决定输出大小，mpv 的 sws 负责缩放；宽高比取 VO 的
// video-out-params（dw/dh，已含裁剪与旋转），所以不做 letterbox 黑边。
// ─────────────────────────────────────────────────────────────────────

namespace {

/// 内容 HDR → SDR 的 tonemap 链（lavfi 桥）。
/// 顺序：转线性 → tonemap → 回 bt709。缩略图在 SW 渲染时统一缩到 320 级别，
/// 所以这里按全分辨率做 tonemap（单帧、每请求一次，实测成本可接受）。
constexpr const char *kTonemapChain =
    "lavfi=[zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,"
    "tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv]";

}  // namespace

PreviewThumbnailer::PreviewThumbnailer(QObject *parent) : PreviewSource(parent) {
    // Debounce the first seek: a pointer that is still moving (or a mouse that
    // jitters by a pixel, which is seconds of video on a feature-length bar) must
    // not fire a seek per event - that is what made the panel flicker through
    // several pictures after the pointer stopped.
    settleTimer_ = new QTimer(this);
    settleTimer_->setSingleShot(true);
    settleTimer_->setInterval(kSettleDelayMs);
    connect(settleTimer_, &QTimer::timeout, this, [this] {
        if (wantMs_ >= 0)
            pump();
    });

    // Refine only after the fast frame has been on screen for kExactDelayMs
    // (a sweep must not pay for exact decodes it will throw away).
    exactTimer_ = new QTimer(this);
    exactTimer_->setSingleShot(true);
    exactTimer_->setInterval(kExactDelayMs);
    connect(exactTimer_, &QTimer::timeout, this, [this] {
        if (wantMs_ < 0)
            return;
        startSeek(true);
    });

    // Watchdog for an in-flight seek: mpv does not emit a frame for a seek to
    // the position it is already at (measured: re-requesting the same time after
    // a chain rebuild never produced an update callback). On timeout drop the
    // in-flight state and keep going; two consecutive misses for one request give
    // up and keep the last picture.
    seekWatchdog_ = new QTimer(this);
    seekWatchdog_->setSingleShot(true);
    seekWatchdog_->setInterval(3000);
    connect(seekWatchdog_, &QTimer::timeout, this, &PreviewThumbnailer::onSeekWatchdog);
}

PreviewThumbnailer::~PreviewThumbnailer() {
    destroyInstance();
}

// ── 生命周期 ─────────────────────────────────────────────────────────

bool PreviewThumbnailer::ensureCreated() {
    if (mpv_)
        return true;
    if (createdFailed_)
        return false;

    mpv_ = mpv_create();
    if (!mpv_) {
        setError(QStringLiteral("mpv_create failed"));
        createdFailed_ = true;
        return false;
    }

    auto opt = [this](const char *k, const char *v) {
        int e = mpv_set_option_string(mpv_, k, v);
        if (e < 0)
            MLOG_WARN("thumb: option %s=%s rejected: %s", k, v, mpv_error_string(e));
    };

    // 独立于用户的 mpv 配置：不读 mpv.conf、不加载脚本/OSC/输入绑定。
    opt("vo", "libmpv");
    opt("config", "no");
    opt("load-scripts", "no");
    opt("osc", "no");
    {
        // yt-dlp 源（YouTube 等）必须让**本实例自己**跑一次 yt-dlp：
        // stream-open-filename 在主实例里可能是 edl://（内含签名直链 + 请求头），
        // 复制过来也未必能开；由 mpv 自己的 ytdl_hook 解析最稳。
        // ⚠ `ytdl` 不是运行期选项，只能在创建前设 → 模式变化时重建实例。
        QMutexLocker l(&paramsMutex_);
        instanceYtdl_ = params_.ytdl;
        opt("ytdl", params_.ytdl ? "yes" : "no");
    }
    // 主实例解析出来的 HTTP 头（bilibili CDN 缺 Referer/UA 会 403）。
    // 这两项是 ytdl_hook 设的**文件级**选项，属性读得到值。
    {
        QMutexLocker l(&paramsMutex_);
        if (!params_.userAgent.isEmpty())
            opt("user-agent", params_.userAgent.toUtf8().constData());
        if (!params_.headers.isEmpty())
            opt("http-header-fields", params_.headers.toUtf8().constData());
    }
    // 预览只需要一帧：让 yt-dlp 选最低画质（thumbfast 同款），解析/下载都快
    opt("ytdl-format", "worst");
    opt("input-default-bindings", "no");
    opt("input-vo-keyboard", "no");
    opt("autoload-files", "no");
    opt("sub-auto", "no");
    opt("audio", "no");
    opt("sub", "no");
    opt("pause", "yes");
    opt("osd-level", "0");
    opt("osd-bar", "no");
    opt("force-window", "no");
    opt("terminal", "no");
    opt("msg-level", "all=warn");
    // Frame grabbing only needs "jump to the target, decode one frame": keep the
    // readahead small.
    // WARNING: do not pin `vd-lavc-threads=2` (the old config copied thumbfast).
    // An exact seek decodes from the previous keyframe; on 4K HEVC that measured
    // ~10 ms/frame with 2 threads, so a median GOP (85 frames) costs 0.85 s and a
    // long one 1.5 s - enough to trip the watchdog. Default threads: 3.2 ms/frame
    // (0.3 s). Same for skiploopfilter/fast: speed tricks from the 2-thread era,
    // paid for with picture quality.
    opt("demuxer-readahead-secs", "0");
    opt("demuxer-max-bytes", "128KiB");
    opt("hwdec", "no");
    opt("sws-scaler", "fast-bilinear");

    int e = mpv_initialize(mpv_);
    if (e < 0) {
        setError(QStringLiteral("mpv_initialize: %1").arg(mpv_error_string(e)));
        destroyInstance();
        createdFailed_ = true;
        return false;
    }

    const char *api = MPV_RENDER_API_TYPE_SW;
    mpv_render_param rp[] = {
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(api)},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    e = mpv_render_context_create(&rctx_, mpv_, rp);
    if (e < 0) {
        setError(QStringLiteral("render_context_create(sw): %1").arg(mpv_error_string(e)));
        destroyInstance();
        createdFailed_ = true;
        return false;
    }
    mpv_render_context_set_update_callback(rctx_, &PreviewThumbnailer::updateCallbackTrampoline,
                                           this);
    mpv_request_log_messages(mpv_, "warn");

    eventsRunning_.store(true);
    eventThread_ = std::thread(&PreviewThumbnailer::eventLoop, this);
    MLOG_INFO("thumb: instance ready (sw render, short edge %dpx)", params_.shortEdge);
    return true;
}

void PreviewThumbnailer::destroyInstance() {
    if (rctx_)
        mpv_render_context_set_update_callback(rctx_, nullptr, nullptr);
    eventsRunning_.store(false);
    if (eventThread_.joinable()) {
        if (mpv_)
            mpv_wakeup(mpv_);
        eventThread_.join();
    }
    if (rctx_) {
        mpv_render_context_free(rctx_);
        rctx_ = nullptr;
    }
    if (mpv_) {
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
    }
    haveSource_.store(false);
}

// ── 参数 ─────────────────────────────────────────────────────────────

QString PreviewThumbnailer::buildChain() const {
    // 只在事件/渲染之外使用：读原子量，避免和 GUI 线程的 Params 竞争。
    const int eye = chainEye_.load();
    const int layout = chainLayout_.load();
    const bool half = chainHalf_.load();

    QStringList parts;
    // Dolby Vision: the SW renderer has no DV support, so reshape to PQ/BT.2020
    // first (no-op for every other frame). Must run before the eye/crop and the
    // HDR tonemap chain below.
    //
    // On a machine without CUDA the GPU chain (FFmpeg's libplacebo filter) is
    // preferred over the software vf_dovi: mpv decodes every frame between the
    // seek's keyframe and the target through the chain, so a 20 ms/frame
    // reshape instead of a ~180 ms one (weak CPUs) is the difference between a
    // prompt thumbnail and the 3 s seek watchdog firing.
    parts << (srcDvProfile_.load() > 0 && dovi::gpuChainAvailable()
                  ? QString::fromLatin1(dovi::gpuChain())
                  : QStringLiteral("dovi"));
    if (eye >= 0) {
        // SBS：左/右半；TAB：上/下半。half（源里每眼已被压扁一半）裁完
        // 要按 split 轴拉回 2 倍，否则缩略图是"宽扁"的。
        // half：源里每眼被压扁一半，裁完要按 split 轴拉回 2 倍。⚠ 必须
        // setsar=1：crop 会把像素宽高比改成 1:2 来保持显示比，直接 scale
        // 会让 mpv 的 dw/dh 再乘一次（实测 640x360 变 640x720）。
        if (layout == 0) {
            parts << QStringLiteral("crop=iw/2:ih:%1:0").arg(eye ? QStringLiteral("iw/2")
                                                                 : QStringLiteral("0"));
            if (half)
                parts << QStringLiteral("scale=iw*2:ih") << QStringLiteral("setsar=1");
        } else {
            parts << QStringLiteral("crop=iw:ih/2:0:%1").arg(eye ? QStringLiteral("ih/2")
                                                                 : QStringLiteral("0"));
            if (half)
                parts << QStringLiteral("scale=iw:ih*2") << QStringLiteral("setsar=1");
        }
    }
    if (chainHdr_.load())
        parts << QString::fromLatin1(kTonemapChain);
    return parts.join(QLatin1Char(','));
}

void PreviewThumbnailer::applyChain() {
    if (!mpv_)
        return;
    const QByteArray chain = buildChain().toUtf8();
    const char *argv[] = {"vf", "set", chain.constData(), nullptr};
    int e = mpv_command_async(mpv_, 0, argv);
    if (e < 0) {
        MLOG_WARN("thumb: vf set failed: %s", mpv_error_string(e));
        return;
    }
    MLOG_INFO("thumb: vf='%s'", chain.isEmpty() ? "(none)" : chain.constData());
}

void PreviewThumbnailer::applyRotate() {
    if (!mpv_)
        return;
    int rot = 0;
    {
        QMutexLocker l(&paramsMutex_);
        rot = params_.rotate;
    }
    const std::string v = std::to_string(((rot % 360) + 360) % 360);
    const char *argv[] = {"set", "video-rotate", v.c_str(), nullptr};
    int e = mpv_command_async(mpv_, 0, argv);
    if (e < 0)
        MLOG_WARN("thumb: set video-rotate failed: %s", mpv_error_string(e));
}

void PreviewThumbnailer::setParams(const Params &p) {
    Params old;
    {
        QMutexLocker l(&paramsMutex_);
        old = params_;
        params_ = p;
    }
    chainEye_.store(p.eye);
    chainLayout_.store(p.layout);
    chainHalf_.store(p.half);
    chainHdr_.store(p.hdr);

    if (p.path != old.path) {
        wantMs_ = -1;
        seekMs_ = -1;
        seekExact_ = false;   // 旧文件在途 seek 的帧不能落到新文件上
        failedAtMs_ = -1;    // 换文件 = 重新开始，冷却窗口作废
        {
            QMutexLocker l(&errMutex_);
            lastError_.clear();
        }
        busy_ = false;
        awaitingFrame_ = false;
        seekWatchdog_->stop();
        settleTimer_->stop();
        exactTimer_->stop();
        if (p.path.isEmpty()) {
            unloadSource();
            emit stateChanged();
            return;
        }
        if (!ensureCreated())
            return;
        loadSource(p.path);
        return;
    }

    const bool chainChanged =
        p.eye != old.eye || p.layout != old.layout || p.half != old.half || p.hdr != old.hdr;
    if (p.path != old.path || chainChanged || p.rotate != old.rotate ||
        p.shortEdge != old.shortEdge)
        MLOG_VERBOSE("thumb: params short=%d eye=%d layout=%d half=%d hdr=%d rot=%d path='%s'",
                     p.shortEdge, p.eye, p.layout, p.half ? 1 : 0, p.hdr ? 1 : 0, p.rotate,
                     p.path.toUtf8().constData());
    // HTTP 头变了（换站/换页）→ 必须重新 load（旧连接的请求头不会跟着变）
    const bool headersChanged =
        p.userAgent != old.userAgent || p.headers != old.headers;
    if (headersChanged && !p.path.isEmpty()) {
        loadSource(p.path);
        return;
    }
    const bool rotateChanged = p.rotate != old.rotate;
    const bool sizeChanged = p.shortEdge != old.shortEdge;

    if (chainChanged || rotateChanged || sizeChanged)
        seekMs_ = -1;   // 在途 seek 的帧属于旧构图 → 丢弃
    if (chainChanged)
        applyChain();
    if (rotateChanged)
        applyRotate();
    if ((chainChanged || rotateChanged) && wantMs_ >= 0)
        pump();
}

void PreviewThumbnailer::loadSource(const QString &path) {
    bool wantYtdl = false;
    {
        QMutexLocker l(&paramsMutex_);
        wantYtdl = params_.ytdl;
    }
    if (mpv_ && instanceYtdl_ != wantYtdl) {
        // ytdl 只能在创建前设置：换了源类型就重建（只在不带 ytdl 的直链与
        // yt-dlp 源之间切换时发生，不常见；代价 ~30ms + 重新 loadfile）。
        MLOG_INFO("thumb: recreate instance (ytdl %d -> %d)", instanceYtdl_ ? 1 : 0,
                  wantYtdl ? 1 : 0);
        destroyInstance();
        if (!ensureCreated())
            return;
    }
    applyChain();
    applyRotate();
    haveSource_.store(false);
    outW_.store(0);
    outH_.store(0);
    const QByteArray p = path.toUtf8();
    const char *argv[] = {"loadfile", p.constData(), "replace", nullptr};
    int e = mpv_command_async(mpv_, 0, argv);
    if (e < 0) {
        setError(QStringLiteral("loadfile: %1").arg(mpv_error_string(e)));
        return;
    }
    // 网络源的 stream-open-filename 是自包含 `edl://`（bilibili/YouTube 实测
    // 几十 KB），整条打进日志既刷屏又没法读——只记前 96 字节 + 总长度。
    const QByteArray shown = p.size() > 96 ? p.left(96) + "…" : p;
    MLOG_INFO("thumb: load '%s' (%d bytes)", shown.constData(), int(p.size()));
}

void PreviewThumbnailer::unloadSource() {
    if (!mpv_)
        return;
    haveSource_.store(false);
    outW_.store(0);
    outH_.store(0);
    const char *argv[] = {"stop", nullptr};
    mpv_command_async(mpv_, 0, argv);
}

// ── 请求 ─────────────────────────────────────────────────────────────

void PreviewThumbnailer::request(qint64 ms) {
    if (!ensureCreated())
        return;
    ms = std::max<qint64>(0, ms);
    // 一次性装载失败过 → 允许重试，但**失败后 kReloadCooldownMs 内的请求一律忽略**
    //（用户 2026-11-15 定：不做后台定时重试；每次悬停变更是一次新机会，失败就失败）。
    if (!haveSource_.load() && failedAtMs_ >= 0) {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - failedAtMs_ < kReloadCooldownMs) {
            MLOG_VERBOSE("thumb: reload suppressed (%.1fs of %ds cooldown)",
                         double(now - failedAtMs_) / 1000.0, kReloadCooldownMs / 1000);
            return;
        }
        QString path;
        {
            QMutexLocker l(&paramsMutex_);
            path = params_.path;
        }
        failedAtMs_ = -1;
        {
            QMutexLocker l(&errMutex_);
            lastError_.clear();
        }
        MLOG_INFO("thumb: reload after load failure (hover-driven retry)");
        // 重新 loadfile：本次请求留在 wantMs_ 里，FILE_LOADED 后 pump() 会服务它
        //（与"第一次悬停触发懒加载"同一条路径，不额外排队）。
        loadSource(path);
    }
    MLOG_VERBOSE("thumb: request %.1fs", double(ms) / 1000.0);
    wantMs_ = ms;
    exactTimer_->stop();
    settleTimer_->start();   // 等指针停住再 seek（去抖，见 ctor）
}

void PreviewThumbnailer::cancel() {
    wantMs_ = -1;        // 目标不再等于已受理的 seek → 那一帧作废
    if (settleTimer_)
        settleTimer_->stop();
    if (exactTimer_)
        exactTimer_->stop();
}

void PreviewThumbnailer::pump() {
    if (!mpv_ || wantMs_ < 0)
        return;
    if (!haveSource_.load())
        return;   // 等 FILE_LOADED
    startSeek(false);
}

void PreviewThumbnailer::startSeek(bool exact) {
    if (!mpv_ || wantMs_ < 0)
        return;
    // A seek in flight must NOT block the next target: mpv supersedes it, and waiting
    // for its frame would show a picture for a position the pointer already left.
    // The stale frame is dropped on arrival (its target != wantMs_ below).
    // Both stages target the same millisecond: the fast seek lands on the
    // keyframe at/below it (mpv semantics), the exact one decodes to the target.
    // No buckets, no nudging.
    const qint64 target = wantMs_;
    if (target == seekMs_ && (!exact || seekExact_)) {
        // The picture on screen is already this target: mpv would not emit another
        // frame for the same seek. Re-running the *fast* pass on top of it is worse
        // than pointless - it replaces the refined picture with the coarse keyframe
        // one, which is why the panel changed on every repeated request for the same
        // position (a click re-requests it, see ProgressSlider.onPressed).
        cacheHits_.fetch_add(1);   // no new decode (keeps the cacheHits meaning)
        if (!seekExact_ && !exactTimer_->isActive())
            exactTimer_->start();  // fast picture only: refine it
        noteServed();
        return;
    }
    const double sec = double(target) / 1000.0;
    char tbuf[32];
    std::snprintf(tbuf, sizeof tbuf, "%.3f", sec);
    const char *argv[] = {"seek", tbuf, exact ? "absolute+exact" : "absolute+keyframes", nullptr};
    // The target travels with the command as reply_userdata; mpv echoes it back when
    // it has taken the seek (see MPV_EVENT_COMMAND_REPLY and the frame check).
    int e = mpv_command_async(mpv_, uint64_t(target), argv);
    if (e < 0) {
        MLOG_WARN("thumb: seek(%s) failed: %s", tbuf, mpv_error_string(e));
        busy_ = false;
        awaitingFrame_ = false;
        return;
    }
    seekMs_ = target;
    seekExact_ = exact;
    busy_ = true;
    awaitingFrame_ = true;
    requestStampMs_ = QDateTime::currentMSecsSinceEpoch();
    exactTimer_->stop();
    seekWatchdog_->start();
    MLOG_VERBOSE("thumb: seek %.3f (%s)", sec, exact ? "exact" : "keyframes");
}

void PreviewThumbnailer::onSeekWatchdog() {
    if (!busy_)
        return;
    MLOG_WARN("thumb: seek timeout (target=%.3fs, retry=%d)", double(seekMs_) / 1000.0,
              seekRetries_ + 1);
    busy_ = false;
    awaitingFrame_ = false;
    if (++seekRetries_ >= 2) {
        seekRetries_ = 0;
        wantMs_ = -1;   // 两次都没出帧：放弃这次请求，保留上一张图
        return;
    }
    pump();   // serve the newer request if there is one, else retry this target
}

void PreviewThumbnailer::noteServed() {
    emit served();
}

void PreviewThumbnailer::publish(const QImage &img, bool exact, qint64 stampMs) {
    {
        QMutexLocker l(&imageMutex_);
        image_ = img;
    }
    MLOG_VERBOSE("thumb: publish %s %dx%d latency=%lldms", exact ? "exact" : "keyframe",
                 img.width(), img.height(),
                 (long long)(stampMs > 0 ? QDateTime::currentMSecsSinceEpoch() - stampMs : -1));
    noteServed();
    seekRetries_ = 0;
    if (seekWatchdog_)
        seekWatchdog_->stop();
    emit imageChanged();
}

// ── 渲染（GUI 线程）──────────────────────────────────────────────────

void PreviewThumbnailer::updateCallbackTrampoline(void *data) {
    auto *self = static_cast<PreviewThumbnailer *>(data);
    if (!self)
        return;
    // VO 线程 → GUI 线程（渲染上下文约定只在 GUI 线程调用）。
    QMetaObject::invokeMethod(self, [self] { self->renderFrame(); }, Qt::QueuedConnection);
}

void PreviewThumbnailer::renderFrame() {
    if (!rctx_)
        return;
    const uint64_t flags = mpv_render_context_update(rctx_);
    if (!(flags & MPV_RENDER_UPDATE_FRAME))
        return;

    // A seek in progress means the VO still shows the *previous* picture while
    // `time-pos` already reports the target: rendering now would publish the old
    // frame as if it were the target (measured: the exact pass published the
    // keyframe picture, the real frame arrived 350 ms later and was dropped).
    // Reading the property synchronously is safe here - this is a private
    // instance with hwdec=no, so there are no DR images for the GUI thread to
    // serve (that is what makes synchronous reads deadlock in the main player).
    if (awaitingFrame_) {
        int seeking = 0;
        if (mpv_get_property(mpv_, "seeking", MPV_FORMAT_FLAG, &seeking) >= 0 && seeking) {
            MLOG_VERBOSE("thumb: texture not ready while seeking (target=%.3f)",
                         double(seekMs_) / 1000.0);
            return;
        }
    }

    int w = 0, h = 0;
    {
        int dw = outW_.load(), dh = outH_.load();
        if (dw <= 0 || dh <= 0) {
            // VO 还没报出参数：用源尺寸 + 裁剪/旋转自己算（下一帧会纠正）。
            int sw = srcW_.load(), sh = srcH_.load();
            if (sw <= 0 || sh <= 0) {
                dw = 16;
                dh = 9;
            } else {
                if (chainEye_.load() >= 0 && !chainHalf_.load())
                    (chainLayout_.load() == 0 ? sw : sh) /= 2;
                int rot = 0;
                {
                    QMutexLocker l(&paramsMutex_);
                    rot = params_.rotate;
                }
                if (((rot + srcRotate_.load()) % 180) == 90)
                    std::swap(sw, sh);
                dw = sw;
                dh = sh;
            }
        }
        // 按**短边**定尺寸（用户 2026-11-30）：横屏固定高度、竖屏固定宽度，长边按
        // 画面宽高比算。宽高比用 VO 报的 dw/dh（已含 3D 裁剪与旋转）。
        int shortEdge = 216;
        {
            QMutexLocker l(&paramsMutex_);
            shortEdge = std::clamp(params_.shortEdge, 64, 1024);
        }
        // 短边固定、长边按比例；长边超过上限（258/108 × 短边）时整体缩小，保住比例。
        const double maxLong = double(shortEdge) * kPreviewMaxLongOverShort;
        double rw = dw >= dh ? double(shortEdge) * dw / dh : double(shortEdge);
        double rh = dw >= dh ? double(shortEdge) : double(shortEdge) * dh / dw;
        const double fit = std::min(1.0, maxLong / std::max(rw, rh));
        w = std::clamp(int(std::lround(rw * fit)), 16, 2048);
        h = std::clamp(int(std::lround(rh * fit)), 16, 2048);
    }

    QImage img(w, h, QImage::Format_ARGB32);
    if (img.isNull())
        return;

    int sz[2] = {w, h};
    const char *fmt = "bgra";
    size_t stride = size_t(img.bytesPerLine());
    void *ptr = img.bits();
    mpv_render_param rp[] = {
        {MPV_RENDER_PARAM_SW_SIZE, sz},
        {MPV_RENDER_PARAM_SW_FORMAT, const_cast<char *>(fmt)},
        {MPV_RENDER_PARAM_SW_STRIDE, &stride},
        {MPV_RENDER_PARAM_SW_POINTER, ptr},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    MLOG_VERBOSE("thumb: render %dx%d awaiting=%d out=%dx%d", w, h, awaitingFrame_ ? 1 : 0,
                 outW_.load(), outH_.load());
    int e = mpv_render_context_render(rctx_, rp);
    if (e < 0) {
        MLOG_WARN("thumb: render failed: %s", mpv_error_string(e));
        return;
    }

    // SW 渲染器不做旋转（见 src/mpv/video/out/vo_libmpv.c 的补丁）：帧原样
    // 缩放，这里按 mpv 报的 rotate（= 文件元数据 + 菜单角度）在 CPU 上转。
    // 384×216 级别的 QImage 旋转 <1ms。
    const int rot = ((srcRotate_.load() % 360) + 360) % 360;
    if (rot == 90 || rot == 180 || rot == 270) {
        QTransform tf;
        tf.rotate(rot);
        img = img.transformed(tf, Qt::FastTransformation);
    }

    if (!awaitingFrame_)
        return;   // 首帧/多余帧（例如暂停态的首帧）直接丢弃
    awaitingFrame_ = false;
    // Only the current request may reach the screen: a frame for a superseded
    // request is dropped outright. Showing it used to make the panel flicker
    // through several pictures after the pointer stopped (each one a keyframe
    // from an older position) - the user's "it changes several times" report.
    if (wantMs_ < 0 || seekRepliedMs_.load() != wantMs_) {
        // The seek mpv has taken is not the one we want any more: the pointer moved
        // (maybe before mpv even started the newer seek, in which case the frame
        // belongs to the previous target), or the request/source was dropped.
        MLOG_VERBOSE("thumb: drop frame (taken %.3f, want %.3f)",
                     double(seekRepliedMs_.load()) / 1000.0, double(wantMs_) / 1000.0);
        busy_ = false;
        if (!settleTimer_->isActive() && seekMs_ != wantMs_)
            pump();   // 停住且还没人发过这个目标 → 现在追；还在动就等去抖
        return;
    }
    const bool exact = seekExact_;   // the in-flight seek's mode (see startSeek)
    const qint64 stamp = requestStampMs_;
    busy_ = false;
    publish(img, exact, stamp);

    if (exact) {
        wantMs_ = -1;      // exact picture is on screen, request complete
        return;
    }
    if (!exactTimer_->isActive())
        exactTimer_->start();   // fast frame first, refine when idle
}

// ── 事件线程 ─────────────────────────────────────────────────────────

void PreviewThumbnailer::postToGui(std::function<void()> fn) {
    QMetaObject::invokeMethod(this, std::move(fn), Qt::QueuedConnection);
}

void PreviewThumbnailer::eventLoop() {
    while (eventsRunning_.load()) {
        mpv_event *ev = mpv_wait_event(mpv_, 0.05);
        switch (ev->event_id) {
        case MPV_EVENT_NONE:
            continue;
        case MPV_EVENT_FILE_LOADED:
            onFileLoaded();
            break;
        case MPV_EVENT_VIDEO_RECONFIG:
            onVideoReconfig();
            break;
        case MPV_EVENT_COMMAND_REPLY:
            // Only our seeks carry a non-zero userdata (= their target ms); every
            // other command uses 0.
            if (ev->reply_userdata != 0)
                seekRepliedMs_.store(qint64(ev->reply_userdata));
            break;
        case MPV_EVENT_END_FILE: {
            // 失败要记下来：悬停气泡据此显示"无法获取"（用户 2026-11-15 要求
            // 失败时也给气泡；面板形态/尺寸不变）。正常 unload 不算失败。
            auto *ef = static_cast<mpv_event_end_file *>(ev->data);
            const bool failed = ef && ef->reason == MPV_END_FILE_REASON_ERROR;
            haveSource_.store(false);
            postToGui([this, failed] {
                if (failed) {
                    {
                        QMutexLocker l(&errMutex_);
                        if (lastError_.isEmpty())
                            lastError_ = QStringLiteral("load failed");
                    }
                    failedAtMs_ = QDateTime::currentMSecsSinceEpoch();
                }
                emit stateChanged();
            });
            break;
        }
        case MPV_EVENT_LOG_MESSAGE: {
            auto *m = static_cast<mpv_event_log_message *>(ev->data);
            if (m && m->level && (m->level[0] == 'e' || m->level[0] == 'w'))
                MLOG_WARN("thumb: %s: %s", m->prefix ? m->prefix : "mpv",
                          m->text ? m->text : "");
            break;
        }
        case MPV_EVENT_SHUTDOWN:
            eventsRunning_.store(false);
            break;
        default:
            break;
        }
    }
}

void PreviewThumbnailer::onFileLoaded() {
    // 源尺寸（未旋转）与元数据旋转：video-params 是解码后的参数。
    int w = 0, h = 0, rot = 0;
    mpv_node node;
    if (mpv_get_property(mpv_, "video-params", MPV_FORMAT_NODE, &node) >= 0) {
        if (node.format == MPV_FORMAT_NODE_MAP) {
            for (int i = 0; i < node.u.list->num; i++) {
                const char *k = node.u.list->keys[i];
                mpv_node *v = &node.u.list->values[i];
                if (!k)
                    continue;
                if (!strcmp(k, "w") && v->format == MPV_FORMAT_INT64)
                    w = int(v->u.int64);
                else if (!strcmp(k, "h") && v->format == MPV_FORMAT_INT64)
                    h = int(v->u.int64);
                else if (!strcmp(k, "rotate") && v->format == MPV_FORMAT_INT64)
                    rot = int(v->u.int64);
            }
        }
        mpv_free_node_contents(&node);
    }
    srcW_.store(w);
    srcH_.store(h);
    srcRotate_.store(rot);
    // Dolby Vision profile: decides whether buildChain() uses the GPU reshape.
    srcDvProfile_.store(dovi::profileFromMpv(mpv_));
    haveSource_.store(true);
    MLOG_INFO("thumb: file loaded %dx%d rotate=%d", w, h, rot);
    postToGui([this] {
        // 载入成功 → 清"失败"状态（否则气泡里的"无法获取"会一直留着，
        // 也会让下一次失败的计时从旧值起算）。
        failedAtMs_ = -1;
        {
            QMutexLocker l(&errMutex_);
            lastError_.clear();
        }
        applyChain();   // 链要在文件载入后设置（之前没有 vo_chain）
        pump();
        emit stateChanged();
    });
}

void PreviewThumbnailer::onVideoReconfig() {
    // 旋转（video-rotate）在运行期可变：视频链重建时重读一次源参数，否则
    // 我们的 CPU 旋转角会停在文件载入时的值（实测 set-rotate 后旋转丢失）。
    {
        int w = 0, h = 0, rot = 0;
        mpv_node vnode;
        if (mpv_get_property(mpv_, "video-params", MPV_FORMAT_NODE, &vnode) >= 0) {
            if (vnode.format == MPV_FORMAT_NODE_MAP) {
                for (int i = 0; i < vnode.u.list->num; i++) {
                    const char *k = vnode.u.list->keys[i];
                    mpv_node *v = &vnode.u.list->values[i];
                    if (!k)
                        continue;
                    if (!strcmp(k, "w") && v->format == MPV_FORMAT_INT64)
                        w = int(v->u.int64);
                    else if (!strcmp(k, "h") && v->format == MPV_FORMAT_INT64)
                        h = int(v->u.int64);
                    else if (!strcmp(k, "rotate") && v->format == MPV_FORMAT_INT64)
                        rot = int(v->u.int64);
                }
            }
            mpv_free_node_contents(&vnode);
        }
        if (w > 0 && h > 0) {
            srcW_.store(w);
            srcH_.store(h);
        }
        srcRotate_.store(rot);
    }

    int dw = 0, dh = 0;
    mpv_node node;
    if (mpv_get_property(mpv_, "video-out-params", MPV_FORMAT_NODE, &node) >= 0) {
        if (node.format == MPV_FORMAT_NODE_MAP) {
            for (int i = 0; i < node.u.list->num; i++) {
                const char *k = node.u.list->keys[i];
                mpv_node *v = &node.u.list->values[i];
                if (!k)
                    continue;
                if (!strcmp(k, "dw") && v->format == MPV_FORMAT_INT64)
                    dw = int(v->u.int64);
                else if (!strcmp(k, "dh") && v->format == MPV_FORMAT_INT64)
                    dh = int(v->u.int64);
            }
        }
        mpv_free_node_contents(&node);
    }
    outW_.store(dw);
    outH_.store(dh);
    MLOG_VERBOSE("thumb: out %dx%d", dw, dh);
}

// ── 查询（跨线程安全）───────────────────────────────────────────────

QImage PreviewThumbnailer::image() const {
    QMutexLocker l(&imageMutex_);
    return image_;
}

QString PreviewThumbnailer::sourcePath() const {
    QMutexLocker l(&paramsMutex_);
    return params_.path;
}

QString PreviewThumbnailer::lastError() const {
    QMutexLocker l(&errMutex_);
    return lastError_;
}

// ── 杂项 ─────────────────────────────────────────────────────────────

void PreviewThumbnailer::setError(const QString &e) {
    {
        QMutexLocker l(&errMutex_);
        lastError_ = e;
    }
    MLOG_ERR("thumb: %s", e.toUtf8().constData());
}
