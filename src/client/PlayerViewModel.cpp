#include "PlayerViewModel.h"
#include "BlurayDisc.h"
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include "MpvController.h"
#include "PreviewWorker.h"
#include "DoviGpu.h"          // GPU DV reshape chain (no-CUDA machines)
#include "FrucBackend.h"
#include "HdrOutput.h"        // hdr::setUpconvertOptIn / setUpconvertLuminanceOverride
#include "TrueHdrParams.h"    // TrueHDR 参数区间/默认值（客户端单一来源）
#include "TimeFormat.h"       // 时钟文本单一事实源（h:mm:ss / m:ss）
#include "Log.h"

#include <QMetaObject>
#include <QVariantMap>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QDir>
#include <QSet>
#include <QSaveFile>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QLocale>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>

namespace {

// seek 门控失败兜底（ms）：不可 seek 的流上 mpv 不会发 seeking 翻转，
// 超时后放行下一步，避免方向键永久失效（正常 seek 远快于此）。
constexpr int64_t kSeekGateTimeoutMs = 5000;

/// 网络源预览的"停留门控"：第一次悬停不立刻拉流，指针在进度条上停住这么久才
/// 让子进程去开第二路连接（用户 2026-11-30 定：扫一下进度条就在远端多开一路
/// 连接，容易被站点当成异常并发；停留门控比"缩短闲置关闭时间"更安全——频繁
/// 建连/断连本身更像爬虫）。本地文件与光盘不走这条（没有远端并发问题）。
constexpr int kNetworkPreviewDwellMs = 500;

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// Older versions let mpv write its full default watch-later option list. Those
/// files are read by mpv even after `--watch-later-options=start`, so strip the
/// stale options once and keep only the resume position (plus comments used by
/// mpv's redirect entries). Position memory stays with mpv; all other per-file
/// state lives in track-memory.json.
static void migrateLegacyWatchLaterFiles() {
    const std::string dir = MpvController::watchLaterDir();
    if (dir.empty())
        return;
    QDir d(QString::fromStdString(dir));
    if (!d.exists())
        return;
    int rewritten = 0;
    int removed = 0;
    const QFileInfoList files = d.entryInfoList(QDir::Files);
    for (const QFileInfo &fi : files) {
        QFile in(fi.absoluteFilePath());
        if (!in.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        QTextStream ts(&in);
        QStringList keep;
        bool changed = false;
        while (!ts.atEnd()) {
            const QString line = ts.readLine();
            const QString trimmed = line.trimmed();
            if (trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QStringLiteral("start=")))
                keep << line;
            else if (!trimmed.isEmpty())
                changed = true;
        }
        in.close();
        if (!changed)
            continue;
        if (keep.isEmpty()) {
            if (QFile::remove(fi.absoluteFilePath()))
                removed++;
            continue;
        }
        QSaveFile out(fi.absoluteFilePath());
        if (!out.open(QIODevice::WriteOnly | QIODevice::Text))
            continue;
        QTextStream os(&out);
        for (const QString &line : keep)
            os << line << '\n';
        if (out.commit())
            rewritten++;
    }
    if (rewritten || removed)
        MLOG_INFO("watch-later: stripped stale options from %d file(s), removed %d option-only file(s)",
                  rewritten, removed);
}

/// Video metadata parsed from mpv's composed edition title. mpv builds the
/// codec descriptor from the actual stream params, but yt-dlp format labels
/// often already carry the resolution, so mpv skips the duplicate dimensions:
///   "401 - 3840x2160 (2160p60) (av1 60 fps 12315 kbps)"
/// Other sites keep them in the descriptor:
///   "1080P 高清 (hevc 1920x1080 29 fps 1689 kbps)"
struct EditionMeta {
    bool ok = false;
    int width = 0;
    int height = 0;
    int kbps = 0;
    QString codec;
};

EditionMeta parseEditionMeta(const QString &title)
{
    static const QRegularExpression desc_re(QStringLiteral(
        R"(\(([A-Za-z0-9_.+\-]+)(?: \[[^\]]*\])? (\d+)x(\d+)([^)]*)\))"));
    static const QRegularExpression kbps_re(QStringLiteral(R"((\d+)\s*kbps)"));
    auto it = desc_re.globalMatch(title);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const int w = m.captured(2).toInt();
        const int h = m.captured(3).toInt();
        if (w <= 0 || h <= 0) continue;
        EditionMeta out;
        out.ok = true;
        out.width = w;
        out.height = h;
        out.codec = m.captured(1);
        const QRegularExpressionMatch km = kbps_re.match(m.captured(4));
        if (km.hasMatch()) out.kbps = km.captured(1).toInt();
        return out;
    }

    // yt-dlp format labels such as "401 - 3840x2160 (2160p60)" already include
    // the resolution, so mpv's codec descriptor has only the codec parameters.
    // Read the resolution from the label and find the video descriptor that
    // follows it.
    static const QRegularExpression dims_re(QStringLiteral(
        R"(\b(\d{3,5})x(\d{3,5})\b)"));
    static const QRegularExpression paren_re(QStringLiteral(
        R"(\(([A-Za-z0-9_.+\-]+)(?: \[[^\]]*\])?([^)]*)\))"));
    static const QRegularExpression video_codec_re(QStringLiteral(
        R"(^(?:av1|av01|vp9|vp09|vp8|vp08|h264|avc1|avc3|hevc|h265|hev1|hvc1|)"
        R"(mpeg2video|mpeg4|mp4v|vc1|wmv[123]|theora|mjpeg|vp6[af]?|h263p?|)"
        R"(flv1?|rv[34]0|prores|dnxhd|dnxhr|ffv1|rawvideo)(?:[._].*)?$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression fps_re(QStringLiteral(
        R"(\b\d+(?:\.\d+)?\s*fps\b)"));

    const QRegularExpressionMatch dm = dims_re.match(title);
    if (!dm.hasMatch()) return {};
    const int width = dm.captured(1).toInt();
    const int height = dm.captured(2).toInt();
    if (width <= 0 || height <= 0) return {};

    EditionMeta fps_fallback;
    auto di = paren_re.globalMatch(title, dm.capturedEnd());
    while (di.hasNext()) {
        const QRegularExpressionMatch m = di.next();
        const QString codec = m.captured(1);
        const QString rest = m.captured(2);
        const bool known = video_codec_re.match(codec).hasMatch();
        const bool has_fps = fps_re.match(rest).hasMatch();
        if (!known && !has_fps) continue;

        EditionMeta out;
        out.ok = true;
        out.width = width;
        out.height = height;
        out.codec = codec;
        const QRegularExpressionMatch km = kbps_re.match(rest);
        if (km.hasMatch()) out.kbps = km.captured(1).toInt();
        if (known) return out;
        if (!fps_fallback.ok) fps_fallback = out;
    }
    return fps_fallback;
}

// 静音前音量下限：进入静音时音量低于此值则记录此值——
// 退出静音后保证可听（不记录 0/微小的 slider 残值）。
constexpr double kMinUnmuteVolume = 0.05;

/// 空状态卡里显示的源名：本地取文件名、URL/协议路径原样（QML 侧 elideMiddle）。
QString sourceLabel(const QString &path) {
    if (path.contains(QStringLiteral("://")))
        return path;
    const QString name = QFileInfo(path).fileName();
    return name.isEmpty() ? path : name;
}

/// 光盘源（镜像/光盘目录/协议 URL）。**预览实例永远不打开这些路径**
/// （见 updatePreviewSource 的注释）：libdvdread <= 7.1.1 的输入后端是进程级
/// 全局函数指针，主实例与预览实例同时持盘会混用 builtin / libdvdcss 后端 →
/// `dvdcss_seek(NULL)` 崩溃。这个判断是"不做缩略图"的**路径侧**依据，必须在
/// 主实例打开之前就成立（mpv 的 `file-format == "disc"` 要等载入后才可用）。
bool isDiscPath(const QString &path) {
    if (path.startsWith(QLatin1String("bd:")) || path.startsWith(QLatin1String("br:")) ||
        path.startsWith(QLatin1String("bluray:")) ||
        path.startsWith(QLatin1String("dvd:")) || path.startsWith(QLatin1String("dvdnav:")) ||
        path.startsWith(QLatin1String("dvda:")))
        return true;
    if (bdisc::isBlurayPath(path))   // 任何 .iso、BDMV 目录 / 含 BDMV 的目录
        return true;
    // DVD 磁盘：`ifo_dvdnav` 认领 VIDEO_TS.IFO、含 VIDEO_TS 的目录（stream_bluray.c
    // 的同款规则看 BDMV）。裸 .vob 不算（ffmpeg 按普通 mpeg 解，不碰 libdvdread）。
    const QFileInfo fi(path);
    if (fi.isFile())
        return path.endsWith(QLatin1String(".ifo"), Qt::CaseInsensitive);
    if (fi.isDir()) {
        return fi.fileName().compare(QLatin1String("VIDEO_TS"), Qt::CaseInsensitive) == 0 ||
               QFileInfo::exists(path + QStringLiteral("/VIDEO_TS.IFO")) ||
               QFileInfo::exists(path + QStringLiteral("/VIDEO_TS/VIDEO_TS.IFO"));
    }
    return false;
}

/// `bd://…` URL 里的设备部分：`bd://<title>/<device>` 与 `bd://mpls/<n>/<device>`
/// 两种形态，设备本身可以带斜杠（ISO 绝对路径）。空 = 没有设备。
QString blurayDeviceFromUrl(const QString &path) {
    const int scheme = path.indexOf(QLatin1String("://"));
    if (scheme < 0)
        return QString();
    QString rest = path.mid(scheme + 3);
    int slash = rest.indexOf(QLatin1Char('/'));
    if (slash < 0)
        return QString();
    const QString first = rest.left(slash);
    rest = rest.mid(slash + 1);
    if (first.compare(QLatin1String("mpls"), Qt::CaseInsensitive) == 0) {
        slash = rest.indexOf(QLatin1Char('/'));
        if (slash < 0)
            return QString();
        rest = rest.mid(slash + 1);
    }
    return rest;
}

/// 光盘路径 → libbluray 设备（= `bd://` 的 device 参数，也是 `bd_open()` 的参数）。
/// 规则与 stream_bluray.c 的 `bdmv_dir_stream_open` 一致：.iso 文件、BDMV 目录、
/// 含 BDMV 的目录、MovieObject.bdmv。空 = 认不出（不猜）。
QString blurayDeviceFor(const QString &path) {
    if (path.contains(QLatin1String("://")))
        return blurayDeviceFromUrl(path);
    const QFileInfo fi(path);
    if (fi.isFile()) {
        return fi.suffix().compare(QLatin1String("iso"), Qt::CaseInsensitive) == 0
                   ? fi.absoluteFilePath() : QString();
    }
    if (!fi.isDir())
        return QString();
    if (fi.fileName().compare(QLatin1String("BDMV"), Qt::CaseInsensitive) == 0)
        return fi.absolutePath();   // <root>/BDMV → <root>
    if (QFileInfo(path + QStringLiteral("/BDMV")).isDir())
        return fi.absoluteFilePath();
    if (QFileInfo::exists(path + QStringLiteral("/MovieObject.bdmv")))
        return fi.absolutePath();
    return QString();
}

bool isSubtitleFile(const QString &p) {
    const QString ext = p.section('.', -1).toLower();
    static const char *subs[] = {"srt", "ass", "ssa", "vtt", "sub", "sbv"};
    for (const char *s : subs)
        if (ext == QLatin1String(s)) return true;
    return false;
}

QString toLocalPath(const QString &s) {
    QUrl u(s);
    return u.isLocalFile() ? u.toLocalFile() : s;   // 网络流原样传 mpv
}

// ── 进度条缩略图尺寸（用户 2026-11-15）─────────────────────────────────
// **组件（面板）固定 192 逻辑 px**，不跟窗口尺寸走。
// 演进：① 最初固定 320；② 改成"窗口逻辑宽 × 0.15，夹 200–480"（用户要求
// "按窗口比例、带最小/最大"）；③ 缩到 2/3（0.10 / 133–320）；④ 取消窗口比例，
// **固定 192**（用户 2026-11-15："统一按目前最大尺寸…先试下 240" → 接着"改 192 看看"）。
// 取消比例的
// 理由：按比例就意味着窗口缩放时要重算宽度 → 预览实例清缓存重渲；固定值也让
// 面板尺寸可预期、日志/测试口径唯一。
//
// ⚠ **逻辑尺寸 vs 物理像素（用户 2026-11-15 明确要求）**：面板/组件的几何一律按
// Qt **逻辑像素**（`PlayerViewModel::kThumbLogicalShortEdge`，单一事实源在头文件），而
// 交给预览实例的**渲染宽 = 逻辑宽 × DPR**（`noteDevicePixelRatio`）。否则 dpr=2 的屏
// 上 192 逻辑宽的 Image 只有 192 px 的纹理 → 被放大 2 倍显示，缩略图发糊。

const char *qualityName(int v) {
    switch (v) {
    case 1:  return QT_TR_NOOP("Low");
    case 2:  return QT_TR_NOOP("Medium");
    case 3:  return QT_TR_NOOP("High");
    case 4:  return QT_TR_NOOP("Ultra");
    default: return QT_TR_NOOP("off");
    }
}

const char *denoiseName(int v) {
    switch (v) {
    case 8:  return QT_TR_NOOP("Low");
    case 9:  return QT_TR_NOOP("Medium");
    case 10: return QT_TR_NOOP("High");
    case 11: return QT_TR_NOOP("Ultra");
    default: return QT_TR_NOOP("off");
    }
}

}  // namespace

PlayerViewModel::PlayerViewModel(QObject *parent) : QObject(parent) {
    // 延迟写入 debounce（500ms）：连点 ± 时合并成一次 set_property。
    // 注意这不是"用 QTimer 解决渲染/事件架构问题"（AGENTS 规则 2 禁止的那类），
    // 而是把用户连点合并成一次写入——mpv 每条 audio-delay 都会让音频重新
    // 对齐（重同步），逐条发会听到连续的"咔哒"。
    delaySendTimer_.setSingleShot(true);
    delaySendTimer_.setInterval(500);
    connect(&delaySendTimer_, &QTimer::timeout, this, [this] { flushDelayWrites(); });
    // 网络源预览的停留门控（见 kNetworkPreviewDwellMs）。
    previewDwellTimer_.setSingleShot(true);
    previewDwellTimer_.setInterval(kNetworkPreviewDwellMs);
    connect(&previewDwellTimer_, &QTimer::timeout, this,
            &PlayerViewModel::onPreviewDwellTimeout);
    // TrueHDR 总开关的**默认值** = env `VSR_UPHDR`（无持久化设置时生效）；
    // loadSettings() 读到设置后以设置为准（benchmark 不读设置 → 保持 env 语义）。
    persistUpHdrEnabled_ = hdr::upconvertOptedIn();

    // 进度条缩略图 = 子进程里的第二个 libmpv（PreviewWorker）。对象随 viewModel
    // 存活，信号直连 QML；**主进程不创建任何预览 mpv 实例**。
    preview_ = new PreviewWorker(this);
    connect(preview_, &PreviewSource::imageChanged, this,
            &PlayerViewModel::previewImageChanged);
    connect(preview_, &PreviewSource::stateChanged, this,
            &PlayerViewModel::previewStateChanged);
    // 悬停发生在"预览实例还没就绪"时（网络流刚打开、yt-dlp 还在解析、子进程还在
    // 启动）→ 那条请求被搁置；就绪后补发一次。（失败请求不会进这里：失败重试由
    // 悬停驱动，见 PreviewThumbnailer::kReloadCooldownMs —— 它是子进程里那份实现
    // 的策略。）
    connect(preview_, &PreviewSource::stateChanged, this,
            &PlayerViewModel::maybeReplayDeferredPreview);
}

// ── attach: register mpv property observers ────────────────────────────
//
// 线程模型（关键，防 untimed 死锁）：
//  主线程 = 渲染线程（mpv_render_context_render 只在主线程调用）；
//  vo_thread 的 flip_page 持 render ctx lock 等 render 消费（200ms
//  超时，有界）。若主线程同步调用 client API（mpv_get_property 等），
//  会持 client lock 等 core lock；播放循环（持 core lock）经
//  vo_thread flip_page 等主线程渲染 → core lock 互等 → 渲染循环
//  停摆、播放停滞（untimed 实测卡死）。
//  因此：**属性读取全部在事件线程执行**（阻塞无碍），值随
//  QMetaObject::invokeMethod 的 lambda 参数传给主线程——主线程状态
//  更新方法绝不调用 mpv 任何 API。

void PlayerViewModel::attach(MpvController *mpv) {
    mpv_ = mpv;
    // OSD 拉取推送（事件线程 idle 回调，~100ms）——注册须在 startEvents 前。
    // benchmark 与正常播放共用同一机制（osdVisible 控制）；主线程调 mpv
    // API 更新 osd-msg1 会与 untimed 渲染死锁（实测卡死），故推送在事件线程。
    mpv->setIdlePollCallback([this] { osdPoll(); networkAutoPoll(); });
    // Per-file vf chain (Dolby Vision). Registered before startEvents so the
    // event thread never sees a half-configured callback.
    mpv->setPreloadChainCallback([this] { return vfChainForPreloadedFile(); });
    auto post = [this](auto fn) {
        QMetaObject::invokeMethod(this, fn, Qt::QueuedConnection);
    };

    mpv_->observeProperty("pause", MPV_FORMAT_FLAG, [this, post] {
        bool p = mpv_->propertyFlag("pause");
        int64_t drops = mpv_->propertyInt64("frame-drop-count");  // 事件线程读
        post([this, p, drops] {
            // 启动 idle（列表已排队、媒体未载入）时 mpv 的 pause 初值为
            // false——没有活动文件就不算"播放中"，否则 UI 按钮显示成暂停
            // 图标。有文件时语义不变（playing = !pause）。
            updatePlaying(!p && fileLoaded_);
            if (p != pausePrev_) {
                pausePrev_ = p;
                resetSegmentCounters(drops);   // pause 值翻转 → 段重置
            }
        });
    });

    mpv_->observeProperty("time-pos", MPV_FORMAT_DOUBLE, [this, post] {
        double t = mpv_->propertyDouble("time-pos");
        double d = mpv_->propertyDouble("duration");
        post([this, t, d] {
            updateTime(t < 0 ? 0 : (int64_t)(t * 1000),
                       d < 0 ? 0 : (int64_t)(d * 1000));
        });
    });

    // volume：**UI 直接 observe mpv 的值**（唯一写入者）。
    // 用户操作只下发命令（见 setVolume），不预写 volume_——"乐观更新 + 异步
    // 回写"会让两个来源抢同一个变量：按住方向键时回写落后于用户操作，OSD
    // 百分比就会往回跳（2026-11-24 实测 5 秒内 31 次倒退）。
    mpv_->observeProperty("volume", MPV_FORMAT_DOUBLE, [this, post] {
        const double v = mpv_->propertyDouble("volume") / 100.0;
        post([this, v] { applyObservedVolume(v); });
    });

    // 无 mute 状态位：volume 观察回写即推导静音（volume==0）——
    // mpv `mute` 属性不再使用，toggleMute 走音量 0/恢复。

    mpv_->observeProperty("speed", MPV_FORMAT_DOUBLE, [this, post] {
        double s = mpv_->propertyDouble("speed");
        post([this, s] { updateSpeed(s); });
    });

    // hwdec-active 在 mpv 0.41 已移除（读不到 → UI 永远显示"软解"），
    // 用 hwdec-current 替代（与 main.cpp benchmark OSD 同口径）。
    //
    // ⚠ `hwdec-current` 在**解码器还没建立**时是 M_PROPERTY_UNAVAILABLE，不是
    // "no"（mpv player/command.c: mp_property_hwdec_current → 没有 track->dec
    // 直接返回 UNAVAILABLE）。这里必须把"读不到"与"读到 no"分开：
    //   - 读不到 → 保持上一次状态、不重算可用性（解码器还没起来）；
    //   - 读到 no → mpv 真的在用软解（文件只能软解 / 损坏文件被
    //     hwdec-software-fallback 回退）。
    // 旧实现把两者混为一谈，于是**每个文件起播那一刻**都会误报
    // "decode toggle disabled: this file is software-only" 并把 UI 的软/硬
    // 切换按钮禁用一瞬（实测本地 h264 在 809ms、网络条目在 2.5s 各误报一次，
    // 而 mpv 同一时刻的日志是 "Using hardware decoding (nvdec)."）。
    mpv_->observeProperty("hwdec-current", MPV_FORMAT_STRING, [this, post] {
        std::string s;
        const bool known = mpv_->propertyStringIfAvailable("hwdec-current", s);
        post([this, s, known] {
            if (!known) {
                hwdecKnown_ = false;      // 解码器未建立 → 状态"未知"，不做判定
                return;
            }
            const bool firstReading = !hwdecKnown_;
            hwdecKnown_ = true;
            updateHwDecoding(!s.empty() && s != "no", /*announce=*/!firstReading);
            refreshHwDecodeAvailability();
            if (hwdecName_ != QString::fromStdString(s)) {
                hwdecName_ = QString::fromStdString(s);
                emit osdDataChanged();
            }
        });
    });

    // path 仅记录最后播放路径（idle 重播用），不做状态判定——曲目
    // 切换时 mpv 会临时清空 filename（loadfile.c start_play →
    // filename=NULL，path 属性不可用），据此判定停止会误触发。
    mpv_->observeProperty("path", MPV_FORMAT_STRING, [this, post] {
        std::string p = mpv_->propertyString("path");
        post([this, p] {
            // 网络源判定（右键菜单"网络流"的显示条件）：路径带 "://"
            {
                const QString qp = QString::fromStdString(p);
                const bool net = qp.contains(QStringLiteral("://"));
                if (networkSource_ != net) { networkSource_ = net; emit networkSourceChanged(); }
            }
            // ⚠ 这个 lambda 在 GUI 线程执行，**绝不能**再同步调 mpv API：
            // 软解 + vo=libmpv 时 DR 帧分配靠 GUI 线程在
            // mpv_render_context_update() 里服务（vo_libmpv.c），GUI 线程
            // 一旦阻塞在 mpv_get_property（等 core 的 dispatch 锁），解码
            // 线程拿不到 DR 帧 → core 卡在 send_packet → 双向死锁。
            // 实测：v0.4.3 的 refreshCanDeleteCurrentFile() 在这里重读 path，
            // 软解启动 1080p h264/hevc 必挂（窗口无响应、只能杀进程）。
            // path 观察值 p 已经够用，直接传下去。
            const QString path = QString::fromStdString(p);
            if (!path.isEmpty()) {
                const bool sourceChanged = path != lastPath_;
                lastPath_ = path;
                // 换源/换盘：上一张盘的 playlist 号作废（同一张盘内的 playlist
                // 变化由 `bd-playlist:` 行更新）。**必须在这里收口**——换盘的三条
                // 路（打开/列表点击/`playlist-next|prev` + 自动进阶）不都经过
                // openFiles()，漏一条就会拿上一张盘的号去开新盘（实测：
                // `bd://mpls/5//<新盘>` → "Couldn't start playlist '00005'"）。
                if (sourceChanged)
                    forgetDiscPlaylist();
            }
            refreshCanDeleteCurrentFile(path);   // 换文件 → "能否删除"跟着变
        });
    });

    // idle-active（stop_play == PT_STOP）才是"真正停止"的信号：
    // 停止命令 / 播完且无后续条目时置真；曲目切换期间保持假。
    mpv_->observeProperty("idle-active", MPV_FORMAT_FLAG, [this, post] {
        bool idle = mpv_->propertyFlag("idle-active");
        int64_t drops = mpv_->propertyInt64("frame-drop-count");
        post([this, idle, drops] {
            setFileLoaded(!idle);
            if (idle) {
                // 无活动文件：回到 idle 引导（failed 保留，等用户重试/打开别的）
                if (mediaPhase_ == 2)
                    setMediaPhase(0);
                updatePlaying(false);
                resetSegmentCounters(drops);   // 停止/播完 → 段重置
                updatePreviewSource();
            }
        });
    });

    // 章节（mpv chapter-list 镜象）：预览面板显示"时间 · 章节名"用；
    // 同时给 M 键（下一章）之外的功能留数据源。节点在事件线程读。
    mpv_->observeProperty("chapter-list", MPV_FORMAT_NODE, [this, post] {
        QVariantList list;
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "chapter-list", MPV_FORMAT_NODE,
                             &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY) {
                for (int i = 0; i < node.u.list->num; i++) {
                    mpv_node *entry = &node.u.list->values[i];
                    if (entry->format != MPV_FORMAT_NODE_MAP)
                        continue;
                    QVariantMap m;
                    for (int j = 0; j < entry->u.list->num; j++) {
                        const char *k = entry->u.list->keys[j];
                        mpv_node *v = &entry->u.list->values[j];
                        if (!strcmp(k, "title") && v->format == MPV_FORMAT_STRING)
                            m.insert(QStringLiteral("title"), QString::fromUtf8(v->u.string));
                        else if (!strcmp(k, "time") && v->format == MPV_FORMAT_DOUBLE)
                            m.insert(QStringLiteral("time"), v->u.double_);
                    }
                    list.append(m);
                }
            }
            mpv_free_node_contents(&node);
        }
        post([this, list] {
            chapters_ = list;
            emit chaptersChanged();
        });
    });

    // stream-open-filename：yt-dlp 解析后 mpv 真正打开的流（YouTube 是 edl://，
    // 直链则与 path 相同）。预览实例据此决定"自己跑一次 yt-dlp"还是直接开直链。
    mpv_->observeProperty("stream-open-filename", MPV_FORMAT_STRING, [this, post] {
        QString f = QString::fromStdString(mpv_->propertyString("stream-open-filename"));
        // ytdl_hook 会按站点设**文件级**的 user-agent / http-header-fields；
        // 预览实例要用同一份头，否则 bilibili 这类 CDN 直接 403
        //（2026-11-15 实测：`curl: HTTP error 403` + `timeline: failed to load
        //  segment`，缩略图恒失败）。
        QString ua = QString::fromStdString(mpv_->propertyString("user-agent"));
        QString hdr = QString::fromStdString(mpv_->propertyString("http-header-fields"));
        post([this, f, ua, hdr] {
            const bool headersChanged = previewUserAgent_ != ua || previewHeaders_ != hdr;
            previewUserAgent_ = ua;
            previewHeaders_ = hdr;
            if (openFilename_ == f && !headersChanged) return;
            openFilename_ = f;
            updatePreviewSource();
        });
    });

    mpv_->observeProperty("filename", MPV_FORMAT_STRING, [this, post] {
        QString f = QString::fromStdString(mpv_->propertyString("filename"));
        post([this, f] { updateVideoInfo(f); });
    });

    mpv_->observeProperty("playlist", MPV_FORMAT_NODE, [this, post] {
        QStringList files;
        QStringList titles;
        QVector<qint64> ids;
        int cur = -1;
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "playlist", MPV_FORMAT_NODE,
                             &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY) {
                for (int i = 0; i < node.u.list->num; i++) {
                    mpv_node *entry = &node.u.list->values[i];
                    if (entry->format != MPV_FORMAT_NODE_MAP)
                        continue;
                    QString fn, ti;
                    int64_t eid = 0;
                    for (int j = 0; j < entry->u.list->num; j++) {
                        const char *k = entry->u.list->keys[j];
                        mpv_node *v = &entry->u.list->values[j];
                        if (!strcmp(k, "filename") && v->format == MPV_FORMAT_STRING)
                            fn = v->u.string;
                        else if (!strcmp(k, "title") && v->format == MPV_FORMAT_STRING)
                            ti = v->u.string;
                        else if (!strcmp(k, "id") && v->format == MPV_FORMAT_INT64)
                            eid = v->u.int64;
                        else if (!strcmp(k, "current") && v->format == MPV_FORMAT_FLAG
                                 && v->u.flag)
                            cur = i;
                    }
                    ids.append(eid);
                    files.append(fn);
                    titles.append(ti);
                }
            }
            mpv_free_node_contents(&node);
        }
        // 全量快照 → PlaylistModel 前缀 diff 增量生效（切歌只刷
        // current 行高亮，不重建列表——QStringList 属性全量 reset
        // 是大列表卡顿主因）
        post([this, files, titles, ids, cur] {
            // 缓存的 current 索引（= mpv playlist-pos，-1 = 无当前条目）。
            // "移除当前条目"用它，避免在 GUI 线程同步读 playlist-pos
            //（同 path 观察器注释：同步 mpv API 会和 DR 帧分配互锁）。
            playlistPos_ = cur;
            // 列表**变空**（移除最后一个条目 / 清空播放列表）→ 忘掉重播目标：
            // 否则 play() 的 !fileLoaded_ 分支会走 resumeLastPath()，把刚被
            // 移除的文件 append-play **重新加回列表**（用户实测："删了当前
            // 文件，画面只是停住，再点播放又回来了"）。
            // ⚠ 只在**非空 → 空**的这次跃迁上清（2026-10-26 修）：
            // 启动 idle 时（restorePlaylistIdle 已经把 lastPath_/idlePlayIndex_
            // 设好）playlist 观察器会先投递一次**初始空快照**，无条件清空会把
            // 刚设好的重播目标抹掉 → "重启后点播放无反应"，且取决于事件与
            // 启动代码的先后，表现为**概率性**（用户实测）。
            const bool hadEntries = playlistCount_ > 0;
            playlistCount_ = files.size();
            if (files.isEmpty() && hadEntries) {
                lastPath_.clear();
                idlePlayIndex_ = -1;
                if (!videoInfo_.isEmpty()) {   // 标题别停在已移除的文件上
                    videoInfo_.clear();
                    emit videoInfoChanged();
                }
                emit playlistEmptied();        // → Video 置黑（见 setBlank）
            }
            // 启动 idle：列表只有排队条目、mpv 无 current（cur<0）→ 用记录的
            // 目标索引高亮"按播放将载入的那一条"（否则列表看起来没有选中项）。
            // 真正载入后 mpv 报 cur>=0，自然回到 mpv 的事实源。
            int shown = cur;
            if (shown < 0 && idlePlayIndex_ >= 0 && idlePlayIndex_ < files.size())
                shown = idlePlayIndex_;
            // entry id → 路径（end-file 只给 id；文案要判断"是不是目录"）
            entryPathById_.clear();
            for (int i = 0; i < ids.size() && i < files.size(); i++)
                entryPathById_.insert(ids[i], files[i]);
            // 失败标记按路径保存；列表里已消失的路径一并丢弃（不残留）
            for (auto it = entryErrors_.begin(); it != entryErrors_.end(); ) {
                if (!files.contains(it.key())) it = entryErrors_.erase(it);
                else ++it;
            }
            QVector<int> errs(files.size(), 0);
            for (int i = 0; i < files.size(); i++)
                errs[i] = entryErrors_.value(files[i], 0);
            playlistModel_.setSnapshot(files, shown, titles, errs);
            // 持久化上次播放列表：写**m3u8 快照**（带 #EXTINF 标题），恢复时
            // 交给 mpv 的 `loadlist` —— 条目名由 demux_playlist 解析出来，
            // 客户端不再自己维护"路径→名字"表（蓝光 title 因此天然保留）。
            writePlaylistSnapshot(files, titles, shown);
        });
    });

    mpv_->observeProperty("loop-file", MPV_FORMAT_STRING, [this] {
        updateLoopModeFromEventThread();
    });
    mpv_->observeProperty("loop-playlist", MPV_FORMAT_STRING, [this] {
        updateLoopModeFromEventThread();
    });

    // ── OSD 数据源观察器（全部事件线程读，post 主线程）─────────────
    // postData 与上方 post 并存：post 更新播放状态，postData 更新 OSD
    // 数据源属性（osdDataChanged 信号）。mpv 属性用 MPV_FORMAT_NODE 时
    // 直接 mpv_get_property 获取（参照 playlist 观察器）。
    auto postData = [this](auto fn) {
        QMetaObject::invokeMethod(this, fn, Qt::QueuedConnection);
    };

    // 实际解码器（软解：libdav1d/h264/hevc 等；硬解：codec 名如 av1，
    // 与 hwdec-current 组合即完整解码器信息）
    mpv_->observeProperty("current-tracks/video/decoder", MPV_FORMAT_STRING,
                          [this, postData] {
        std::string d = mpv_->propertyString("current-tracks/video/decoder");
        postData([this, d] {
            if (decoderName_ != QString::fromStdString(d)) {
                decoderName_ = QString::fromStdString(d);
                refreshHwDecodeAvailability();
                emit osdDataChanged();
            }
        });
    });

    mpv_->observeProperty("video-params", MPV_FORMAT_NODE, [this, postData] {
        // 解码尺寸（VSR 前）与像素格式/色深
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "video-params", MPV_FORMAT_NODE,
                             &node) >= 0) {
            int w = 0, h = 0, bd = 0;
            std::string pix, hwPix, gamma;
            // HDR10 静态元数据（合成器做 tone mapping 时假设的"内容峰值"依据，
            // 见 hdr::ContentMeta / WaylandColorFeedback.h）：min/max-luma 是
            // ST 2086 mastering 范围，max-cll/max-fall 是 CTA-861 内容光级。
            double minLuma = 0, maxLuma = 0, maxCll = 0, maxFall = 0;
            auto num = [](const mpv_node *v, double *out) {
                if (v->format == MPV_FORMAT_DOUBLE) { *out = v->u.double_; return true; }
                if (v->format == MPV_FORMAT_INT64)  { *out = double(v->u.int64); return true; }
                return false;
            };
            if (node.format == MPV_FORMAT_NODE_MAP) {
                for (int j = 0; j < node.u.list->num; j++) {
                    const char *k = node.u.list->keys[j];
                    mpv_node *v = &node.u.list->values[j];
                    if (!strcmp(k, "w") && v->format == MPV_FORMAT_INT64)
                        w = (int)v->u.int64;
                    else if (!strcmp(k, "h") && v->format == MPV_FORMAT_INT64)
                        h = (int)v->u.int64;
                    else if (!strcmp(k, "pixelformat") &&
                             v->format == MPV_FORMAT_STRING)
                        pix = v->u.string;
                    else if (!strcmp(k, "hw-pixelformat") &&
                             v->format == MPV_FORMAT_STRING)
                        hwPix = v->u.string;
                    else if (!strcmp(k, "gamma") &&
                             v->format == MPV_FORMAT_STRING)
                        gamma = v->u.string;
                    else if (!strcmp(k, "min-luma"))   num(v, &minLuma);
                    else if (!strcmp(k, "max-luma"))   num(v, &maxLuma);
                    else if (!strcmp(k, "max-cll"))    num(v, &maxCll);
                    else if (!strcmp(k, "max-fall"))   num(v, &maxFall);
                }
                // 色深：hw-pixelformat 优先（硬解时 pixelformat 是
                // cuda/nv12 包装名），fallback pixelformat。解析 'p' 后
                // 跟的数字（"p10"/"p12"…），注意 NV12 10bit 是 "p010"
                //（无 "p10" 子串，子串匹配会漏）。无 'p' 数字即 8bit。
                const std::string &fmt = hwPix.empty() ? pix : hwPix;
                for (size_t i = 0; i + 1 < fmt.size() && bd == 0; i++) {
                    if (fmt[i] != 'p') continue;
                    int d = 0;
                    size_t j = i + 1;
                    while (j < fmt.size() && fmt[j] >= '0' && fmt[j] <= '9') {
                        d = d * 10 + (fmt[j] - '0');
                        j++;
                    }
                    if (j > i + 1 && d >= 8 && d <= 16) bd = d;
                }
                if (bd == 0 && !fmt.empty()) bd = 8;   // 无后缀：8bit
            }
            mpv_free_node_contents(&node);
            // 内容侧 HDR 判据：gamma = pq / hlg（HDR10/HLG 源）。BT.2020 容器 +
            // sig-peak>1 也可作弱信号，但常见 HDR 源都会带 pq/hlg → 只用它。
            const bool hdr = (gamma == "pq" || gamma == "hlg");
            HdrMeta meta;
            meta.valid = hdr && maxLuma > minLuma && maxLuma > 0;
            meta.minMastering = minLuma;
            meta.maxMastering = maxLuma;
            meta.maxCll = maxCll;
            meta.maxFall = maxFall;
            postData([this, w, h, pix, hwPix, bd, hdr, gamma, meta] {
                if (videoWidth_ != w || videoHeight_ != h) {
                    videoWidth_.store(w); videoHeight_.store(h);
                    emit osdDataChanged();
                    guessSourceFormat(w, h);
                    updatePreviewSource();   // 知道有视频轨才允许预览
                    applyEyeCrop();           // crop rectangle depends on W/H
                    applyAspect();
                }
                if (decoderPixelFormat_ != QString::fromStdString(pix)) {
                    decoderPixelFormat_ = QString::fromStdString(pix);
                    emit osdDataChanged();
                }
                if (hwPixelFormat_ != QString::fromStdString(hwPix)) {
                    hwPixelFormat_ = QString::fromStdString(hwPix);
                    emit osdDataChanged();
                }
                if (videoBitDepth_.load() != bd) {
                    videoBitDepth_.store(bd);
                    emit osdDataChanged();
                }
                if (videoHdr_ != hdr) {
                    videoHdr_ = hdr;
                    MLOG_INFO("video-params: hdr=%d（gamma=%s）", int(hdr), gamma.c_str());
                    emit videoHdrChanged();
                    updatePreviewSource();   // HDR → 预览要插 tonemap 链
                }
                if (hdrMeta_.valid != meta.valid ||
                    hdrMeta_.minMastering != meta.minMastering ||
                    hdrMeta_.maxMastering != meta.maxMastering ||
                    hdrMeta_.maxCll != meta.maxCll ||
                    hdrMeta_.maxFall != meta.maxFall) {
                    hdrMeta_ = meta;
                    MLOG_INFO("video-params: HDR10 metadata mastering %.4f-%.0f nit, "
                              "max_cll=%.0f, max_fall=%.0f (%s)",
                              meta.minMastering, meta.maxMastering, meta.maxCll,
                              meta.maxFall,
                              meta.valid ? "valid" : "absent -> compositor assumes 10000 nit");
                    emit videoHdrMetaChanged();
                }
            });
        }
    });

    // video-format = current-tracks/video/codec（解码 codec 名，如
    // av1/hevc/h264）。不用 current-demuxer/codec——demuxer 属性只有
    // 容器格式名（mkv 等），/codec 子属性不存在，恒返回不可用。
    mpv_->observeProperty("video-format", MPV_FORMAT_STRING, [this, postData] {
        std::string c = mpv_->propertyString("video-format");
        postData([this, c] {
            if (videoCodec_ != QString::fromStdString(c)) {
                videoCodec_ = QString::fromStdString(c);
                emit osdDataChanged();
            }
        });
    });

    mpv_->observeProperty("container-fps", MPV_FORMAT_DOUBLE, [this, postData] {
        double f = mpv_->propertyDouble("container-fps");
        postData([this, f] { if (videoFps_.load() != f) { videoFps_.store(f); emit osdDataChanged(); } });
    });

    mpv_->observeProperty("estimated-frame-count", MPV_FORMAT_INT64, [this, postData] {
        int64_t n = mpv_->propertyInt64("estimated-frame-count");
        postData([this, n] { if (decodedFrames_.load() != n) { decodedFrames_.store(n); emit osdDataChanged(); } });
    });

    mpv_->observeProperty("video-out-params", MPV_FORMAT_NODE, [this, postData] {
        // video-out-params/w×h = filter 链输出帧像素尺寸（VSR 后；VSR off = 源尺寸）
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "video-out-params", MPV_FORMAT_NODE,
                             &node) >= 0) {
            int w = 0, h = 0;
            if (node.format == MPV_FORMAT_NODE_MAP) {
                for (int j = 0; j < node.u.list->num; j++) {
                    const char *k = node.u.list->keys[j];
                    mpv_node *v = &node.u.list->values[j];
                    if (!strcmp(k, "w") && v->format == MPV_FORMAT_INT64)
                        w = (int)v->u.int64;
                    else if (!strcmp(k, "h") && v->format == MPV_FORMAT_INT64)
                        h = (int)v->u.int64;
                }
            }
            mpv_free_node_contents(&node);
            postData([this, w, h] {
                if (renderWidth_ != w || renderHeight_ != h) {
                    renderWidth_.store(w); renderHeight_.store(h);
                    emit osdDataChanged();
                }
            });
        }
    });

    mpv_->observeProperty("osd-dimensions", MPV_FORMAT_NODE, [this, postData] {
        // 视频视口物理尺寸 = (w-ml-mr)×(h-mt-mb)（扣除 letterbox 边距）
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "osd-dimensions", MPV_FORMAT_NODE,
                             &node) >= 0) {
            int w = 0, h = 0, ml = 0, mr = 0, mt = 0, mb = 0;
            if (node.format == MPV_FORMAT_NODE_MAP) {
                for (int j = 0; j < node.u.list->num; j++) {
                    const char *k = node.u.list->keys[j];
                    mpv_node *v = &node.u.list->values[j];
                    if (v->format != MPV_FORMAT_INT64) continue;
                    int val = (int)v->u.int64;
                    if (!strcmp(k, "w")) w = val;
                    else if (!strcmp(k, "h")) h = val;
                    else if (!strcmp(k, "ml")) ml = val;
                    else if (!strcmp(k, "mr")) mr = val;
                    else if (!strcmp(k, "mt")) mt = val;
                    else if (!strcmp(k, "mb")) mb = val;
                }
            }
            mpv_free_node_contents(&node);
            int vw = w - ml - mr, vh = h - mt - mb;
            // 盘菜单的点击坐标要用这块矩形换算：mpv 的 `discnav` 只认**画面**
            // 归一化坐标（不含 letterbox 黑边），而 QML 传来的是**窗口**归一化
            // 坐标（黑边在画面里，是 mpv 自己画的）。4:3 盘在 16:9 窗口里左右
            // 各 320px 黑边，直接用窗口坐标会偏最多 1/8 屏宽（实测 SHD-10 时代的
            // DVD：osd-dimensions ml=mr=320 / 2560）。
            osdPicX_.store(ml); osdPicY_.store(mt);
            osdPicW_.store(vw); osdPicH_.store(vh);
            osdFullW_.store(w); osdFullH_.store(h);
            postData([this, vw, vh] {
                if (viewportWidth_ != vw || viewportHeight_ != vh) {
                    viewportWidth_.store(vw); viewportHeight_.store(vh);
                    emit osdDataChanged();
                }
            });
        }
    });

    mpv_->observeProperty("frame-drop-count", MPV_FORMAT_INT64, [this, postData] {
        int64_t n = mpv_->propertyInt64("frame-drop-count");
        droppedCache_.store(n);                  // 总是缓存最新值（OSD 重开时 catch-up）
        if (!osdVisible_.load()) return;         // 节流：不可见不 post
        postData([this, n] {
            if (droppedCache_.load() != n) return;  // 值已变则丢弃（防乱序）
            emit osdDataChanged();
        });
    });

    mpv_->observeProperty("audio-params/samplerate", MPV_FORMAT_INT64, [this, postData] {
        int sr = (int)mpv_->propertyInt64("audio-params/samplerate");
        postData([this, sr] { if (audioSampleRate_.load() != sr) { audioSampleRate_.store(sr); emit osdDataChanged(); } });
    });
    mpv_->observeProperty("audio-params/channel-count", MPV_FORMAT_INT64, [this, postData] {
        int ch = (int)mpv_->propertyInt64("audio-params/channel-count");
        postData([this, ch] { if (audioChannels_.load() != ch) { audioChannels_.store(ch); emit osdDataChanged(); } });
    });

    mpv_->observeProperty("seeking", MPV_FORMAT_FLAG, [this, postData] {
        bool seeking = mpv_->propertyFlag("seeking");
        // 注意：连续快进/快退的门控**不在这里**做。libmpv 的属性观察对值去重
        // （连续 seek 时 true/false 互相抵消，最后一条完成通知可能不送达），
        // 完成信号用 MPV_EVENT_PLAYBACK_RESTART（见 notePlaybackRestart）。
        int64_t drops = mpv_->propertyInt64("frame-drop-count");
        postData([this, seeking, drops] {
            seekingNow_ = seeking;
            if (seeking) resetNetworkAutoMeasure();
            if (!seeking && seekingPrev_)   // true→false：seek 完成
                resetSegmentCounters(drops);
            seekingPrev_ = seeking;
        });
    });

    // ── 轨道列表（音轨/字幕轨/视频轨，TracksPopup 数据源）────────
    // 与 playlist 观察器同构：事件线程解析 mpv_node → QVariantList →
    // Queued 转发主线程。变化低频（加载/切换），延迟可接受。
    mpv_->observeProperty("track-list", MPV_FORMAT_NODE, [this, post] {
        QVariantList tracks;
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "track-list", MPV_FORMAT_NODE,
                             &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY) {
                for (int i = 0; i < node.u.list->num; i++) {
                    mpv_node *e = &node.u.list->values[i];
                    if (e->format != MPV_FORMAT_NODE_MAP) continue;
                    QVariantMap t;
                    t["type"] = QStringLiteral("video");
                    t["id"] = qlonglong(0);
                    t["lang"] = QString();
                    t["title"] = QString();
                    t["selected"] = false;
                    t["external"] = false;
                    t["filename"] = QString();
                    t["codec"] = QString();
                    for (int j = 0; j < e->u.list->num; j++) {
                        const char *k = e->u.list->keys[j];
                        mpv_node *v = &e->u.list->values[j];
                        if (!strcmp(k, "type") && v->format == MPV_FORMAT_STRING)
                            t["type"] = QString::fromUtf8(v->u.string);
                        else if (!strcmp(k, "id") && v->format == MPV_FORMAT_INT64)
                            t["id"] = qlonglong(v->u.int64);
                        else if (!strcmp(k, "lang") && v->format == MPV_FORMAT_STRING)
                            t["lang"] = QString::fromUtf8(v->u.string);
                        else if (!strcmp(k, "title") && v->format == MPV_FORMAT_STRING)
                            t["title"] = QString::fromUtf8(v->u.string);
                        else if (!strcmp(k, "selected") && v->format == MPV_FORMAT_FLAG)
                            t["selected"] = v->u.flag != 0;   // bool 而非 int（QML 严格相等陷阱）
                        else if (!strcmp(k, "external") && v->format == MPV_FORMAT_FLAG)
                            t["external"] = v->u.flag != 0;
                        else if (!strcmp(k, "external-filename") && v->format == MPV_FORMAT_STRING)
                            t["filename"] = QString::fromUtf8(v->u.string);   // 外部轨完整路径（mpv 字段名）
                        else if (!strcmp(k, "codec") && v->format == MPV_FORMAT_STRING)
                            t["codec"] = QString::fromUtf8(v->u.string);       // 右键菜单轨道行显示"语言 · 编码" 
                    }
                    tracks.append(t);
                }
            }
            mpv_free_node_contents(&node);
        }
        if (trackList_ != tracks) {
            const QVariantList before = trackList_;
            trackList_ = tracks;
            post([this, before] {
                if (trackList_ != before) emit trackListChanged();
            });
            // 进菜单那一刻 mpv 还没把菜单 SPU 放进轨道列表，等它出现再选一次。
            selectMenuSpuIfNeeded();
        }
    });

    // 字幕可见性 / 延迟（初始值随 observe 立即送达；setter 全异步，
    // 主线程零 mpv 读——遵循 attach 线程模型注释）
    mpv_->observeProperty("sub-visibility", MPV_FORMAT_FLAG, [this, post] {
        bool v = mpv_->propertyFlag("sub-visibility");
        post([this, v] { if (subVisible_ != v) { subVisible_ = v; emit subVisibleChanged(); } });
    });
    mpv_->observeProperty("sub-delay", MPV_FORMAT_DOUBLE, [this, post] {
        double d = mpv_->propertyDouble("sub-delay");
        post([this, d] { if (subDelay_ != d) { subDelay_ = d; emit subDelayChanged(); } });
    });
    mpv_->observeProperty("audio-delay", MPV_FORMAT_DOUBLE, [this, post] {
        double d = mpv_->propertyDouble("audio-delay");
        post([this, d] { if (audioDelay_ != d) { audioDelay_ = d; emit audioDelayChanged(); } });
    });

    // ── Disc content detection (Blu-ray ISO / BDMV / bd:// entry / DVD) ──────
    // Only mpv's file-format == "disc": it is the one test that holds both for an ISO
    // opened natively by upstream (path is a plain filename) and for a bd://mpls entry
    // (path carries a scheme). Usage: see the discSource Q_PROPERTY comment (the menu
    // must not treat a disc's titles as streams).
    mpv_->observeProperty("file-format", MPV_FORMAT_STRING, [this, post] {
        const std::string f = mpv_->propertyString("file-format");
        post([this, f] {
            const bool disc = f == "disc";
            if (discSource_ != disc) { discSource_ = disc; emit discSourceChanged(); }
        });
    });

    // A disc menu is on screen: only then do we forward arrows/Enter/mouse to `discnav`
    // (mpv enables its own `{discnav}` input section on the same signal, see input.conf).
    // The property is unavailable for non-disc sources, so propertyFlag reads false and
    // no extra discSource check is needed.
    mpv_->observeProperty("disc-menu-active", MPV_FORMAT_FLAG, [this, post] {
        const bool v = mpv_->propertyFlag("disc-menu-active");
        discMenuActiveEvent_ = v;   // 事件线程副本：GUI 侧的 discMenuActive_ 是异步投递的
        // DVD 菜单的按钮高亮是**一条 SPU 字幕轨**（蓝光是 mpv 自己画的 OSD，不受影响）。
        // 我们的字幕自动选择对没有语言标签的轨会显式写 `sid=no`，而 mpv 收到显式的
        // `sid=no` 之后就不会再自动选中菜单高亮 → 菜单页没有任何按钮可见/没有选中反馈。
        // 菜单期间临时放开 `sid=auto`，离开菜单恢复原来的值。
        // 只在"当前没选字幕"时动，用户自己选过的字幕轨不去覆盖。
        selectMenuSpuIfNeeded();
        if (!v && discMenuSub_) {
            discMenuSub_ = false;
            mpv_->setPropertyStringAsync(
                "sid", discMenuSidBefore_.empty() ? "no" : discMenuSidBefore_);
            MLOG_INFO("disc: menu left — restoring sid %s",
                      discMenuSidBefore_.empty() ? "no" : discMenuSidBefore_.c_str());
        }
        post([this, v] {
            if (discMenuActive_ != v) {
                discMenuActive_ = v;
                emit discMenuActiveChanged();
                // 菜单期间不喂缩略图（播的是菜单 playlist，见 updatePreviewSource）；
                // 进/出菜单都重新评估一次。
                updatePreviewSource();
            }
        });
    });

    // ── 网络流（ytdl_hook 把每个可选格式做成一个 edition）─────────────
    // edition-list = [{id,title}]，本地视频通常是 1 条（等于没有可选流）；
    // current-edition 是**实际生效**的 id（mpv 的 `edition` 选项可能是 auto）。
    mpv_->observeProperty("edition-list", MPV_FORMAT_NODE, [this, post] {
        QVariantList list;
        mpv_node node;
        if (mpv_get_property(mpv_->handle(), "edition-list", MPV_FORMAT_NODE, &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY) {
                for (int i = 0; i < node.u.list->num; i++) {
                    mpv_node *e = &node.u.list->values[i];
                    if (e->format != MPV_FORMAT_NODE_MAP) continue;
                    QVariantMap m;
                    m["id"] = qlonglong(i);
                    m["title"] = QString();
                    for (int j = 0; j < e->u.list->num; j++) {
                        const char *k = e->u.list->keys[j];
                        mpv_node *v = &e->u.list->values[j];
                        if (!strcmp(k, "id") && v->format == MPV_FORMAT_INT64)
                            m["id"] = qlonglong(v->u.int64);
                        else if (!strcmp(k, "title") && v->format == MPV_FORMAT_STRING)
                            m["title"] = QString::fromUtf8(v->u.string);
                    }
                    list.append(m);
                }
            }
            mpv_free_node_contents(&node);
        }
        post([this, list] {
            if (editions_ == list)
                return;
            editions_ = list;
            emit editionsChanged();
            // DVD 的预览源是 `dvd://<title>/<device>`（见 dvdPreviewSource），
            // title 列表到位之前不能预览；列表到达时要把缩略图源重算一次，
            // 否则那次悬停会一直停在"没有源"（2026-11-30 实测）。
            updatePreviewSource();
        });
    });
    mpv_->observeProperty("current-edition", MPV_FORMAT_INT64, [this, post] {
        // propertyInt64() 读不到时返回 0（会把"没有 edition"误报成 0）——
        // 这里要区分"不可用"，否则勾选会落在第一个流上。
        int64_t v = 0;
        const bool ok = mpv_get_property(mpv_->handle(), "current-edition",
                                         MPV_FORMAT_INT64, &v) >= 0;
        post([this, ok, v] {
            const int e = ok ? int(v) : -1;
            if (currentEdition_ != e) {
                // State change, INFO: this is what the Title row shows, and it is the
                // only client-side evidence for "did a disc-driven jump resolve a
                // title?" (rare, once per switch -- no per-frame noise).
                MLOG_INFO("edition: current %d -> %d", currentEdition_, e);
                currentEdition_ = e;
                // A new stream invalidates the low-fps measurement window (and
                // completes a pending automatic downgrade request).
                autoSwitchPending_ = -1;
                autoExhausted_ = false;
                resetNetworkAutoMeasure();
                emit currentEditionChanged();
                // 换 title = 预览实例要换一条 `dvd://<title>`（DVD），重算源。
                updatePreviewSource();
            }
        });
    });
}

void PlayerViewModel::initVsr(const std::string &scale,
                              const std::string &quality,
                              const std::string &denoise) {
    // 空 = CLI 未显式指定 → 用持久化值（loadSettings 已读）；显式但
    // 无法解析 → 回退默认（auto / high / off）。
    double s;
    if (scale.empty()) s = persistScale_;
    else if (!parseScale(scale, &s)) s = 0.0;
    scale_ = s;
    int q;
    if (quality.empty()) q = persistQuality_;
    else if (!parseQuality(quality, &q)) q = 3;
    quality_ = q;
    int d;
    if (denoise.empty()) d = persistDenoise_;
    else if (!parseDenoise(denoise, &d)) d = -1;
    denoise_ = d;
}

void PlayerViewModel::initFruc(const std::string &fruc, bool benchmark) {
    // 单一字段 frucFps_（VFG 分支 -1 off | 2/3/4 倍率；RIFE 分支 -1 off |
    // 40/48/60 目标帧率 | 2/3/4 benchmark 倍率）——benchmark 与正常模式共用
    // 一套状态（OSD/vf 构造不分叉）。合法值见 FrucBackend.h。
    int v;
    if (fruc::parseCli(fruc, &v)) {
        // RIFE：2/3/4 是 **benchmark 专用**倍率，会覆盖目标帧率（vf_rife.c:63），
        // 并让界面档位失效（实测：以 --fruc 2 起步后，界面/RPC 选 40/48/60/off
        // 全都改不动实际输出）。非 benchmark 下一律**当作没传**（忽略 + 回落
        // 持久化档位），避免进入"控件看起来有效、实际无效"的状态。
        // VFG 分支里 2/3/4 就是正常倍率档位，不受此限。
#ifndef FRUC_BACKEND_VFG
        const bool benchmark_only = (v == 2 || v == 3 || v == 4);
#else
        const bool benchmark_only = false;
#endif
        if (benchmark || !benchmark_only) {
            frucFps_ = v;   // 含 "off" → -1（显式 off 本次播放关闭，不落持久化）
            return;
        }
        MLOG_WARN("--fruc %d is benchmark-only for the RIFE backend (2/3/4 are "
                  "multipliers): ignored, using the saved setting", v);
    } else if (!fruc.empty() && fruc::kIsVfg) {
        // VFG：40/48/60 是 RIFE 的目标帧率档（VFG 只有倍率档）——同样**当没传**
        // 处理（回落持久化档位），与上面 RIFE 侧对 2/3/4 的做法对称。
        MLOG_WARN("--fruc %s is RIFE-only (this is the VFG backend, expect %s): "
                  "ignored, using the saved setting",
                  fruc.c_str(), fruc::cliValuesHelp().c_str());
    }
    frucFps_ = benchmark ? -1 : persistFruc_;
}

void PlayerViewModel::initFrucOrder(const std::string &order) {
    if (!fruc::kOrderSelectable) {
        // RIFE 链序固定（hwup → rife → vsr → VO，插帧在源分辨率）：选项
        // 接受但无效果——显式提示，避免"设了没反应"被当成缺陷。
        if (!order.empty())
            MLOG_WARN("--fruc-order %s ignored: not selectable with the RIFE backend",
                      order.c_str());
        return;
    }
    if (order.empty() || order == fruc::kOrderDefault) {
        frucOrderPre_ = false;
        return;
    }
    if (order == "pre") {
        frucOrderPre_ = true;
        MLOG_INFO("FRUC vf order: pre (vfg before vsr)");
        return;
    }
    MLOG_WARN("--fruc-order %s invalid (expect pre|%s): using %s",
              order.c_str(), fruc::kOrderDefault, fruc::kOrderDefault);
}

void PlayerViewModel::initFrucQuality(const std::string &quality) {
    if (!fruc::kModeSelectable) {
        // RIFE 无质量档（mode 是 VFG VideoFrameGeneration 的引擎参数）：
        // 选项接受但无效果——显式提示，避免"设了没反应"被当成缺陷
        //（照 --fruc-order 的既有处理）。
        if (!quality.empty())
            MLOG_WARN("--fruc-quality %s ignored: not selectable with the RIFE backend",
                      quality.c_str());
        return;
    }
    if (quality.empty()) {
        // 空 = CLI 未显式指定 → 持久化值（loadSettings 已清洗）。
        frucQuality_ = persistFrucQuality_;
        return;
    }
    int v;
    if (!fruc::parseMode(quality, &v)) {
        MLOG_WARN("--fruc-quality %s invalid (expect %s): using %s",
                  quality.c_str(), fruc::modeValuesHelp().c_str(),
                  fruc::modeName(fruc::kModeDefault));
        frucQuality_ = fruc::kModeDefault;
        return;
    }
    frucQuality_ = v;
    MLOG_INFO("FRUC quality: mode=%s (%d)", fruc::modeName(v), v);
}

void PlayerViewModel::initFrucMaxFps(const std::string &max_fps) {
    if (!fruc::kMaxFpsSelectable) {
        // 输出帧率上限是 VFG 倍率语义的补丁：RIFE 的 --fruc 本身就是目标
        // 输出帧率（40/48/60），没有"倍率把帧率顶过头"的问题 → 接受但忽略。
        if (!max_fps.empty())
            MLOG_WARN("--fruc-max-fps %s ignored: VFG-only (this is the RIFE backend)",
                      max_fps.c_str());
        return;
    }
    if (max_fps.empty()) {
        // 空 = CLI 未显式指定 → 持久化值（loadSettings 已清洗）。
        frucMaxFps_ = persistFrucMaxFps_;
        return;
    }
    char *end = nullptr;
    long v = strtol(max_fps.c_str(), &end, 10);
    if (end == max_fps.c_str() || *end != '\0' || !fruc::isValidMaxFps((int)v)) {
        MLOG_WARN("--fruc-max-fps %s invalid (expect %s): using %d",
                  max_fps.c_str(), fruc::maxFpsValuesHelp().c_str(),
                  fruc::kMaxFpsDefault);
        frucMaxFps_ = fruc::kMaxFpsDefault;
        return;
    }
    frucMaxFps_ = (int)v;
    MLOG_INFO("FRUC max output fps: %d", (int)v);
}

void PlayerViewModel::initFrucPortraitRotate(const std::string &value) {
    if (!fruc::kPortraitRotateSelectable) {
        if (!value.empty())
            MLOG_WARN("--fruc-portrait-rotate %s ignored: VFG-only "
                      "(this is the RIFE backend)", value.c_str());
        return;
    }
    if (value.empty()) {
        frucPortraitRotate_ = persistFrucPortraitRotate_;
        return;
    }
    bool v;
    if (!fruc::parseOnOff(value, &v)) {
        MLOG_WARN("--fruc-portrait-rotate %s invalid (expect %s): using off",
                  value.c_str(), fruc::portraitRotateValuesHelp().c_str());
        frucPortraitRotate_ = false;
        return;
    }
    frucPortraitRotate_ = v;
    MLOG_INFO("VFG portrait rotate: %s", v ? "on" : "off");
}

bool PlayerViewModel::parseScale(const std::string &s, double *out) {
    if (s == "off")      { *out = -1.0; return true; }
    if (s == "auto" || s.empty()) { *out = 0.0; return true; }
    if (s == "4/3")      { *out = 4.0 / 3.0; return true; }
    if (s == "1.5")      { *out = 1.5; return true; }
    if (s == "2")        { *out = 2.0; return true; }
    if (s == "3")        { *out = 3.0; return true; }
    if (s == "4")        { *out = 4.0; return true; }
    return false;
}

bool PlayerViewModel::parseQuality(const std::string &s, int *out) {
    if (s == "low")    { *out = 1; return true; }
    if (s == "medium") { *out = 2; return true; }
    if (s == "high")   { *out = 3; return true; }
    if (s == "ultra")  { *out = 4; return true; }
    return false;
}

bool PlayerViewModel::parseDenoise(const std::string &s, int *out) {
    if (s == "off")    { *out = -1; return true; }
    if (s == "low")    { *out = 8;  return true; }
    if (s == "medium") { *out = 9;  return true; }
    if (s == "high")   { *out = 10; return true; }
    if (s == "ultra")  { *out = 11; return true; }
    return false;
}

void PlayerViewModel::setGpuName(const QString &name) { gpuName_ = name; }

// ── 持久化（QSettings；键名与 Task 4 main.cpp 几何恢复一致约定）───────

void PlayerViewModel::saveSettings(const char *key, const QVariant &value) {
    if (!settingsEnabled_) return;
    settings_.setValue(key, value);
}

void PlayerViewModel::loadSettings() {
    settingsEnabled_ = true;
    migrateLegacyWatchLaterFiles();
    // Speed is session-only now. Drop the old global key once so a stale value
    // cannot come back through a manual config copy.
    if (settings_.contains("speed")) {
        settings_.remove("speed");
        settings_.sync();
        MLOG_INFO("settings: dropped legacy speed key (speed is session-only)");
    }
    if (settings_.contains("blurayDevice")) {
        settings_.remove("blurayDevice");
        settings_.sync();
        MLOG_INFO("settings: dropped legacy blurayDevice key");
    }
    // 一次性迁移/清理：旧版本把播放列表（~300 KB）和轨道记忆（~1.2 MB）存在
    // 主配置 INI 里，任何一次配置写入都要重写整个 1.5 MB 文件（实测 19 ms，
    // GUI/渲染线程 → 卡顿）。轨道记忆在 loadTrackMemory() 里迁到独立 JSON；
    // 播放列表先写成 m3u8 快照再用，旧键随后删除。
    if (settings_.contains("playlist")) {
        const QStringList legacy = settings_.value("playlist").toStringList();
        const int legacyCur = settings_.value("playlistCurrent", -1).toInt();
        if (!legacy.isEmpty() && !QFileInfo::exists(playlistSnapshotPath()))
            writePlaylistSnapshot(legacy, {}, legacyCur);
        settings_.remove("playlist");
        settings_.remove("playlistCurrent");
        settings_.sync();
        MLOG_INFO("legacy playlist key migrated (%zu entries)", (size_t)legacy.size());
    }
    loadTrackMemory();
    persistScale_ = settings_.value("scale", 0.0).toDouble();
    if (persistScale_ < -1.0 || persistScale_ > 4.0 || persistScale_ == 1.0)
        persistScale_ = 0.0;   // 非法值（手改配置）→ auto
    persistQuality_ = settings_.value("quality", 3).toInt();
    persistDenoise_ = settings_.value("denoiseQuality", -1).toInt();
    persistFruc_ = settings_.value("frucFps", -1).toInt();
    if (!fruc::isValidPersisted(persistFruc_))
        persistFruc_ = -1;   // 非法值（手改配置/上一后端残留）→ off
    persistFrucQuality_ = settings_.value("frucQuality", fruc::kModeDefault).toInt();
    if (!fruc::isValidMode(persistFrucQuality_))
        persistFrucQuality_ = fruc::kModeDefault;   // 非法值（手改配置）→ medium
    persistFrucMaxFps_ = settings_.value("frucMaxFps", fruc::kMaxFpsDefault).toInt();
    if (!fruc::isValidMaxFps(persistFrucMaxFps_))
        persistFrucMaxFps_ = fruc::kMaxFpsDefault;  // 非法值（手改配置）→ 120
    persistFrucPortraitRotate_ = settings_.value("frucPortraitRotate", false).toBool();

    // ── TrueHDR（SDR→HDR10 上变换）参数 ────────────────────────────────
    // 区间/默认值单一来源 = TrueHdrParams.h（= SDK 文档串）；手改配置越界 →
    // 夹回合法区间（不整份丢弃，避免一个坏值让全部参数失效）。
    using namespace truehdr_params;
    persistUpHdrEnabled_ = settings_.value("upHdrEnabled", persistUpHdrEnabled_).toBool();
    persistUpHdrLumOverride_ = settings_.value("upHdrLumOverride", false).toBool();
    persistUpHdrLuminance_ = clampInt(settings_.value("upHdrLuminance", kLuminanceDefault).toInt(),
                                      kLuminanceMin, kLuminanceMax);
    persistUpHdrSaturation_ = clampInt(settings_.value("upHdrSaturation", kSaturationDefault).toInt(),
                                       kSaturationMin, kSaturationMax);
    persistUpHdrContrast_ = clampInt(settings_.value("upHdrContrast", kContrastDefault).toInt(),
                                     kContrastMin, kContrastMax);
    persistUpHdrMiddleGray_ = clampInt(settings_.value("upHdrMiddleGray", kMiddleGrayDefault).toInt(),
                                       kMiddleGrayMin, kMiddleGrayMax);
    persistUpHdrDebanding_ = settings_.value("upHdrDebanding", kDebandingDefault).toBool();

    // ── Disc (Blu-ray / DVD) ─────────────────────────────────────────
    // Boot into the disc's own menu by default (decided 2026-11-26); off = play the
    // longest title directly.
    discMenuBoot_ = settings_.value("discMenuBoot", true).toBool();

    // ── 反交错（0=Off / 1=Auto / 2=Force）─────────────────────────────
    // 手改越界 → 夹回 0..2（不整份丢弃）。CLI `-- --deinterlace=…` 优先，
    // 见 initDeinterlace()（在 applyPlaybackSettings 之前调用）。
    persistDeintMode_ = clampInt(settings_.value("deintMode", 0).toInt(), 0, 2);

    // ── 旋转（0=Off / 90=顺时针 / 270=逆时针 90°）─────────────────────
    // 非法值（含旧的 180）→ 0；vfOption() 在 loadSettings 之后取当前值拼链。
    int rot = settings_.value("rotMode", 0).toInt();
    if (rot != 90 && rot != 270)
        rot = 0;
    persistRotMode_ = rot;
    rotMode_.store(rot);

    // ── 进度条缩略图：逻辑宽固定，渲染宽 = 逻辑宽 × DPR（默认 1，QML 会上报）──
    // 不读设置：旧键 `previewThumbWidth` 已弃用（读到也不用），也不跟窗口尺寸走。
    previewThumbWidth_ = thumbRenderWidth();
    previewThumbnails_ = settings_.value("previewThumbnails", true).toBool();
    menuHideInvalid_ = settings_.value("menuHideInvalid", false).toBool();
    show3dMenu_ = settings_.value("show3dMenu", true).toBool();
    networkAutoMatch_ = settings_.value("networkAutoMatch", true).toBool();
    networkLowFpsDowngrade_ =
        settings_.value("networkLowFpsDowngrade", false).toBool();
    networkAutoEnabled_.store(networkLowFpsDowngrade_);
}

void PlayerViewModel::applyDiscOptions() {
    if (!mpv_) return;
    // Read when the stream is opened (stream_bluray.c's bdmv_dir_stream_open uses
    // disc-menu to pick menu vs. longest title), so it only takes effect if set before
    // loadfile. Pushed through the `options/<name>` property namespace (mpv's options
    // are a subtree of the property tree, writable at runtime, and the next loadfile
    // picks the value up).
    mpv_->setPropertyStringAsync("options/disc-menu", discMenuBoot_ ? "yes" : "no");
    MLOG_VERBOSE("disc: boot-into-menu=%d", discMenuBoot_ ? 1 : 0);
}

void PlayerViewModel::setDiscMenuBoot(bool on) {
    if (discMenuBoot_ == on) return;
    discMenuBoot_ = on;
    emit discMenuBootChanged();
    saveSettings("discMenuBoot", on);
    applyDiscOptions();
    MLOG_INFO("disc: boot into disc menu = %s", on ? "yes" : "no");
}

void PlayerViewModel::discNav(const QString &action) {
    // Gate on the source, not on discMenuActive: the menu-local keys (arrows/Enter/Esc)
    // are only routed while a menu is on screen (KeyRouter checks that), but the
    // `menu`/`popup` actions must also work when *nothing* is on screen -- that is the
    // only way back from a still/photo page, where mpv considers the disc-menu section
    // inactive because no button overlay is visible.
    if (!mpv_ || !discSource_) return;
    const std::string a = action.toStdString();
    mpv_->commandAsync({"discnav", a.c_str(), nullptr});
}

// DVD 菜单的按钮高亮是一条 dvd_subtitle 轨。我们的字幕自动选择对没有语言标签的轨
// 会写死 `sid=no`，而 mpv 在收到显式 `sid=no` 后不会再去选菜单高亮 —— 菜单页于是
// 没有任何可见按钮。菜单出现期间，如果当前没选字幕，就把这条轨显式选中；离开菜单
// 恢复原值（`discMenuSidBefore_`）。只在事件线程调用（属性观察器内）。
void PlayerViewModel::selectMenuSpuIfNeeded()
{
    if (!mpv_ || discMenuSub_ || !discMenuActiveEvent_) return;
    if (mpv_->propertyString("file-format") != "disc") return;
    const std::string sid = mpv_->propertyString("sid");
    if (sid != "no" && !sid.empty()) return;   // 用户自己选过字幕轨 → 不动
    for (const QVariant &t : trackList_) {
        const QVariantMap m = t.toMap();
        if (m["type"] != QLatin1String("sub")) continue;
        if (m["codec"] != QLatin1String("dvd_subtitle")) continue;
        const int id = m["id"].toInt();
        discMenuSub_ = true;
        discMenuSidBefore_ = sid;
        mpv_->setPropertyStringAsync("sid", std::to_string(id));
        MLOG_INFO("disc: menu SPU selected (sid %s -> %d)",
                  sid.empty() ? "<unset>" : sid.c_str(), id);
        return;
    }
}

void PlayerViewModel::discNavMouse(const QString &action, double nx, double ny) {
    if (!mpv_ || !discMenuActive_) return;
    // Disc buttons only care about the latest position, so intermediate moves may be
    // dropped: mouse moves are throttled to 40 ms (clicks are not).
    //
    // QML hands over **window**-normalized coordinates (the whole render target, black
    // bars included), while mpv's `discnav` expects coordinates in the **picture** (the
    // video rect inside osd-dimensions, bars excluded): it multiplies them by the source
    // size and hit-tests buttons there. Convert through the cached picture rect, and
    // ignore the bars entirely -- a click on a letterbox bar is not a button press.
    double sx = nx, sy = ny;
    const int fullW = osdFullW_.load(), fullH = osdFullH_.load();
    const int picX = osdPicX_.load(), picY = osdPicY_.load();
    const int picW = osdPicW_.load(), picH = osdPicH_.load();
    if (fullW > 0 && fullH > 0 && picW > 0 && picH > 0) {
        const double px = nx * fullW, py = ny * fullH;
        if (px < picX || px >= picX + picW || py < picY || py >= picY + picH)
            return;
        sx = (px - picX) / picW;
        sy = (py - picY) / picH;
    }
    if (action == "mouse-move") {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (now - lastDiscMouseMs_ < 40) return;
        lastDiscMouseMs_ = now;
    }
    MLOG_VERBOSE("discnav mouse: window %.3f/%.3f -> picture %.3f/%.3f", nx, ny, sx, sy);
    char xs[32], ys[32];
    snprintf(xs, sizeof xs, "%.4f", qBound(0.0, sx, 1.0));
    snprintf(ys, sizeof ys, "%.4f", qBound(0.0, sy, 1.0));
    const std::string a = action.toStdString();
    mpv_->commandAsync({"discnav", a.c_str(), xs, ys, nullptr});
}

void PlayerViewModel::applyPlaybackSettings() {
    if (!mpv_) return;
    setVolume(settings_.value("volume", 1.0).toDouble());
    // Speed is session-only: start from mpv's current value (so `-- --speed`
    // still works), never from QSettings, and never write it back.
    {
        double initialSpeed = mpv_->propertyDouble("speed");
        if (initialSpeed < 0.1 || initialSpeed > 4.0)
            initialSpeed = 1.0;
        setSpeed(initialSpeed);
    }
    setLoopMode(settings_.value("loopMode", 0).toInt());
    {
        // 存储值只保留 mpv 的四个档位（16:9 / 4:3 / 2.35:1 / no）；旧版本存过
        // 16:10 之类已移除的值 → 退回 no（否则弹窗里没有任何一项是高亮的）。
        QString a = settings_.value("aspect", QStringLiteral("no")).toString();
        if (a != "16:9" && a != "4:3" && a != "2.35:1" && a != "no") {
            MLOG_INFO("aspect: unsupported legacy value '%s' -> no", a.toStdString().c_str());
            a = QStringLiteral("no");
        }
        setAspect(a);
    }
    applyDeinterlace();   // mpv 选项（非 vf）——链重建后也由 FILE_LOADED 重放
    applyVideoRotate();
    applyEyeCrop();

    // 解码偏好初值 = mpv 当前的 `hwdec` 选项（含 `-- --hwdec=no` 透传）。
    // 之后由 toggleHwaccel() 翻转；**实际**状态另走 hwdec-current 观察器。
    if (hwdecInit_.empty()) {
        hwdecInit_ = mpv_->propertyString("hwdec");
        bool hwOn = !hwdecInit_.empty() && hwdecInit_ != "no";
        if (hwDecodeEnabled_.load() != hwOn) {
            hwDecodeEnabled_.store(hwOn);
            emit hwDecodeEnabledChanged();
        }
    }
    refreshHwDecodeAvailability();
    applyDiscOptions();
}

void PlayerViewModel::restorePlaylist() {
    if (!mpv_) return;
    int cur = 0;
    QStringList files = restoredFiles(&cur);
    if (files.isEmpty()) return;
    // 快照存在 → loadlist 一次性展开（条目名来自 #EXTINF）；否则退回逐条 loadfile。
    const QString snap = playlistSnapshotPath();
    if (QFile::exists(snap)) {
        mpv_->commandV({"loadlist", snap.toUtf8().constData(), nullptr});
    } else {
        mpv_->commandV({"loadfile", files[0].toUtf8().constData(), nullptr});
        for (int i = 1; i < files.size(); i++)
            mpv_->commandV({"loadfile", files[i].toUtf8().constData(), "append", nullptr});
    }
    if (cur > 0)
        mpv_->commandV({"playlist-play-index", std::to_string(cur).c_str(), nullptr});
}

// 启动 idle（用户要求）：只把列表排进 mpv，**不载入媒体**。
// `loadfile <p> append` 的 action.play=false → 列表没有 current 条目
//（third_party/mpv/player/command.c cmd_loadfile 的启动条件 =
// LOAD_TYPE_REPLACE 或 (action.play && !playlist->current)）→ 不解码、
// 不建滤镜链、不 Load VSR/VFG 引擎、不做 watch_later 续播 seek。
// 播放键第一次按下时才 resumeLastPath() → playlist-play-index → 载入并
// 由 mpv 恢复上次进度（与列表正常启动同一条路径）。
void PlayerViewModel::restorePlaylistIdle() {
    if (!mpv_) return;
    int cur = -1;
    const QStringList files = restoredFiles(&cur);
    if (files.isEmpty()) return;
    // `loadlist` = mpv 原生"把播放列表文件展开进当前列表"：条目名来自
    // #EXTINF（demux_playlist），与 ISO 展开同一套机制。缺快照时退回逐条 append。
    const QString snap = playlistSnapshotPath();
    if (QFile::exists(snap)) {
        mpv_->commandV({"loadlist", snap.toUtf8().constData(), "append", nullptr});
    } else {
        for (const QString &f : files)
            mpv_->commandV({"loadfile", f.toUtf8().constData(), "append", nullptr});
    }
    // lastPath_ = 播放键要载入的条目（play() 的 !fileLoaded_ 分支据此走
    // resumeLastPath；path 观察器在未载入时不会覆盖它）。
    if (cur >= 0 && cur < files.size()) {
        lastPath_ = files[cur];
        idlePlayIndex_ = cur;
    }
}

// 上次播放列表的快照路径（m3u8，带 #EXTINF 标题）。
// 放 AppDataLocation（~/.local/share/vsr-player/），与 fonts 同级。
QString PlayerViewModel::playlistSnapshotPath() const
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return dir + QStringLiteral("/last-playlist.m3u8");
}

// 写快照：#EXTM3U + 当前索引（自定义注释）+ 每条 "#EXTINF:-1,<标题>" + 路径。
// ⚠ 标题里的换行会破坏 m3u 行结构 → 替换成空格（文件名同理，极罕见）。
void PlayerViewModel::writePlaylistSnapshot(const QStringList &files,
                                           const QStringList &titles, int cur) const
{
    const QString path = playlistSnapshotPath();
    const QString dir = QFileInfo(path).absolutePath();
    QDir().mkpath(dir);
    QSaveFile f(path);              // 原子写：崩溃/断电不会留下半个列表
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        MLOG_WARN("playlist snapshot: cannot write %s", qUtf8Printable(path));
        return;
    }
    QTextStream out(&f);
    out << "#EXTM3U\n";
    out << "#VSR-CURRENT:" << cur << "\n";
    for (int i = 0; i < files.size(); i++) {
        QString t = i < titles.size() ? titles[i] : QString();
        if (!t.isEmpty())
            out << "#EXTINF:-1," << QString(t).replace(QLatin1Char('\n'), QLatin1Char(' ')) << "\n";
        out << QString(files[i]).replace(QLatin1Char('\n'), QLatin1Char(' ')) << "\n";
    }
    if (!f.commit())
        MLOG_WARN("playlist snapshot: commit failed for %s", qUtf8Printable(path));
}

// 恢复列表的持久化来源 + 合法化当前索引：restoredCurrentFile()（启动暂停
// 判定）与 restorePlaylist()（实际装载）共用同一规则，避免两处分叉。
QStringList PlayerViewModel::restoredFiles(int *cur) const {
    QStringList files;
    int c = -1;
    // 先读 m3u8 快照（标题由 mpv 解析）；没有快照再退回旧 settings 的纯路径表
    QFile f(playlistSnapshotPath());
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QTextStream in(&f);
        while (!in.atEnd()) {
            const QString line = in.readLine();
            if (line.startsWith(QStringLiteral("#VSR-CURRENT:"))) {
                bool ok = false;
                const int v = line.mid(13).trimmed().toInt(&ok);
                if (ok) c = v;
            } else if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) {
                continue;           // 注释 / EXTINF：条目名交给 mpv
            } else {
                files << line;
            }
        }
    }
    if (files.isEmpty()) {
        files = settings_.value("playlist").toStringList();
        c = settings_.value("playlistCurrent", -1).toInt();
    }
    if (!files.isEmpty() && (c < 0 || c >= files.size()))
        c = 0;
    if (cur) *cur = c;
    return files;
}

QString PlayerViewModel::restoredCurrentFile() const {
    int cur = 0;
    const QStringList files = restoredFiles(&cur);
    return files.isEmpty() ? QString() : files[cur];
}

void PlayerViewModel::noteLiveSeekFailure()
{
    QMetaObject::invokeMethod(this, [this] { markLiveSource("cannot seek"); },
                              Qt::QueuedConnection);
}

bool PlayerViewModel::isLiveSource() const
{
    if (liveSourcePending_)
        return true;
    return !liveSourcePath_.isEmpty() && liveSourcePath_ == lastPath_;
}

void PlayerViewModel::markLiveSource(const char *why)
{
    if (isLiveSource())
        return;
    // 这条路径来自 mpv 的 "Cannot seek" 报错，而盘也会报（盘 VM/菜单拒绝 seek），
    // 但那不表示盘是直播——把盘打成直播会删掉它的 watch_later、关掉缩略图。
    // 主判据（FILE_LOADED）已经只认 `seekable == false`，这里再兜一层。
    if (isDiscPath(lastPath_))
        return;
    if (lastPath_.isEmpty())
        liveSourcePending_ = true;   // 检测早于 FILE_LOADED：记 pending，加载完成时归属
    else
        liveSourcePath_ = lastPath_;
    MLOG_INFO("live/linear source (%s) — no resume: playing live edge, dropping saved position", why);
    if (mpv_) {
        mpv_->commandAsync({"delete-watch-later-config", nullptr});   // async：主线程不阻塞
        // mpv 的 quit 命令自身会按 save-position-on-quit 写位置——对直播流必须关掉，
        // 否则我们刚删掉的陈旧 start 会在退出时被重新写回（实测）。
        mpv_->setPropertyFlagAsync("save-position-on-quit", false);
    }
    emit liveSourceDetected();
}

bool PlayerViewModel::hasResumeState(const QString &path) {
    if (path.isEmpty()) return false;
    const std::string dir = MpvController::watchLaterDir();
    if (dir.empty()) return false;
    // 条目名 = MD5(路径字符串) 大写十六进制——mpv 用 libavutil hash 逐字节
    // 摘要 `path`（misc/hash.c 按 "%02X" 输出），不做路径规范化。
    const QByteArray digest = QCryptographicHash::hash(
        path.toUtf8(), QCryptographicHash::Md5).toHex().toUpper();
    const QString entry = QString::fromStdString(dir) + QLatin1Char('/')
                        + QString::fromLatin1(digest);
    QFile f(entry);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return false;
    while (!f.atEnd()) {
        if (f.readLine().startsWith("start="))
            return true;   // 只有带位置才算"有历史进度"
    }
    return false;
}

// ── Playback（乐观更新：本地状态立即反映，mpv 回写校正）──────────────

void PlayerViewModel::play() {
    if (!mpv_) return;
    if (!fileLoaded_) {
        // 没有任何重播目标（列表为空）→ 保持 idle，不要凭空载入/追加
        if (lastPath_.isEmpty() && idlePlayIndex_ < 0) {
            MLOG_INFO("play: nothing to resume (no replay target; playlist empty)");
            return;
        }
        resumeLastPath();
    }
    playing_ = true;
    emit playingChanged();
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyFlagAsync("pause", false);
}

// idle 重播（stop 或正常播完后的再次播放）：
// stop keep-playlist 保留列表 → 先查 PlaylistModel 定位 lastPath 原
// 条目，playlist-play-index 直接播放（列表不变、不重复入列）。
// 不用 loadfile replace——cmd_loadfile 的 REPLACE 会先 playlist_clear
// 清空整个列表（曾致 stop 后重启播放列表只剩一条）。
// 列表已无该路径（外部改动/单文件）→ append-play 追加并播放。
void PlayerViewModel::resumeLastPath() {
    if (lastPath_.isEmpty()) return;
    int idx = playlistModel_.indexOfPath(lastPath_);
    if (idx < 0) {
        // 启动 idle：播放列表在 mpv 里已就绪，但 playlistModel_ 由观察器
        // 异步回填——尚未回填时用记录的原始索引兜底（消费后清零，避免
        // 列表后来变化时误用陈旧索引）。
        idx = idlePlayIndex_;
        idlePlayIndex_ = -1;
    }
    if (idx >= 0)
        mpv_->commandV({"playlist-play-index",
                        std::to_string(idx).c_str(), nullptr});
    else
        mpv_->commandV({"loadfile", lastPath_.toUtf8().constData(),
                        "append-play", nullptr});
    pendingOpenPath_ = lastPath_;
    pendingOpenIsNetwork_ = lastPath_.contains(QStringLiteral("://"));
    setMediaPhase(fileLoaded_ ? 2 : 1, fileLoaded_ ? QString() : sourceLabel(lastPath_));
}

void PlayerViewModel::pause() {
    if (!mpv_) return;
    playing_ = false;
    emit playingChanged();
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyFlagAsync("pause", true);
}

void PlayerViewModel::setPaused(bool p) {
    if (!mpv_) return;
    if (!p) {
        play();   // idle 时重载 lastPath（与 RPC set_property pause no 语义一致）
        return;
    }
    playing_ = false;
    emit playingChanged();
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyFlagAsync("pause", true);
}

// 无 mute 状态位：m=静音（记音量+置 0）/ 取消=恢复。与 toggleMute
// 等价（幂等：状态相同则无操作，RPC 重复 set 安全）。
void PlayerViewModel::setMuted(bool m) {
    if (!mpv_) return;
    if (m == muted()) return;
    toggleMute();
}

void PlayerViewModel::frameStep(int dir) {
    if (!mpv_) return;
    // frame-step 在暂停态推进 1 帧后保持暂停；frame-back-step 回退 1 帧
    // （mpv 0.38+，内部 seek 到前一帧）。参数必须分解传递（commandAsync
    // 不做整行解析）。
    if (dir > 0)
        mpv_->commandAsync({"frame-step", nullptr});
    else
        mpv_->commandAsync({"frame-back-step", nullptr});
}

void PlayerViewModel::togglePlayPause() {
    if (!mpv_) return;
    if (!fileLoaded_) {
        // 停止/正常播完（无活动文件）：重播 lastPath（resumeLastPath
        // 保留列表；loadfile replace 会清空整个列表，不可用）。
        if (lastPath_.isEmpty()) return;
        resumeLastPath();
        // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
        mpv_->setPropertyFlagAsync("pause", false);
        playing_ = true;
        emit playingChanged();
        return;
    }
    bool p = !playing_;
    playing_ = p;
    emit playingChanged();
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyFlagAsync("pause", !p);
}

void PlayerViewModel::setFileLoaded(bool v) {
    // 载入成功 = 进入 playing。必须放在**去重之前**：切歌时 fileLoaded_ 一直是
    // true，去重会提前 return，于是上一条失败留下的 phase=3 永远清不掉
    //（"无法播放"卡片不消失的根因）。
    if (v) {
        vfxFatalStop_ = false;   // 新文件 = 新的失败额度（下次还能再报）
    }
    if (v && mediaPhase_ != 2)
        setMediaPhase(2);
    if (fileLoaded_ == v) return;
    fileLoaded_ = v;
    emit hasMediaChanged();
}

void PlayerViewModel::stop() {
    if (!mpv_) return;
    playing_ = false;
    emit playingChanged();
    // 乐观复位 idle 状态——path 观察（事件线程→主线程队列）落地前
    // 快速点击播放不会误走"取消暂停"分支（mpv 已 idle，无效）。
    setFileLoaded(false);
    setMediaPhase(0);        // stop = 用户主动停止 → 回 idle 引导
    updatePreviewSource();   // 停止 → 卸载预览媒体
    // keep-playlist：mpv stop 默认清空播放列表（command.c cmd_stop
    // flags&1 → playlist_clear 跳过），单曲循环下停止后列表消失。
    // async：GUI 线程不阻塞 core-lock（同 seek；同步命令会与软解 DR 帧
    // 分配互锁，见 path 观察器注释）。
    mpv_->commandAsync({"stop", "keep-playlist", nullptr});
    // 停止后 mpv 不再产帧，rtImage 里留着最后一帧 → 主动置黑
    //（与"清空播放列表"同一条路径，见 playlistEmptied 的注释）。
    emit playlistEmptied();
}

void PlayerViewModel::seekAbsolute(int64_t ms) {
    if (!mpv_) return;
    // 标记 seek 在途（门控见 seekRelative）：完成信号 = MPV_EVENT_PLAYBACK_RESTART
    // （notePlaybackRestart 清除）；seekIssueMs_ 只用于失败兜底。
    seekInFlight_.store(true);
    seekIssueMs_.store(steadyNowMs());
    currentTime_.store(ms);
    emit currentTimeChanged();
    // %.3f 保留亚秒精度（ms/1000 整数除会丢 0.5s → "seek 0 absolute" 从头重启）。
    // 参数必须分解传递：commandAsync 不做整行解析（整串会被当 target 解析失败）。
    char buf[64];
    snprintf(buf, sizeof(buf), "%.3f", ms / 1000.0);
    // 先告知 vf_vsr 目标：目标之前的帧（关键帧→目标）在滤镜里直接丢弃。
    // mpv 的 hr-seek framedrop 只在解码器层按 packet 丢，某些流上不生效 →
    // 这些注定被 VO 丢弃的帧会逐帧跑 VSR（实测一次 seek 白跑 ~28 帧 × 6 ms）。
    // 命令队列有序：标记先于 seek 生效。滤镜侧只在 3 s 过期或下一次
    // seek-target（即下一步）时清除——**不能在首个 >= 目标的帧上清**：mpv
    // 会在链 reset 之后把目标之前的帧再喂一遍（实测 60–130 帧），早清会让
    // 这批帧重新进引擎（2.8 ms/帧 → 单次 seek 多 200–400 ms）。
    if (!isLiveSource())   // 直播流 seek 本来就会失败，标记只会在原地丢帧
        mpv_->commandAsync({"vf-command", "vsr", "seek-target", buf, nullptr});
    mpv_->commandAsync({"seek", buf, "absolute", nullptr});   // async：主线程不阻塞 core-lock
}

void PlayerViewModel::scrubTo(int64_t ms) {
    if (!mpv_) return;
    // 与 seekAbsolute 相同的在途标记/时间回写，但**不检查** seekInFlight_：
    // 拖动时每次指针移动都发一次，mpv 自己会合并；若被门控丢掉，拖动会一顿一顿。
    seekInFlight_.store(true);
    seekIssueMs_.store(steadyNowMs());
    currentTime_.store(ms);
    emit currentTimeChanged();
    char buf[64];
    snprintf(buf, sizeof(buf), "%.3f", ms / 1000.0);
    if (!isLiveSource())
        mpv_->commandAsync({"vf-command", "vsr", "seek-target", buf, nullptr});
    // mpv OSC 拖动语义：关键帧 seek（`+keyframes` 即使 hr-seek 默认也走关键帧），
    // 比 exact 便宜；松手由调用方再补一次精确 seekAbsolute。
    mpv_->commandAsync({"seek", buf, "absolute+keyframes", nullptr});
}

void PlayerViewModel::seekRelative(int64_t offsetMs) {
    if (!mpv_) return;
    // 连续快进/快退门控：上一次 seek 还没明确成功（mpv 尚未 restart complete，
    // 即帧还没显示出来）时，本次步进直接丢弃——不排队、不累加。按住方向键
    // 时每次只在前一步真正出帧后才推进，避免 mpv 内部合并成整段跳画面。
    // 兜底：不可 seek 的流上 mpv 不会发 seeking，超过 kSeekGateTimeoutMs 放行，
    // 避免方向键被永久锁死。直播流（isLiveSource）本来每次 seek 都会被 mpv
    // 拒绝，不参与门控——否则按下后 5 s 内的按键全被丢掉。
    if (!isLiveSource() && seekInFlight_.load()) {
        if (steadyNowMs() - seekIssueMs_.load() < kSeekGateTimeoutMs)
            return;
        seekInFlight_.store(false);
    }
    int64_t target = currentTime_ + offsetMs;
    if (target < 0) target = 0;
    if (duration_ > 0 && target > duration_) target = duration_;
    seekAbsolute(target);
    emit seekNudged();   // 只有按键路径走到这里（UI 拖动走 seekAbsolute）
}

void PlayerViewModel::notePlaybackRestart() {
    // 事件线程：MPV_EVENT_PLAYBACK_RESTART = 一次 seek（或加载）完成、目标帧
    // 已显示。这是门控的完成信号（属性观察会被 libmpv 值去重，连续 seek 时
    // 最后一条 true/false 可能不送达，见 header 注释）。
    bool seeking = mpv_ && mpv_->propertyFlag("seeking");
    if (!seekInFlight_.load()) return;
    // 迟到的旧 seek 完成事件：新 seek 已经开始（seeking 仍为真）时忽略，
    // 否则会把新 seek 误判成已完成、提前放行下一步。
    if (seeking) return;
    seekInFlight_.store(false);
}

// ── Audio（乐观更新）────────────────────────────────────────────────

void PlayerViewModel::nudgeVolume(double delta) {
    setVolume(requestedVolume_ + delta);
    emit volumeNudged();
}

void PlayerViewModel::setVolume(double vol) {
    if (!mpv_) return;
    if (vol < 0.0) vol = 0.0;
    if (vol > 1.0) vol = 1.0;
    // 只记目标 + 下发；**不改 volume_**（显示值由观察器写，见 applyObservedVolume）。
    requestedVolume_ = vol;
    // 不在这里写 QSettings：滑杆 live 拖动时每移动一次都会触发一次
    // QSettings 全文件重写（实测 19 ms 均值 / 88 ms 峰值，GUI 线程 = 渲染
    // 线程 → 视频卡顿）。落盘改到交互结束（见 persistVolume 调用点）。
    // 转发 + 节流：slider 拖动高频调用只记录最新值，事件循环每迭代
    // 合并投递一次（async，主线程零阻塞——避免同步 set 与 flip_page
    // 的 core-lock 互锁窗口，见 PlayerViewModel 线程模型注释）。
    pendingVolume_ = vol;
    if (!volumeSetQueued_) {
        volumeSetQueued_ = true;
        QMetaObject::invokeMethod(this, [this] {
            volumeSetQueued_ = false;
            mpv_->setPropertyDoubleAsync("volume", pendingVolume_ * 100.0);
        }, Qt::QueuedConnection);
    }
}

// 静音 = 音量 0：进入静音记录当前音量（过小则记可听下限），退出恢复。
// 全程只操作 volume 属性（mpv `mute` 属性不使用），乐观更新走 setVolume。
void PlayerViewModel::applyObservedVolume(double v) {
    // mpv 的音量（唯一事实源）→ UI。观察器是 volume_ 的**唯一写入者**。
    if (volume_ != v) {
        volume_ = v;
        emit volumeChanged();
    }
}

void PlayerViewModel::persistVolume() {
    // 保存"用户意图"（requestedVolume_）：观察值可能还落后最后一次写入。
    // 圆到 4 位小数，避免 0.05 累加出来的 0.7499999999999998 落盘。
    saveSettings("volume", qRound(requestedVolume_ * 10000.0) / 10000.0);
}

void PlayerViewModel::toggleMute() {
    if (!mpv_) return;
    // 判定用"下发目标"：观察值可能还停在上一档（异步），按它判断会连点两次
    // 都执行同一个方向。
    if (requestedVolume_ == 0.0) {
        setVolume(savedVolume_);
        persistVolume();
    } else {
        // 音量过小（如 slider 拖到 0 附近）→ 记录可听下限，退出静音后可听
        savedVolume_ = std::max(requestedVolume_, kMinUnmuteVolume);
        setVolume(0.0);
        persistVolume();
    }
}

void PlayerViewModel::toggleHwaccel() {
    if (!mpv_) return;
    // 当前文件只能软解时按钮在 UI 里是禁用状态（hwDecodeAvailable=false），
    // 这里再兜一层：不因为一次点击把偏好改掉。
    if (!hwDecodeAvailable_.load()) return;
    if (hwdecInit_.empty())
        hwdecInit_ = mpv_->propertyString("hwdec");
    bool target = !hwDecodeEnabled_;
    // ⚠ 只翻**偏好**，不改 `hwDecoding_`（实际状态）：实际值只由
    // hwdec-current 观察器回写。软解回退（本文件不支持硬解）因此不会把
    // 用户的"硬解"设置冲成软解——换到支持硬解的文件时自动恢复硬解。
    hwDecodeEnabled_.store(target);
    emit hwDecodeEnabledChanged();
    // **只改选项，不重载文件**：mpv 原生支持运行期切 hwdec——该选项
    // flags = UPDATE_HWDEC，player/command.c 的处理是
    // `mp_decoder_wrapper_control(dec, VDCTRL_REINIT)`（重建解码器，
    // 因此不会有"新解码器缺参考帧 → Could not find ref with POC"）
    // + `queue_seek(last_pts, MPSEEK_EXACT)`（自己精确 seek 回原位置）。
    // ⚠ 2026-10-22 更正：旧的 `loadfile <path> replace` 实现会
    //   playlist_clear（播放列表只剩当前文件——用户报"切软解/硬解会清空
    //   播放列表"），还会丢掉外部字幕/轨道记忆；mpv 本来就不需要它。
    // async：主线程同步写会等 dispatch 队列清空，与 decode DR 分配任务互等死锁。
    mpv_->setPropertyStringAsync("hwdec", target ? hwdecInit_ : "no");
}

// ── Video settings ───────────────────────────────────────────────────

void PlayerViewModel::setScale(double s) {
    if (!mpv_) return;
    if (!aiAllowed("scale")) return;
    if (s < -1 || s > 4 || s == 1) return;
    // 请求倍率直接生效，无输入分辨率保护——引擎实际硬限制 = 输出 ≤8K
    //（实测 1080p 4×→7680×4320 成功），超出引擎能力的请求由引擎侧处理。
    bool wasActive = vsrActive();
    if (fabs(scale_ - s) > 0.001) { scale_ = s; emit scaleChanged(); }
    saveSettings("scale", s);
    pushVf("vsr", "scale", scaleStr());  // 热更新，不重建 filter 链
    bool nowActive = vsrActive();
    if (wasActive != nowActive) emit vsrActiveChanged();
}

void PlayerViewModel::setQuality(int q) {
    if (!mpv_) return;
    if (!aiAllowed("quality")) return;
    if (q < 1 || q > 4) return;
    if (quality_ != q) { quality_ = q; emit qualityChanged(); }
    saveSettings("quality", q);
    pushVf("vsr", "quality", qualityStr());
}

void PlayerViewModel::setDenoiseQuality(int d) {
    if (!mpv_) return;
    if (!aiAllowed("denoise")) return;
    if (d != -1 && (d < 8 || d > 11)) return;
    bool wasActive = vsrActive();
    if (denoise_ != d) { denoise_ = d; emit denoiseQualityChanged(); }
    saveSettings("denoiseQuality", d);
    pushVf("vsr", "denoise", denoiseStr());
    // 3D 每眼映射（链重建后回到滤镜默认"非 3D"，必须重放，否则 3D 下
    // auto 倍率会退回 2D 公式 → TAB 拍偏软 / 半幅偏大）。
    {
        const int layer = stereoLayout_.load();
        pushVf("vsr", "stereo",
               layer < 0 ? "off"
                         : std::string(layer ? "tab " : "sbs ")
                               + (stereoHalf_.load() ? "half" : "full"));
    }
    bool nowActive = vsrActive();
    if (wasActive != nowActive) emit vsrActiveChanged();
}

void PlayerViewModel::setFrucFps(int v) {
    if (!mpv_) return;
    if (!aiAllowed("fruc")) return;
    if (!fruc::isValidPreset(v)) return;
    if (frucFps_ != v) { frucFps_ = v; emit frucFpsChanged(); }
    saveSettings("frucFps", v);
    pushVf(frucFilterName(), "fps", v == -1 ? "off" : std::to_string(v));
}

// UI 档位模型：label 走 tr()（QML 的 qsTr 迁到 C++，context 由 QualityPopup
// 变为 PlayerViewModel——.ts 已补 "Off" 条目）。value 语义 = frucFps_。
QVariantList PlayerViewModel::frucModel() const {
    QVariantList out;
    for (std::size_t i = 0; i < fruc::kPresetCount; ++i) {
        QVariantMap m;
        m["label"] = tr(fruc::kPresets[i].label);
        m["value"] = fruc::kPresets[i].value;
        out.append(m);
    }
    return out;
}

// 质量档热切换（仅 VFG）：vf-command `vfg mode <low|medium|high>`——filter
// 侧下一帧检测 Mode 不一致 → 重建引擎（不重建 filter 链）。RIFE 分支无此
// 档：不生效（CLI/RPC 路径各有一致处理）。
void PlayerViewModel::setFrucQuality(int v) {
    if (!mpv_) return;
    if (!fruc::kModeSelectable) return;
    if (!fruc::isValidMode(v)) return;
    if (frucQuality_ != v) { frucQuality_ = v; emit frucQualityChanged(); }
    saveSettings("frucQuality", v);
    pushVf(frucFilterName(), "mode", fruc::modeName(v));
}

// 质量档 UI 模型（同 frucModel：label 走 tr()，context = PlayerViewModel；
// RIFE 分支该排隐藏，模型照常产出但不消费）。
QVariantList PlayerViewModel::frucQualityModel() const {
    QVariantList out;
    for (std::size_t i = 0; i < fruc::kModePresetCount; ++i) {
        QVariantMap m;
        m["label"] = tr(fruc::kModePresets[i].label);
        m["value"] = fruc::kModePresets[i].value;
        out.append(m);
    }
    return out;
}

bool PlayerViewModel::frucQualityAvailable() const { return fruc::kModeSelectable; }

// 输出帧率上限热切换（仅 VFG）：vf-command `vfg max-fps <n>`——filter 下一帧
// 直通判定重估（超过上限 → 直通，reason=max-fps；没超过就照常插帧）。
void PlayerViewModel::setFrucMaxFps(int v) {
    if (!mpv_) return;
    if (!fruc::kMaxFpsSelectable) return;
    if (!fruc::isValidMaxFps(v)) return;
    if (frucMaxFps_ != v) { frucMaxFps_ = v; emit frucMaxFpsChanged(); }
    saveSettings("frucMaxFps", v);
    pushVf(frucFilterName(), "max-fps", std::to_string(v));
}

// 上限 UI 模型（同 frucQualityModel：label 走 tr()，context = PlayerViewModel；
// RIFE 分支该排隐藏，模型照常产出但不消费）。
QVariantList PlayerViewModel::frucMaxFpsModel() const {
    QVariantList out;
    for (std::size_t i = 0; i < fruc::kMaxFpsPresetCount; ++i) {
        QVariantMap m;
        m["label"] = tr(fruc::kMaxFpsPresets[i].label);
        m["value"] = fruc::kMaxFpsPresets[i].value;
        out.append(m);
    }
    return out;
}

bool PlayerViewModel::frucMaxFpsAvailable() const { return fruc::kMaxFpsSelectable; }

void PlayerViewModel::setFrucPortraitRotate(bool v) {
    if (!mpv_) return;
    if (!fruc::kPortraitRotateSelectable) return;
    if (frucPortraitRotate_ != v) {
        frucPortraitRotate_ = v;
        emit frucPortraitRotateChanged();
    }
    saveSettings("frucPortraitRotate", v);
    pushVf(frucFilterName(), "portrait-rotate", v ? "yes" : "no");
}

bool PlayerViewModel::frucPortraitRotateAvailable() const {
    return fruc::kPortraitRotateSelectable;
}

// ── 反交错（mpv `--deinterlace` 的三态开关）────────────────────────────
// 全部实现由 mpv 输出链的 `deint` 前置节点承担（filters/f_auto_filters.c：
// 按帧的 interlaced 标志决定、按像素格式选 bwdif_cuda/bwdif_vulkan/bwdif），
// 位置在 user_filters（`--vf`，即我们的 hwup→vsr→truehdr→vfg）**之前**。
// 这里只做三件事：把模式映射成 mpv 值、下发、持久化。

int PlayerViewModel::parseDeintMode(const std::string &s) {
    if (s == "off" || s == "no")
        return 0;
    if (s == "auto")
        return 1;
    if (s == "force" || s == "yes")
        return 2;
    return -1;
}

namespace {
const char *deintMpvValue(int mode) {
    return mode == 1 ? "auto" : (mode == 2 ? "yes" : "no");
}
}  // namespace

void PlayerViewModel::initDeinterlace(int cliMode) {
    // CLI 显式指定 → 本会话以它为准（不写回 QSettings：命令行不该改持久化）；
    // 否则用持久化值（loadSettings 已夹到 0..2）。
    deintMode_.store(cliMode >= 0 ? cliMode : persistDeintMode_);
}

void PlayerViewModel::applyDeinterlace() {
    if (!mpv_) return;
    // `options/<name>` 是 mpv 暴露选项的通用属性路径（DOCS/man/input.rst
    // "options/<name> (RW)"）；deint 节点每帧 m_config_cache_update() 读它，
    // 所以切换即时生效、不重建用户滤镜链（VSR/VFG 引擎保留）。
    mpv_->commandAsync({"set", "options/deinterlace",
                        deintMpvValue(deintMode_.load()), nullptr});
}

void PlayerViewModel::setDeintMode(int mode) {
    if (mode < 0 || mode > 2) return;
    if (deintMode_.load() != mode) {
        deintMode_.store(mode);
        emit deintModeChanged();
    }
    applyDeinterlace();
    saveSettings("deintMode", mode);
}

void PlayerViewModel::setRotMode(int deg) {
    // 只接受 0/90/270（菜单三态；180 用不到——横竖互换只需要 90/270）。
    if (deg != 0 && deg != 90 && deg != 270)
        return;
    if (rotMode_.load() != deg) {
        rotMode_.store(deg);
        emit rotModeChanged();
    }
    if (mpv_) {
        if (aiAvailable_.load()) {
            // 链上恒有 @rot（angle=init）→ 运行期只改 filter 实例选项，不重建链；
            // 下一帧即按新角度转（光栅在显存里做，无下载/上传）。
            mpv_->commandAsync({"vf-command", "rot", "angle",
                                std::to_string(deg).c_str(), nullptr});
        } else {
            applyVideoRotate();
        }
    }
    saveSettings("rotMode", deg);
    updatePreviewSource();   // 缩略图也要按菜单角度转（与画面一致）
}

// ── AI 可用性（Vulkan 设备 × CUDA 设备同一性）──────────────────────────
// 超分/插帧/上变换都是 CUDA 产出 + Vulkan 零拷贝导入，**必须同一张卡**。
// 启动时用 UUID 判一次（CudaProbe），判不出来就整条链直通——多卡机器
// （笔记本 iGPU+dGPU、CUDA_VISIBLE_DEVICES 只暴露一张）宁可降级，不要黑屏。

void PlayerViewModel::initAiAvailability(bool available, const std::string &reason,
                                        const std::string &uuidHex) {
    aiUnavailableReason_ = available ? std::string() : reason;
    aiCudaUuid_ = uuidHex;
    if (aiAvailable_.load() != available) {
        aiAvailable_.store(available);
        emit aiAvailableChanged();
    }
    if (!available) {
        MLOG_WARN("AI processing unavailable: %s", reason.c_str());
        MLOG_WARN("  -> upscaling/interpolation/SDR->HDR10 are forced to passthrough for this run "
                  "(persisted settings are untouched). To use them, make Vulkan and CUDA land on "
                  "the same GPU (laptops usually need dGPU-only mode / PRIME render offload, "
                  "or drop CUDA_VISIBLE_DEVICES)");
    } else {
        MLOG_INFO("AI processing available: %s", reason.c_str());
    }
}

bool PlayerViewModel::aiAllowed(const char *what) {
    if (aiAvailable_.load()) return true;
    static bool warned = false;
    if (!warned) {
        warned = true;
        MLOG_WARN("AI unavailable (%s): ignoring subsequent %s etc. settings",
                  aiUnavailableReason_.c_str(), what);
    }
    return false;
}

// 剥离 mpv 日志消息的尾随换行与前导空格（mpv 的 log text 以 \n 结尾——
// 原样存入会让 OSD 行内嵌 \n → 行距异常/提前折行；"vsr-status:" 前缀后
// 紧跟空格——提取处 text+N 保留前导空格，拼入 OSD 状态段会与前面
// 元素（渲染分辨率）产生多余间距，见 osdTextString）
static void stripEol(std::string &s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    size_t b = s.find_first_not_of(' ');
    if (b != std::string::npos && b > 0)
        s.erase(0, b);
}

void PlayerViewModel::setFrucStatus(const std::string &s) {
    std::lock_guard<std::mutex> lk(frucStatusMtx_);
    frucStatus_ = s;
    stripEol(frucStatus_);
}

void PlayerViewModel::setVsrStatus(const std::string &s) {
    std::lock_guard<std::mutex> lk(vsrStatusMtx_);
    vsrStatus_ = s;
    stripEol(vsrStatus_);
}

void PlayerViewModel::setHdrContent(const std::string &s) {
    std::lock_guard<std::mutex> lk(hdrContentMtx_);
    hdrContent_ = s;
    stripEol(hdrContent_);
}

void PlayerViewModel::setTruehdrStatus(const std::string &s) {
    std::lock_guard<std::mutex> lk(truehdrStatusMtx_);
    truehdrStatus_ = s;
    stripEol(truehdrStatus_);
}

void PlayerViewModel::setHdrStatus(const std::string &s) {
    std::lock_guard<std::mutex> lk(hdrStatusMtx_);
    hdrStatus_ = s;
    stripEol(hdrStatus_);
}

void PlayerViewModel::setHdrOutput(const std::string &s) {
    std::lock_guard<std::mutex> lk(hdrOutputMtx_);
    hdrOutput_ = s;
    stripEol(hdrOutput_);
}

// ── Speed / window / OSD ─────────────────────────────────────────────

void PlayerViewModel::setAspect(const QString &v) {
    if (!mpv_) return;
    if (aspect_ != v) { aspect_ = v; emit aspectChanged(); }
    saveSettings("aspect", v);
    applyAspect();
}

// 画面比例下发。**3D 眼镜模式**下 UI 里的值语义是"每眼比例"（用户关心的是
// 每只眼看到的画幅），而 mpv 的 override 作用于整帧，所以要按 layout×half 换算：
//   左右·全 = R×2（每眼占帧宽一半）    左右·半 = R（合成时半幅已拉伸成整帧）
//   上下·全 = R÷2                      上下·半 = R
// 2D / 单眼模式原样下发（单眼帧已烘焙成标准画幅）。
// 换算结果变化时（进/出 3D、切布局、切全半）都要重下发 → 那几个入口都调这里。
// 片源格式自动判定的输入必须是**原生像素尺寸**（video-params/w,h）：
// 用 aspect 会被用户设的 video-aspect-override 污染（见 applyAspect 的换算）。
// 判据（与 3D 映射的语义一致）：
//   宽/高 ≥ 2.6 → 左右并排·全幅（如 3840×1080 = 3.556）
//   宽/高 ≤ 1.25 → 上下并列·全幅（如 1920×2160 = 0.889；注意 4:3 = 1.333 不会被误判）
//   其它（16:9 / 4:3 等）→ 不猜（半幅无法从尺寸区分，只能手选）
void PlayerViewModel::guessSourceFormat(int w, int h) {
    if (w <= 0 || h <= 0)
        return;
    const double a = double(w) / double(h);
    int layout = -1, half = 0;
    if (a >= 2.6)       { layout = 0; half = 0; }
    else if (a <= 1.25) { layout = 1; half = 0; }
    else return;
    // 只在判定结果与当前不同时发（避免每帧刷）
    if (layout == sourceFormatLayout_ && half == sourceFormatHalf_)
        return;
    sourceFormatLayout_ = layout;
    sourceFormatHalf_ = half;
    MLOG_INFO("source format: %dx%d (aspect %.3f) -> %s %s", w, h, a,
              layout == 0 ? "sbs" : "tab", half ? "half" : "full");
    if (sourceLayoutHint_.exchange(layout) != layout)
        emit sourceLayoutHintChanged();
}

void PlayerViewModel::applyAspect() {
    if (!mpv_) return;
    QString out = aspect_;
    const int layout = stereoLayout_.load();   // -1 = 非 3D
    const int eyeMode = eyeMode_.load();
    auto parse = [](const QString &s, double *v) {
        const QStringList parts = s.split(':');
        bool ok = false;
        if (parts.size() == 2) *v = parts[0].toDouble(&ok) / parts[1].toDouble(&ok);
        else                   *v = s.toDouble(&ok);
        return ok && *v > 0.01;
    };
    if (layout >= 0) {
        // 3D glasses: the composite maps each eye, so the whole-frame override
        // is the per-eye aspect converted by the layout/size factors.
        double v = 0;
        if (out != QLatin1String("no") && parse(out, &v)) {
            const bool half = stereoHalf_.load() != 0;
            double f = 1.0;
            if (!half) f = (layout == 0) ? 2.0 : 0.5;
            out = QString::number(v * f, 'f', 4);
        }
    } else if (eyeMode != 0) {
        // Single-eye output. CUDA (vf_eye) resizes the frame — half mode
        // physically stretches it — before the VO sees it. Without CUDA the
        // frame stays whole and the eye is selected by video-crop at the VO,
        // so the whole-frame override needed for a given per-eye aspect
        // differs between the two paths.
        const int elayout = eyeLayout_.load();
        const bool half = eyeHalf_.load() != 0;
        double v = 0;
        if (out != QLatin1String("no")) {
            if (parse(out, &v)) {
                const double f = (aiAvailable_.load() && half)
                                     ? 1.0
                                     : (elayout == 0 ? 2.0 : 0.5);
                out = QString::number(v * f, 'f', 4);
            }
        } else if (!aiAvailable_.load() && half) {
            // "no" still means the eye's natural aspect; a squeezed half-width
            // / half-height source needs the whole frame stretched to get it.
            const int w = videoWidth_.load(), h = videoHeight_.load();
            if (w > 0 && h > 0) {
                const double n = double(w) / double(h);
                const double f = (elayout == 0) ? 2.0 : 0.5;
                out = QString::number(n * f, 'f', 4);
            }
        }
    }
    if (out != aspectApplied_) {
        aspectApplied_ = out;
        MLOG_INFO("aspect: %s -> %s%s", aspect_.toStdString().c_str(),
                  out.toStdString().c_str(),
                  (layout >= 0 || eyeMode != 0) ? " (per-eye)" : "");
    }
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyStringAsync("video-aspect-override", out.toStdString());
}

void PlayerViewModel::applyVideoRotate(bool force) {
    if (!mpv_) return;
    // With CUDA the rotation goes through vf_rot inside the filter chain (so
    // VSR/VFG see the rotated frame). Without CUDA there is no equivalent
    // filter for hardware frames, so use mpv's display-level rotation — the
    // same option PreviewThumbnailer already sets for thumbnails. Re-apply on
    // every file load so the global rotation wins over any per-file state.
    const std::string want = aiAvailable_.load()
        ? std::string("no")
        : std::to_string(rotMode_.load());
    if (!force && want == videoRotateApplied_)
        return;
    videoRotateApplied_ = want;
    mpv_->setPropertyStringAsync("video-rotate", want);
}

void PlayerViewModel::applyEyeCrop(bool force) {
    if (!mpv_) return;
    std::string want;
    const int em = eyeMode_.load();
    if (!aiAvailable_.load() && em != 0) {
        const int w = videoWidth_.load(), h = videoHeight_.load();
        const bool sbs = eyeLayout_.load() == 0;
        if (w > 0 && h > 0) {
            const int cw = sbs ? std::max(1, w / 2) : w;
            const int ch = sbs ? h : std::max(1, h / 2);
            const int cx = (sbs && em == 2) ? w / 2 : 0;
            const int cy = (!sbs && em == 2) ? h / 2 : 0;
            char buf[64];
            snprintf(buf, sizeof buf, "%dx%d+%d+%d", cw, ch, cx, cy);
            want = buf;
        }
    }
    if (!force && want == eyeCropApplied_)
        return;
    eyeCropApplied_ = want;
    mpv_->setPropertyStringAsync("video-crop", want);
}

void PlayerViewModel::setSpeed(double speed) {
    if (!mpv_) return;
    if (speed < 0.1) speed = 0.1;
    if (speed > 4.0) speed = 4.0;
    if (speed_.load() != speed) { speed_.store(speed); emit speedChanged(); }
    // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
    mpv_->setPropertyDoubleAsync("speed", speed);
}

void PlayerViewModel::stepSpeed(int direction)
{
    if (direction == 0) return;
    const double delta = direction > 0 ? 0.1 : -0.1;
    setSpeed(std::round((speed_.load() + delta) * 100.0) / 100.0);
}

void PlayerViewModel::setFullscreen(bool fs) {
    if (fullscreen_ != fs) {
        fullscreen_ = fs;
        emit fullscreenChanged();
    }
}

void PlayerViewModel::toggleFullscreen() {
    setFullscreen(!fullscreen_);
}

void PlayerViewModel::setOverlaysVisible(bool v) {
    if (overlaysVisible_ != v) {
        overlaysVisible_ = v;
        emit overlaysVisibleChanged();
    }
}

void PlayerViewModel::showOsd() {
    if (osdVisible_.load()) return;
    osdVisible_.store(true);
    emit osdVisibleChanged();
    fpsTimer_.restart();       // 基准：Δt 从此刻起算
    renderFps_.store(0.0);     // 首拉取显示 0.0（不显示陈旧值）
    osdLevel_.store(true);
}

void PlayerViewModel::toggleOsd() {
    osdVisible_.store(!osdVisible_.load());
    MLOG_INFO("osd: %s (toggle)", osdVisible_.load() ? "shown" : "hidden");
    emit osdVisibleChanged();
    if (osdVisible_.load()) {
        // 打开：osd-level 由事件线程 idle 回调应用（≤100ms）；
        // 渲染帧率差值基准重置（osdTextString 首拉取时从 0 起算）
        fpsTimer_.restart();       // 基准：Δt 从此刻起算
        renderFps_.store(0.0);     // 重开后首秒显示 0.0（不显示陈旧值）
        osdLevel_.store(true);
    } else {
        osdLevel_.store(false);
    }
}

// ── Loop / playlist ──────────────────────────────────────────────────

void PlayerViewModel::setLoopMode(int m) {
    if (!mpv_ || m < 0 || m > 2) return;
    switch (m) {
    case 1:
        // async（主线程 UI 操作——同步 set 死锁风险同 FILE_LOADED 根因）
        mpv_->setPropertyStringAsync("loop-file", "inf");
        mpv_->setPropertyStringAsync("loop-playlist", "no");
        break;
    case 2:
        mpv_->setPropertyStringAsync("loop-file", "no");
        mpv_->setPropertyStringAsync("loop-playlist", "inf");
        break;
    default:
        mpv_->setPropertyStringAsync("loop-file", "no");
        mpv_->setPropertyStringAsync("loop-playlist", "no");
        break;
    }
    if (loopMode_ != m) { loopMode_ = m; emit loopModeChanged(); }
    saveSettings("loopMode", m);
}

void PlayerViewModel::toggleLoop() {
    if (!mpv_) return;
    setLoopMode((loopMode_ + 1) % 3);
}

// 播放中的控制命令一律 async：GUI 线程同步调 mpv API 会在软解 + vo=libmpv
// 时与 DR 帧分配互锁（解码线程等 GUI 服务 DR，GUI 等 core 执行命令；
// 见 path 观察器处的完整说明）。启动/idle 阶段的 loadfile（restorePlaylist*
// /resumeLastPath）保持同步——那时 core 空闲，没有解码线程在等 DR。
// 用户主动切条目（面板点击 / 上一条 / 下一条）→ 一律恢复播放：
// mpv 的 `pause` 是全局属性、跨曲目保持，不显式清掉就会"点开还是暂停"。
void PlayerViewModel::resumeFromUserOpen() {
    if (!mpv_ || startPaused_) return;
    mpv_->setPropertyFlagAsync("pause", false);
    if (!playing_) {
        playing_ = true;
        emit playingChanged();
    }
}

void PlayerViewModel::playlistNext() {
    if (!mpv_) return;
    mpv_->commandAsync({"playlist-next", nullptr});
    resumeFromUserOpen();
}

void PlayerViewModel::playlistPrev() {
    if (!mpv_) return;
    mpv_->commandAsync({"playlist-prev", nullptr});
    resumeFromUserOpen();
}

void PlayerViewModel::playlistPlayIndex(int index) {
    if (!mpv_) return;
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", index);
    mpv_->commandAsync({"playlist-play-index", buf, nullptr});
    resumeFromUserOpen();
}

// ── File ─────────────────────────────────────────────────────────────

void PlayerViewModel::loadFile(const QString &path) {
    if (!mpv_) return;
    videoInfo_ = path.section('/', -1);
    emit videoInfoChanged();
    mpv_->commandAsync({"loadfile", path.toUtf8().constData(), nullptr});
}

// ── 轨道/字幕/文件/列表管理（Task 3 计划代码；moc 要求 slot 有定义）──

void PlayerViewModel::openFiles(const QStringList &pathsIn, int mode) {
    if (!mpv_ || pathsIn.isEmpty()) return;
    QStringList paths;
    for (const QString &p : pathsIn) paths.append(toLocalPath(p));
    // 重新打开这些路径 = 重新尝试；此前的失败标记随之作废（mpv 会重新探测）。
    bool cleared = false;
    for (const QString &p : paths) cleared |= entryErrors_.remove(p);
    if (cleared) refreshPlaylistErrors();
    if (mode == 2) {   // 加载字幕
        for (const QString &p : paths) {
            mpv_->commandAsync({"sub-add", p.toUtf8().constData(), "select", nullptr});
            noteExternalSubAdded(p);   // 即时落盘（pending 暂存未回写路径）
        }
        return;
    }
    // ── 展开蓝光 ISO / BDMV 目录 ───────────────────────────────────
    // 用户 2026-10-26 定：**不特殊对待**——和普通文件一样按顺序播放（首条
    // 播放、其余排队），ISO 只是把自己展开成多个 title 条目。
    // 关键点：mpv 的 bd:// 设备来自全局选项 bluray-device（URL 里带绝对路径
    // 会被 "bd://<title>/<device>" 的解析吃掉前导斜杠），所以每条 bd://
    // 条目记下它属于哪张盘，入列前把设备切过去（命令队列有序）。
    struct Item {
        QString path;
        QString device;   // 非空 = 蓝光条目，入列前要设 bluray-device
    };
    QVector<Item> items;
    items.reserve(paths.size());
    for (const QString &p : paths) {
        if (mode != 4 && !isSubtitleFile(p) && bdisc::isBlurayPath(p)) {
            // A disc is **one of mpv's streams** (the v0.42 disc layer:
            // stream_bluray.c claims `.iso`/BDMV directories, demux_disc.c maps the
            // segments the disc declares onto a timeline). The disc's titles are not
            // playlist entries but editions of that stream (`edition-list`, picked from
            // the "Title" panel); the longest one plays by default, and whether the disc
            // boots into its own menu is decided by --disc-menu (see applyDiscOptions).
            // The client only does two things here: (1) hand the path to mpv unchanged;
            // (2) enumerate once with libbluray for logging and record the device in the
            // global bluray-device (a bare `bd://mpls/N` entry from an old snapshot
            // falls back to it). Failure does not affect playback.
            const BlurayDiscInfo info = bdisc::enumerate(p);
            if (!info.ok)
                MLOG_WARN("bluray: %s: %s (mpv will report the real error)",
                          qUtf8Printable(QFileInfo(p).fileName()),
                          qUtf8Printable(info.error));
            items.append({p, p});
            continue;
        }
        items.append({p, QString()});
    }

    // 光盘选项必须在 loadfile 之前下发（stream 打开时读取）
    applyDiscOptions();

    // 兜底：把最后一张盘设成全局 bluray-device（URL 里的设备优先，不影响正确性；
    // 但老版本持久化下来的裸 `bd://mpls/N` 条目靠它还能打开）。
    for (const Item &it : items) {
        if (it.device.isEmpty()) continue;
        mpv_->setPropertyStringAsync("bluray-device", it.device.toStdString());
    }

    bool first = true;
    for (const Item &it : items) {
        const QByteArray p = it.path.toUtf8();
        if (mode != 4 && isSubtitleFile(it.path)) {
            mpv_->commandAsync({"sub-add", p.constData(), "select", nullptr});
            noteExternalSubAdded(it.path);
            continue;   // 字幕不算"首条"，不消耗播放位
        }
        if (first && mode != 1) {
            // 记住目标（网络源失败后可"重试"）。
            pendingOpenPath_ = it.path;
            pendingOpenIsNetwork_ = it.path.contains(QStringLiteral("://"));
            // 已有画面在播 → 保持 playing（别闪卡片）；否则进入"正在打开"：
            // 卡片显示目标源名，而不是 idle 的"拖文件进来"。opening 一定会有
            // 出口——FILE_LOADED→2、END_FILE/失败→3、stop→0（不会停在 1）。
            if (fileLoaded_)
                setMediaPhase(2);
            else
                setMediaPhase(1, sourceLabel(it.path));
            mpv_->commandAsync({"loadfile", p.constData(), nullptr});
            // 打开即播（用户 2026-11-15）：菜单/拖放/URL 打开任何源都立刻播放，
            // 不沿用上一个文件的暂停态。`--pause=yes` 启动除外（显式意图）。
            if (!startPaused_) {
                mpv_->setPropertyFlagAsync("pause", false);
                if (!playing_) {
                    playing_ = true;
                    emit playingChanged();
                }
            }
        } else {
            mpv_->commandAsync({"loadfile", p.constData(), "append", nullptr});
        }
        first = false;
    }
}

/// 轨道回到"自动"（mpv 的 vid/aid = auto）：右键菜单"视频/音频 → 自动"用。
void PlayerViewModel::selectTrackAuto(const QString &type) {
    if (!mpv_) return;
    if (type == "audio")      mpv_->setPropertyStringAsync("aid", "auto");
    else if (type == "video") mpv_->setPropertyStringAsync("vid", "auto");
    saveTrackMemory();
}

void PlayerViewModel::selectTrack(const QString &type, qlonglong id) {
    if (!mpv_) return;
    if (type == "audio")      { mpv_->setPropertyInt64Async("aid", id); }
    else if (type == "video") { mpv_->setPropertyInt64Async("vid", id); }
    else if (type == "sub") {
        if (id >= 0) {
            mpv_->setPropertyInt64Async("sid", id);
            // 手动选字幕轨 = 要求显示（"清除字幕设置"已关可见性）
            if (!subVisible_) { subVisible_ = true; emit subVisibleChanged(); }
            mpv_->setPropertyFlagAsync("sub-visibility", true);
        } else {
            mpv_->setPropertyStringAsync("sid", "no");
        }
    }
    // 乐观更新 selected 标志（sub<0 = 关闭 → 全部取消）：
    // 即时落盘要求保存反映刚发生的选择——mpv 异步回写 trackList_
    // 前本地已是新状态；同时 UI 立即高亮。命令失败由观察器回写自愈。
    for (QVariant &t : trackList_) {
        QVariantMap m = t.toMap();
        if (m["type"] == type) m["selected"] = (m["id"].toLongLong() == id);
        t = m;
    }
    emit trackListChanged();
    saveTrackMemory();   // 即时落盘（按文件）
}

void PlayerViewModel::toggleSubtitles() {
    if (!mpv_) return;
    // 乐观翻转（观察器回填校正——双击连击基于本地新值计算，
    // 避免陈旧状态发送相同目标值）
    subVisible_ = !subVisible_;
    emit subVisibleChanged();
    mpv_->setPropertyFlagAsync("sub-visibility", subVisible_);
    saveTrackMemory();   // 即时落盘（按文件；subVisible_ 已乐观更新）
}

// 偏移写入 = 乐观本地值 + 500ms debounce（连点合并成一次 set_property）。
// 本地值立即更新 → 菜单上的数值/OSD 无延迟；真正写 mpv 由 flushDelayWrites()
// 在最后一次操作 500ms 后发一条（绝对赋值，终值一定正确）。
void PlayerViewModel::adjustSubDelay(double delta) {
    if (!mpv_) return;
    // 归到 1ms 网格并吸附浮点残渣：-50ms 后再 +50ms 会留下 ~1e-17 的残值，
    // 显示是 0ms 但 `!== 0` 为真 → 数值仍显示成高亮色、↺ 仍可点（2026-11-02 用户报）
    subDelay_ = std::round((subDelay_ + delta) * 1000.0) / 1000.0;
    if (std::fabs(subDelay_) < 0.0005) subDelay_ = 0.0;
    emit subDelayChanged();
    delaySubDirty_ = true;
    delaySendTimer_.start();
}

void PlayerViewModel::resetSubDelay() {
    if (!mpv_) return;
    if (subDelay_ != 0.0) { subDelay_ = 0.0; emit subDelayChanged(); }
    delaySubDirty_ = false;          // 丢弃尚未发出的累加值
    mpv_->setPropertyDoubleAsync("sub-delay", 0.0);
    saveTrackMemory();   // 即时落盘（按文件；subDelay_ 已乐观更新）
}

void PlayerViewModel::adjustAudioDelay(double delta) {
    if (!mpv_) return;
    audioDelay_ = std::round((audioDelay_ + delta) * 1000.0) / 1000.0;
    if (std::fabs(audioDelay_) < 0.0005) audioDelay_ = 0.0;
    emit audioDelayChanged();
    delayAudioDirty_ = true;
    delaySendTimer_.start();
}

void PlayerViewModel::resetAudioDelay() {
    if (!mpv_) return;
    if (audioDelay_ != 0.0) { audioDelay_ = 0.0; emit audioDelayChanged(); }
    delayAudioDirty_ = false;
    mpv_->setPropertyDoubleAsync("audio-delay", 0.0);
    saveTrackMemory();
}

/// debounce 到期：把积攒的偏移一次性写进 mpv（只写脏的那条）。
void PlayerViewModel::flushDelayWrites() {
    if (!mpv_) return;
    bool wrote = false;
    if (delaySubDirty_) {
        delaySubDirty_ = false;
        mpv_->setPropertyDoubleAsync("sub-delay", subDelay_);
        wrote = true;
    }
    if (delayAudioDirty_) {
        delayAudioDirty_ = false;
        mpv_->setPropertyDoubleAsync("audio-delay", audioDelay_);
        wrote = true;
    }
    if (wrote) saveTrackMemory();   // 落盘一次（值已乐观更新）
}

void PlayerViewModel::setEdition(int id) {
    if (!mpv_ || id < 0) return;
    // mpv performs the switch (in place for ytdl_hook's edition_is_track_mapping EDLs)
    // and `current-edition` is the single source of truth for what is really playing.
    // Deliberately no optimistic update here: a disc can refuse the switch -- it can
    // mask the "menu call" user operation, e.g. a BD-J applet that keeps the root menu
    // on screen -- and mpv then sends no current-edition notification, so an optimistic
    // write would leave the UI claiming a title that was never entered (menu hint and
    // checkmark both wrong, silently). See the disc section of AGENTS.md.
    MLOG_INFO("edition: request %d (disc=%d)", id, discSource_ ? 1 : 0);
    // A manual choice pins the stream for this file: the auto-downgrade
    // watchdog must not override it later.
    if (networkSource_) {
        manualEdition_ = id;
        if (!editionPinned_) {
            editionPinned_ = true;
            emit networkSelectionAutoChanged();
        }
        autoSwitchPending_ = -1;
        resetNetworkAutoMeasure();
        saveTrackMemory();
    }
    mpv_->setPropertyInt64Async("edition", id);
    // On a disc, setting the property jumps the disc VM *and* pins mpv's `edition`
    // option (command.c writes opts->edition_id). That pin is an absolute title index
    // and is applied to whatever disc is opened next, where it may not exist: picking
    // "Disc menu" (index 6) on a 6-title disc made the next, 5-title disc fail with
    // "Couldn't start title '6'". Clear the pin once it has done its job. The reset is
    // inert for the running disc: the option-change callback forwards it as
    // STREAM_CTRL_SET_CURRENT_TITLE((unsigned)-1), which stream_bluray rejects
    // (title >= num_titles), so the title we just jumped to keeps playing.
    // Network streams are the opposite case: there the option *is* the selection, so
    // only reset it for disc sources.
    if (discSource_)
        mpv_->setPropertyStringAsync("options/edition", "auto");
}

void PlayerViewModel::removeTrack(const QString &type, qlonglong id) {
    if (!mpv_ || id < 0 || type != "sub") return;
    const std::string sid = std::to_string(id);
    mpv_->commandAsync({"sub-remove", sid.c_str(), nullptr});
    saveTrackMemory();
}

void PlayerViewModel::playlistRemove(int index) {
    if (!mpv_) return;
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", index);
    mpv_->commandAsync({"playlist-remove", buf, nullptr});
}

// ── 当前条目：从列表移除 / 删除文件 ─────────────────────────────────
// 前进语义完全交给 mpv 的 `playlist-remove`（2026-10-23 实测）：
//  · 移除**当前**条目 → playlist_remove 把 current 指向后一条 + PT_NEXT_ENTRY，
//    mpv 自己载入下一条；
//  · `pause` 是全局属性，跨曲目保持 → 暂停状态下新条目载入但不播放
//    （time-pos 不动），符合"当前暂停时下一个不立即播放"；
//  · 没有后继且 loop-playlist=no → 列表清空（count=0 / pos=-1 /
//    idle-active=yes），即"停止并保持 idle"；
//  · loop-playlist=inf 且移除最后一个 → mpv 回到剩余第一条继续（不 idle）。
// 所以这里不需要自己判断"有没有下一条/要不要停"。

void PlayerViewModel::removeCurrentFromPlaylist() {
    if (!mpv_) return;
    // 用缓存的 playlist-pos（-1 = 无当前条目）；**不在 GUI 线程同步读**
    //（同步 mpv API 与软解 DR 帧分配互锁，见 path 观察器注释）。也不用
    // lastPath_（曲目切换期间 path 属性会被清空）。
    const int pos = playlistPos_;
    if (pos < 0) {
        MLOG_INFO("playlist: no current entry to remove");
        return;
    }
    playlistRemove(pos);
    MLOG_INFO("playlist: removed current entry %d", pos);
}

void PlayerViewModel::deleteCurrentFile() {
    // 路径同样用缓存（与 canDeleteCurrentFile_ 同源），不重读 mpv 属性。
    const QString path = deletePath_;
    if (!canDeleteCurrentFile_ || path.isEmpty()) {
        MLOG_WARN("file: delete refused (not a local writable file): %s",
                  path.isEmpty() ? "(none)" : path.toUtf8().constData());
        return;
    }
    // 移到回收站（XDG trash spec；gio 在 KDE/GNOME 都可用）。失败则**不动播放
    // 列表**——文件还在，列表条目不该凭空消失。
    QProcess proc;
    proc.start(QStringLiteral("gio"), {QStringLiteral("trash"), QStringLiteral("--"), path});
    const bool finished = proc.waitForFinished(5000);
    if (!finished || proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        MLOG_ERR("file: failed to move to trash: %s (%s)", path.toUtf8().constData(),
                 finished ? proc.readAllStandardError().constData() : "timeout");
        return;
    }
    MLOG_INFO("file: moved to trash: %s", path.toUtf8().constData());
    removeCurrentFromPlaylist();
}

void PlayerViewModel::refreshCanDeleteCurrentFile(const QString &path) {
    // path 由调用方传入（观察器的已读值 / 缓存）——本函数在 GUI 线程跑，
    // 不能同步读 mpv 属性（原因见 path 观察器处的注释）。
    bool can = false;
    // 只允许本地常规可写文件：URL/流（含 http(s)/ytdl）没有"文件"可删；
    // 相对路径（命令行 `input/foo.mkv`）按当前工作目录解析。
    if (!path.isEmpty() && !path.contains(QStringLiteral("://"))) {
        QFileInfo fi(path);
        const QFileInfo abs(fi.isAbsolute() ? path : QDir::current().absoluteFilePath(path));
        can = abs.isFile() && abs.isWritable();
    }
    deletePath_ = path;   // 与 canDeleteCurrentFile_ 同源：删除时用同一路径
    if (canDeleteCurrentFile_ != can) {
        canDeleteCurrentFile_ = can;
        MLOG_INFO("file: delete availability = %s (%s)", can ? "yes" : "no",
                  path.isEmpty() ? "(no media)" : path.toUtf8().constData());
        emit canDeleteCurrentFileChanged();
    }
}

// ── 外部字幕扫描（轨道弹窗"字幕"页签数据源）────────────────────────
// 主线程调用（文件 IO ~ms 级、低频：文件加载时）。目录全部字幕文件
// 常显（不因加载状态移除）；点击时 QML 侧对照 trackList 决定加载
//（sub-add select）或选择现有轨。优先级：
//   0 = 精确同名（video.mp4 ↔ video.srt）
//   1 = 语言后缀（video.zh.srt / video.en-US.ass——basename 前缀匹配）
//   2 = 其余按文件名
void PlayerViewModel::scanSubtitleFiles(const QString &videoPath) {
    QVariantList files;
    if (!videoPath.isEmpty()) {
        QFileInfo vi(videoPath);
        QDir dir(vi.dir());
        const QStringList exts = {"*.srt", "*.ass", "*.ssa", "*.vtt",
                                  "*.sub", "*.sbv"};
        QStringList names = dir.entryList(exts, QDir::Files, QDir::Name);
        // 优先级（单点定义，排序与条目共用；entryList Name 已排序，
        // 同级保持文件名序）：
        //   0 = 精确同名（video.mp4 ↔ video.srt）
        //   1 = 命名后缀（video.zh.srt / "video zh-cn.ass"——点或空格分隔）
        //   2 = 其余按文件名（不匹配视频名——不自动加载）
        const QString base = vi.completeBaseName();
        auto prio = [&base](const QString &n) {
            const QString stem = n.section('.', 0, -2);   // 去扩展名
            if (stem == base) return 0;
            if (stem.startsWith(base + ".") || stem.startsWith(base + " ")) return 1;
            return 2;
        };
        std::stable_sort(names.begin(), names.end(),
            [&prio](const QString &a, const QString &b) {
                int pa = prio(a), pb = prio(b);
                if (pa != pb) return pa < pb;
                return a < b;
            });
        for (const QString &n : names)
            files.append(QVariantMap{{"name", n}, {"path", dir.filePath(n)},
                                     {"prio", prio(n)}});
    }
    if (subtitleFiles_ != files) { subtitleFiles_ = files; emit subtitleFilesChanged(); }
}

// ── 轨道记忆（按文件，track-memory.json + trackMemOrder LRU）──
// 即时落盘：每个轨道设置动作（selectTrack/toggleSubtitles/
// adjustSubDelay/sub-add）完成后同步写盘——保存点在动作处乐观更新
//（selected 标志翻转 / pendingSubs_ 暂存），记忆永远反映最近一次
// 用户操作，无需等待 mpv 异步回写。内容 = 弹框全部设置项：
// aid/sid/vid 选中 + 外部字幕（subs/sel）+ subVisible + subDelay/audioDelay
// + 手动网络流 edition。
// 容量上限 10 个文件（trackMemOrder 头部 = 最近使用，超限淘汰尾部；
// 恢复即使用，同样前移）。不参与播放器全局设置的开机加载/关闭落盘
// 生命周期（loadSettings/applyPlaybackSettings/main.cpp 退出路径）。
// 恢复：文件加载完成 hook（FILE_LOADED——打开文件与播放列表选取同
// 路径），仅当该路径有记忆时生效（再次打开对应文件才恢复；含 CLI
// 显式文件）。外部字幕恢复 = sub-add（exists 对照 trackList 防重复轨）。
// 只持久化"重新可添加"的字幕来源：本地文件，或 http(s) URL。
// mpv/ytdl_hook 会为在线视频生成 edl:///memory:// 之类的临时 URL，subs 里
// 存的是**整段字幕内容**（实测一条 bilibili 记录 281 KB），既无法在下次
// 打开时复用，又把轨道记忆文件撑到几百 KB。
static bool isPersistableSubPath(const QString &p) {
    if (p.isEmpty()) return false;
    if (!p.contains(QStringLiteral("://"))) return true;
    return p.startsWith(QStringLiteral("http://")) ||
           p.startsWith(QStringLiteral("https://"));
}

// ── 轨道记忆存储（独立 JSON 文件）──────────────────────────────────
// 以前是 QSettings 的两个键（trackMem 1.2 MB）+ 每次动作 sync()：任何一次
// 配置写入都要重写整个 1.5 MB 的 INI（实测 mean 19 ms / max 88 ms），而
// GUI 线程同时是渲染线程 → 拖动滑杆/换轨时画面卡顿。改为独立小文件：
// 读取一次进内存，写入用 QSaveFile 原子替换，不触碰 app 配置。
QString PlayerViewModel::trackMemoryPath() const {
    const QString dir = QFileInfo(settings_.fileName()).absolutePath();
    return dir + QStringLiteral("/track-memory.json");
}

void PlayerViewModel::loadTrackMemory() {
    if (trackMemLoaded_) return;
    trackMemLoaded_ = true;
    bool loaded = false;
    QFile f(trackMemoryPath());
    if (f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        for (const QString &k : o.value("order").toVariant().toStringList())
            trackMemOrder_ << k;
        const QJsonObject entries = o.value("entries").toObject();
        for (auto it = entries.begin(); it != entries.end(); ++it)
            trackMem_.insert(it.key(), it.value().toObject().toVariantMap());
        loaded = true;
    }
    // 一次性迁移：旧版本存在 QSettings 里的大键（1.2 MB）→ 独立 JSON
    if (!loaded && settings_.contains("trackMem")) {
        trackMem_ = settings_.value("trackMem").toMap();
        trackMemOrder_ = settings_.value("trackMemOrder").toStringList();
        settings_.remove("trackMem");
        settings_.remove("trackMemOrder");
        settings_.sync();
        loaded = true;
        MLOG_INFO("track memory migrated to %s", qUtf8Printable(trackMemoryPath()));
    }
    // 清理：丢掉无法复用的临时字幕来源（edl:// / memory:// …）——旧版本把
    // 整段字幕内容当路径存过，单条记录曾达 281 KB。清理有变化才写回。
    bool sanitized = false;
    for (auto it = trackMem_.begin(); it != trackMem_.end(); ++it) {
        QVariantMap m = it.value().toMap();
        const QStringList before = m.value("subs").toStringList();
        QStringList subs;
        for (const QString &p : before)
            if (isPersistableSubPath(p)) subs << p;
        if (subs.isEmpty()) {
            m.remove("subs");
            m.remove("sel");
        } else {
            m["subs"] = subs;
            if (!subs.contains(m.value("sel").toString())) m.remove("sel");
        }
        if (m.value("subs").toStringList() != before) sanitized = true;
        it.value() = m;
    }
    if (loaded && sanitized) writeTrackMemory();
}

void PlayerViewModel::writeTrackMemory() {
    QJsonObject entries;
    for (auto it = trackMem_.begin(); it != trackMem_.end(); ++it)
        entries.insert(it.key(), QJsonObject::fromVariantMap(it.value().toMap()));
    QJsonObject root;
    root.insert("version", 1);
    root.insert("order", QJsonArray::fromStringList(trackMemOrder_));
    root.insert("entries", entries);
    QSaveFile f(trackMemoryPath());
    if (!f.open(QIODevice::WriteOnly)) {
        MLOG_WARN("track memory: cannot write %s", qUtf8Printable(trackMemoryPath()));
        return;
    }
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    if (!f.commit())
        MLOG_WARN("track memory: commit failed for %s", qUtf8Printable(trackMemoryPath()));
}

void PlayerViewModel::saveTrackMemory() {
    if (!settingsEnabled_ || lastPath_.isEmpty()) return;
    QVariantMap mem;
    for (const QVariant &t : trackList_) {
        const QVariantMap m = t.toMap();
        const QString type = m["type"].toString();
        const int id = m["id"].toInt();
        if (m["selected"].toBool()) {
            if (type == "audio") mem["aid"] = id;
            else if (type == "video") mem["vid"] = id;
            else if (type == "sub" && !m["external"].toBool()) mem["sid"] = id;
        }
        if (type == "sub" && m["external"].toBool()) {
            const QString f = m["filename"].toString();
            if (isPersistableSubPath(f)) {
                QStringList subs = mem["subs"].toStringList();
                subs.append(f);
                mem["subs"] = subs;
                if (m["selected"].toBool()) mem["sel"] = f;
            }
        }
    }
    // 刚 sub-add 尚未回写 trackList_ 的路径（mpv 异步，毫秒级）——
    // 并入 subs 保证即时落盘完整；trackList_ 回写后自然合并。
    // 最近一次 sub-add select 的路径即为选中（trackList_ 尚未反映）。
    for (const QString &p : pendingSubs_) {
        if (!isPersistableSubPath(p)) continue;
        QStringList subs = mem["subs"].toStringList();
        if (!subs.contains(p)) {
            subs.append(p);
            mem["subs"] = subs;
        }
    }
    if (!mem.contains("sel") && !pendingSubs_.isEmpty())
        mem["sel"] = pendingSubs_.constLast();
    // Subtitle/audio delay and subtitle visibility (all per-file).
    mem["subDelay"] = subDelay_;
    mem["audioDelay"] = audioDelay_;
    mem["subVisible"] = subVisible_;
    // Only a manual network-stream pick is remembered. Auto-selected streams
    // stay auto, and disc titles follow the disc-menu boot policy.
    if (networkSource_ && manualEdition_ >= 0)
        mem["edition"] = manualEdition_;
    // LRU：trackMem 按 path 键存内容；trackMemOrder 记录访问序
    //（头部 = 最近使用）。超上限（10）淘汰最久未用。
    loadTrackMemory();
    QVariantMap all = trackMem_;
    QStringList order = trackMemOrder_;
    all[lastPath_] = mem;
    order.removeAll(lastPath_);
    order.prepend(lastPath_);
    constexpr int kMaxTrackMemFiles = 10;
    while (order.size() > kMaxTrackMemFiles)
        all.remove(order.takeLast());
    // 兜底：order 未覆盖的历史残留键（LRU 引入前的旧数据）一并淘汰，
    // 保证 map 规模与 order 一致（≤10）。
    for (auto it = all.begin(); it != all.end();) {
        if (!order.contains(it.key())) it = all.erase(it);
        else ++it;
    }
    trackMem_ = all;
    trackMemOrder_ = order;
    writeTrackMemory();   // 独立小文件，原子写；不再触碰 app 配置
}

void PlayerViewModel::restoreTrackMemory(const QString &path) {
    if (!mpv_ || path.isEmpty() || !settingsEnabled_) return;
    loadTrackMemory();
    const QVariantMap mem = trackMem_.value(path).toMap();
    if (mem.isEmpty()) {   // 无记忆 → 自动字幕策略（locale > 英文 > 目录匹配文件 > 不显示）
        autoSelectSubtitle();
        return;
    }
    // 恢复即使用：LRU 顺序前移（头部 = 最近使用）
    QStringList order = trackMemOrder_;
    order.removeAll(path);
    order.prepend(path);
    trackMemOrder_ = order;
    writeTrackMemory();
    // 轨道选择（FILE_LOADED 后 track-list 已填充，设置 aid/sid/vid 生效）。
    // 一律 async（2026-08-10 卡死根因）：本函数在主线程（FILE_LOADED
    // 事件处理）执行——同步 set_property 的 mp_dispatch_lock 会等
    // dispatch 队列清空，而队列里可能有 decode 的 DR 帧分配任务
    //（等 GUI 处理）→ 互等死锁（启动即卡，core dump 实证，见
    // onFileLoadedFromEventThread）。async 投递不阻塞、不拿 core lock。
    if (mem.contains("aid"))
        mpv_->setPropertyStringAsync("aid", std::to_string(mem["aid"].toInt()));
    if (mem.contains("vid"))
        mpv_->setPropertyStringAsync("vid", std::to_string(mem["vid"].toInt()));
    if (mem.contains("sid"))
        mpv_->setPropertyStringAsync("sid", std::to_string(mem["sid"].toInt()));
    // 字幕偏移
    if (mem.contains("subDelay"))
        mpv_->setPropertyDoubleAsync("sub-delay", mem["subDelay"].toDouble());
    if (mem.contains("audioDelay"))
        mpv_->setPropertyDoubleAsync("audio-delay", mem["audioDelay"].toDouble());
    // 外部字幕（external 轨随文件切换被 mpv 清除，须重新 sub-add）
    const QStringList subs = mem["subs"].toStringList();
    const QString sel = mem["sel"].toString();
    for (const QString &p : subs) {
        if (p.isEmpty()) continue;
        bool exists = false;
        for (const QVariant &t : trackList_) {
            const QVariantMap m = t.toMap();
            if (m["type"] == "sub" && m["external"].toBool() &&
                m["filename"].toString() == p) { exists = true; break; }
        }
        if (exists) continue;
        // mpv_command_async 返回前复制参数（client.c mp_input_parse_cmd_strv）
        if (p == sel)
            mpv_->commandAsync({"sub-add", p.toUtf8().constData(), "select", nullptr});
        else
            mpv_->commandAsync({"sub-add", p.toUtf8().constData(), nullptr});
    }
    // Manual network-stream choice (per file). Restored before the auto
    // subtitle fallback so the stream pin and subtitle selection stay
    // independent; `editionPinned_` also makes the UI show the chosen stream
    // instead of "Automatic".
    if (networkSource_ && mem.contains("edition")) {
        const int edition = mem["edition"].toInt();
        if (edition >= 0) {
            manualEdition_ = edition;
            if (!editionPinned_) {
                editionPinned_ = true;
                emit networkSelectionAutoChanged();
            }
            mpv_->setPropertyInt64Async("edition", edition);
        }
    }
    // If the entry only contains edition/delay/visibility (no track pick),
    // still run the normal automatic subtitle policy.
    const bool hasTrackSelection = mem.contains("aid") || mem.contains("vid") ||
                                   mem.contains("sid") || mem.contains("subs") ||
                                   mem.contains("sel");
    if (!hasTrackSelection)
        autoSelectSubtitle();
    // Subtitle visibility is per-file too. Apply it last so it wins over the
    // automatic selection above (a remembered "off" must stay off).
    if (mem.contains("subVisible")) {
        const bool visible = mem["subVisible"].toBool();
        if (subVisible_ != visible) {
            subVisible_ = visible;
            emit subVisibleChanged();
        }
        mpv_->setPropertyFlagAsync("sub-visibility", visible);
    }
}

// ── 字幕自动选择（无记忆加载时，restoreTrackMemory 无记忆分支）──
// 策略（用户定义，2026-08-06）：
//   1. 内置字幕轨按 locale 匹配（系统语言前 2 字母 vs 轨 lang）
//   2. locale 无匹配 → 英文轨
//   3. 无内置匹配 → 目录匹配视频文件名的字幕文件（prio ≤ 1：
//      精确同名 / 点或空格分隔的命名后缀）→ sub-add select
//   4. 其他 → 不显示字幕（sid no，无轨被选）
void PlayerViewModel::autoSelectSubtitle() {
    if (!mpv_) return;
    // 1/2) 内置字幕轨：locale > 英文
    QString sys = QLocale::system().name();
    if (sys.size() >= 2) sys = sys.left(2).toLower();
    int best = -1;
    for (const QVariant &t : trackList_) {
        const QVariantMap m = t.toMap();
        if (m["type"] != "sub" || m["external"].toBool()) continue;
        if (m["lang"].toString().left(2).toLower() == sys) { best = m["id"].toInt(); break; }
    }
    if (best < 0) {
        for (const QVariant &t : trackList_) {
            const QVariantMap m = t.toMap();
            if (m["type"] != "sub" || m["external"].toBool()) continue;
            if (m["lang"].toString().left(2).toLower() == "en") { best = m["id"].toInt(); break; }
        }
    }
    if (best >= 0) { mpv_->setPropertyStringAsync("sid", std::to_string(best)); return; }
    // 3) 目录匹配字幕文件（只取匹配视频名的 prio ≤ 1）
    for (const QVariant &f : subtitleFiles_) {
        const QVariantMap m = f.toMap();
        if (m["prio"].toInt() > 1) continue;
        const QString p = m["path"].toString();
        mpv_->commandAsync({"sub-add", p.toUtf8().constData(), "select", nullptr});
        noteExternalSubAdded(p);
        return;
    }
    // 4) 其他 → 不显示字幕
    mpv_->setPropertyStringAsync("sid", "no");
}

void PlayerViewModel::noteExternalSubAdded(const QString &path) {
    // sub-add 是异步命令——trackList_ 回写前即时落盘须暂存该路径，
    // 保存时并入 subs；trackList_ 回写后自然合并，不会重复。
    if (!pendingSubs_.contains(path))
        pendingSubs_.append(path);
    saveTrackMemory();
}

void PlayerViewModel::clearSubtitleMemory() {
    if (!settingsEnabled_ || lastPath_.isEmpty()) return;
    loadTrackMemory();
    QVariantMap mem = trackMem_.value(lastPath_).toMap();
    if (!mem.isEmpty()) {
        // 只清除字幕相关项（音轨/视频轨记忆保留）
        mem.remove("sid");
        mem.remove("subs");
        mem.remove("sel");
        mem.remove("subVisible");
        mem.remove("subDelay");
        if (mem.isEmpty()) {
            // 字幕项全清 → 条目整体删除（trackMemOrder 同步移除，避免
            // 空条目残留在 LRU 序里）
            trackMem_.remove(lastPath_);
            trackMemOrder_.removeAll(lastPath_);
        } else {
            trackMem_[lastPath_] = mem;
        }
        writeTrackMemory();
    }
    // ── 运行时清除：当前播放的字幕设置同步重置为默认 ────────────
    // 全部外部字幕轨移除（sub-remove 按轨 id）+ 字幕轨关闭 +
    // 偏移归零 + 可见性恢复默认。异步命令，乐观更新本地状态。
    for (const QVariant &t : trackList_) {
        const QVariantMap m = t.toMap();
        if (m["type"] == "sub" && m["external"].toBool())
            mpv_->commandAsync({"sub-remove",
                                std::to_string(m["id"].toInt()).c_str(), nullptr});
    }
    pendingSubs_.clear();   // 尚未回写 trackList_ 的外部字幕路径一并作废
    mpv_->setPropertyStringAsync("sid", "no");
    // 清除设置即代表不显示字幕（可见性关闭；用户手动选字幕轨时恢复）
    if (subVisible_) { subVisible_ = false; emit subVisibleChanged(); }
    mpv_->setPropertyFlagAsync("sub-visibility", false);
    if (subDelay_ != 0.0) { subDelay_ = 0.0; emit subDelayChanged(); }
    mpv_->setPropertyDoubleAsync("sub-delay", 0.0);
}

void PlayerViewModel::playlistClear() {
    if (!mpv_) return;
    // ⚠ mpv 的 `playlist-clear` **保留当前播放项**（command.c: "Supposed to
    // clear the playlist, except the currently played item"）——那不是"清空"
    // 的语义。先 clear（其余条目删掉、当前项归位 index 0），再移除它 →
    // 真正清空 + 停止（idle）；配合"列表变空 → 忘掉 lastPath_"避免点播放复活。
    mpv_->commandAsync({"playlist-clear", nullptr});
    mpv_->commandAsync({"playlist-remove", "0", nullptr});
    // 列表清空 → 失败标记一并作废（条目已不存在）
    if (!entryErrors_.isEmpty()) {
        entryErrors_.clear();
        refreshPlaylistErrors();
    }
}

void PlayerViewModel::screenshot() {
    if (!mpv_) return;
    mpv_->commandAsync({"screenshot", nullptr});
}

// ── vf string ────────────────────────────────────────────────────────

std::string PlayerViewModel::vfOption() const {
    // AI 不可用（Vulkan 设备没有匹配的 CUDA 设备）→ 不插任何 VFX 滤镜。
    // 注意连 hwup 也不能留：它会在"另一张卡"上建 CUDA 上下文并输出 CUDA 帧，
    // 交给本卡的 VO 导入只会黑屏（这正是 issue #25 / 笔记本核显场景的形态）。
    //
    // 例外：Dolby Vision 的 reshape 是**纯色彩处理**，与 AI 无关。没有 CUDA
    // 时用 vf_dovi（软件实现，非 DV 帧直通）补上，否则 vo_gpu 收到 IPT 原始
    // 码值会整体偏色。它是 sw-only 滤镜，mpv 会自动把硬解帧下载下来——硬解
    // 保留，只是多一次显存→内存拷贝。
    if (!aiAvailable_.load())
        return std::string("@dovi:dovi");
    // 链序（编译期后端分支，见 FrucBackend.h）：
    //   VFG：decode → hwup（SW→HW 一致化）→ vsr（超分）→ vfg（插帧）→ VO
    //        为默认（--fruc-order post）；pre 时 vfg 在 vsr 之前处理。
    //   RIFE：decode → hwup → rife（插帧，源分辨率）→ vsr（超分）→ VO，
    //        固定不变（rife 目标语义：2/3/4 = 倍率（benchmark 强制，
    //        决定 decide_mode 的 benchmark 分支）；off/40/48/60 = 目标
    //        帧率（正常模式，按用户设置执行——性能自动降级已移除））。
    // hwup 使插帧/超分只处理 CUDA 帧（软解输入也走 HW 路径）。
    // scale: OPT_FLOAT 仅 strtod——"auto"/"off"/"4/3" 必须换算为数字
    double s = scale_.load();
    std::string scaleOpt;
    if (s == -1)         scaleOpt = "-1";
    else if (s == 0)     scaleOpt = "0";
    else if (fabs(s - 4.0 / 3.0) < 0.01) scaleOpt = "1.3333";
    else { char buf[16]; snprintf(buf, sizeof buf, "%g", s); scaleOpt = buf; }
    // hwup 按 UUID 选 CUDA 设备：多卡机器（双 N 卡 / CUDA_VISIBLE_DEVICES
    // 重映射）上 CUDA 索引顺序与 Vulkan 枚举顺序无关，靠 0 号会选错卡 →
    // 下游把"另一张卡"的 CUDA 帧交给本卡 VO → 黑屏。
    const std::string hwup = aiCudaUuid_.empty()
                                 ? std::string("@hwup:hwup")
                                 : ("@hwup:hwup=cuda-uuid=" + aiCudaUuid_);
    // 旋转（CUDA 零拷贝）：hwup 之后、vsr/vfg 之前。链上恒有（angle=0
    // =直通），运行期 vf-command 只改实例选项、不重建链。
    // 单眼输出（CUDA 零拷贝）：hwup 之后、rot/vsr 之前 —— 先把帧裁成一只眼，
    // 下游（rot/vsr/truehdr/vfg/VO）就都按普通 2D 单眼帧工作（VSR auto 自然也按
    // 单眼画幅算）。eye=off 时直通。布局/全半进链串，链重建后自动恢复。
    static const char *kEyeNames[] = {"off", "left", "right"};
    static const char *kLayoutNames[] = {"sbs", "tab"};
    const int eyeModeNow = eyeMode_.load();
    const std::string eye = std::string("@eye:eye:mode=")
                          + kEyeNames[eyeModeNow < 0 || eyeModeNow > 2 ? 0 : eyeModeNow]
                          + ":layout=" + kLayoutNames[eyeLayout_.load() ? 1 : 0]
                          + ":half=" + std::to_string(eyeHalf_.load() ? 1 : 0);
    const std::string rot = "@rot:rot=angle=" + std::to_string(rotMode_.load());
    // stereo-layout/-half 进链串：3D 每眼映射要能在**链重建后自动恢复**
    //（解码器软硬切换、格式变化都会重建用户滤镜链，只靠 vf-command 会被抹掉
    // ——2026-10-26 实测：手动推过的倍率在链重建后回到 2D 公式）。
    const std::string vsr = "@vsr:vsr:scale=" + scaleOpt
                          + ":denoise=" + denoiseString()
                          + ":quality=" + qualityString()
                          + ":stereo-layout=" + std::to_string(stereoLayout_.load())
                          + ":stereo-half=" + std::to_string(stereoHalf_.load());
    const int fruc = frucFps_.load();
    // SDR→HDR10 上变换（VFX TrueHDR）：**恒在 vsr 之后**（方案 §8.1：VSR 输入
    // 保持今天的 SDR 分布不变）。链串里恒 `enable=no`——实际状态由 HDR 策略经
    // `vf-command truehdr enable|luminance` 运行期下发（单一事实源）。
    // ⚠ enable 是 OPT_BOOL：**只认 yes/no**（"0"/"1" 会让整条 vf 选项解析失败
    // → 链上所有滤镜都不生效，实测）。
    // 峰值取"生效值"（覆盖开关打开时是用户值，否则面板自动值/默认 650）；
    // 显示信息到达后策略会经 vf-command 纠正。参数里只有 luminance 进链串
    //（其余 5 项由 syncVfOptions 重放，链串默认值 = SDK 默认）。
    const std::string up = "@truehdr:truehdr:enable=no:luminance="
                         + std::to_string(effectiveUpHdrLuminance());
#ifdef FRUC_BACKEND_VFG
    // VFG 倍率语义：fps=off|2|3|4 直通/整数倍率；mode 恒发显式值
    // low|medium|high（默认 medium——依据见 FrucBackend.h kModeDefault；
    // 滤镜的 auto 仅作兜底，客户端不再发送）。max-fps = 输出帧率上限
    //（48|60|120，默认 120）：k×src_fps 超过它 → 滤镜直通。
    const std::string vfg = std::string("@") + frucFilterName() + ":" + frucFilterName()
                          + ":fps=" + (fruc > 0 ? std::to_string(fruc) : "off")
                          + ":mode=" + fruc::modeName(frucQuality_.load())
                          + ":max-fps=" + std::to_string(frucMaxFps_.load())
                          + ":portrait-rotate="
                          + (frucPortraitRotate_.load() ? "yes" : "no");
    if (frucOrderPre()) {
        // pre 序下"vsr 之后"= 链尾 = 按输出帧计费（k× 成本）→ 本轮不支持
        // （方案 §8.1）：不插入，日志一次。策略侧同步关掉上变换
        //（initTrueHdr → hdr::setUpconvertInChain），OSD 不会声称在跑。
        static bool pre_warned = false;
        if (!pre_warned) {
            pre_warned = true;
            fprintf(stderr, "[truehdr] upconversion is not supported with --fruc-order pre "
                            "(design §8.1); the truehdr filter is not inserted in this order\n");
        }
        return hwup + "," + eye + "," + rot + "," + vfg + "," + vsr;
    }
    return hwup + "," + eye + "," + rot + "," + vsr + "," + up + "," + vfg;
#else
    std::string vf = hwup + "," + eye + "," + rot + ",";
    if (fruc == 2 || fruc == 3 || fruc == 4) {
        vf += std::string("@") + frucFilterName() + ":" + frucFilterName()
            + ":fps=off:scale=" + std::to_string(fruc) + ",";
    } else if (fruc > 0) {
        vf += std::string("@") + frucFilterName() + ":" + frucFilterName()
            + ":fps=" + std::to_string(fruc) + ":scale=off,";
    } else {
        vf += std::string("@") + frucFilterName() + ":" + frucFilterName()
            + ":fps=off:scale=off,";
    }
    // RIFE 后端：链序 hwup → rife → vsr（rife 在源分辨率），上变换插链尾
    //（= vsr 之后，与 VFG post 序同语义）。
    vf += vsr + "," + up;
    return vf;
#endif
}

std::string PlayerViewModel::scaleString() const { return scaleStr(); }
std::string PlayerViewModel::qualityString() const { return qualityStr(); }
std::string PlayerViewModel::denoiseString() const { return denoiseStr(); }

std::string PlayerViewModel::scaleStr() const {
    double s = scale_.load();
    if (s == -1) return "off";
    if (s == 0)  return "auto";
    if (fabs(s - 4.0 / 3.0) < 0.01) return "4/3";   // filter parse 认识
    if (fabs(s - 1.5) < 0.01) return "1.5";
    char buf[16];
    snprintf(buf, sizeof buf, "%g", s);
    return buf;
}

std::string PlayerViewModel::qualityStr() const {
    switch (quality_) {
    case 1: return "low";
    case 2: return "medium";
    case 4: return "ultra";
    default: return "high";
    }
}

std::string PlayerViewModel::denoiseStr() const {
    switch (denoise_) {
    case 8:  return "low";
    case 9:  return "medium";
    case 10: return "high";
    case 11: return "ultra";
    default: return "off";
    }
}

// ── per-file vf chain: Dolby Vision ──────────────────────────────────

std::optional<std::string> PlayerViewModel::vfChainForPreloadedFile() {
    if (!mpv_) return std::nullopt;
    // With CUDA the chain is content-independent: the DV reshape is part of the
    // YUV->RGB pass in vf_vsr (and hwup handles software-decoded frames), so the
    // chain configured at startup stays.
    if (aiAvailable_.load()) return std::nullopt;

    // on_preloaded runs after the tracks are added (so the container's DV config
    // is parsed) and before the first frame.
    const int dvProfile = dovi::profileFromMpv(mpv_->handle());
    if (dvProfile <= 0) {
        // Nothing to reshape. Clearing the chain is not cosmetic: a software
        // filter in the chain makes mpv download every hardware-decoded frame,
        // which would cost the zero-copy path on machines that do have hwdec.
        MLOG_VERBOSE("dovi: no Dolby Vision metadata, vf chain cleared");
        return std::string();
    }

    // Escape hatch for comparing the three paths on one machine:
    // VSR_DOVI_CHAIN=vk|lavfi|cpu.
    const char *chain_env = getenv("VSR_DOVI_CHAIN");
    if (chain_env && *chain_env) {
        if (!strcmp(chain_env, "cpu")) {
            MLOG_INFO("dovi: software reshape (vf_dovi) forced by VSR_DOVI_CHAIN");
            return std::string("@dovi:dovi");
        }
        if (!strcmp(chain_env, "lavfi") && dovi::gpuChainAvailable()) {
            MLOG_INFO("dovi: GPU reshape (lavfi) forced by VSR_DOVI_CHAIN");
            return std::string(dovi::gpuChain());
        }
    }

    // Preferred: our own Vulkan filter. The frame never leaves the GPU — the
    // reshape runs on a private Vulkan device and the result is exported as a
    // DMA-BUF that the VO imports directly (no download + re-upload).
    if (dovi::vkChainAvailable()) {
        MLOG_INFO("dovi: GPU reshape (vf_dovi_vk, DMA-BUF output, profile %d)",
                  dvProfile);
        // Upload first so the reshape always sees the same kind of frame
        // (published DMA-BUF) whether the file was decoded in software or by
        // the hardware decoder.
        return dovi::vkUpChain(aiCudaUuid_) + dovi::vkChain(aiCudaUuid_, dvProfile);
    }
    if (dovi::gpuChainAvailable()) {
        MLOG_INFO("dovi: GPU reshape (FFmpeg libplacebo filter)");
        return std::string(dovi::gpuChain());
    }
    MLOG_INFO("dovi: software reshape (vf_dovi)");
    return std::string("@dovi:dovi");
}

void PlayerViewModel::pushVf(const char *filter, const char *param,
                             const std::string &value) {
    if (!mpv_) return;
    // label 无 @ 前缀——mpv 的 filter label 匹配不含 @（实测 "@vsr" 不
    // 匹配；RpcServer 的 vf-command 同用法）。命令在调用时同步复制，
    // 无需保活。
    mpv_->commandAsync({"vf-command", filter, param, value.c_str(), nullptr});
}

// FRUC 滤镜名的单一出口（其余地方一律经此取用，见 FrucBackend.h）。
const char *PlayerViewModel::frucFilterName() const { return fruc::kFilterName; }

void PlayerViewModel::setUpconvert(bool on, float autoNit, float effectiveNit) {
    // 口径全部来自 HdrOutput（策略单一事实源）：
    //   autoNit      = 面板物理峰值（合成器 preferred maxLuma；OSD 显示用）
    //   effectiveNit = 实际生效峰值（覆盖开关打开时是用户值，否则 = autoNit）
    // 这里再兜一次区间，避免非法值把 vf-command 顶掉。
    using namespace truehdr_params;
    if (!(autoNit >= kLuminanceMin && autoNit <= kLuminanceMax))
        autoNit = (float)kLuminanceDefault;
    if (!(effectiveNit >= kLuminanceMin && effectiveNit <= kLuminanceMax))
        effectiveNit = autoNit;

    bool changed = false;
    if (on != upconvertOn_.load()) {
        upconvertOn_ = on;
        changed = true;
        emit upHdrEffectiveChanged();
    }
    if (fabsf(autoNit - upHdrAutoNits_) >= 0.5f) {
        upHdrAutoNits_ = autoNit;
        changed = true;
        emit upHdrAutoLuminanceChanged();
    }
    if (fabsf(effectiveNit - upHdrEffectiveNits_) >= 0.5f) {
        upHdrEffectiveNits_ = effectiveNit;
        changed = true;
    }
    if (!changed)
        return;   // 幂等（策略重算会反复触发）

    MLOG_INFO("truehdr: upconversion %s (panel peak %.0f nit, effective peak %.0f nit)",
              on ? "on" : "off", (double)autoNit, (double)effectiveNit);
    // 链上恒有 truehdr 滤镜（vfOption 里 enable=no 占位）→ 运行期开关只改
    // filter 实例选项，不重建链；引擎按需 lazy init（首帧 ~120ms）。
    pushVf("truehdr", "enable", on ? "1" : "0");
    pushVf("truehdr", "luminance", std::to_string((int)lroundf(effectiveNit)));
}

// ── TrueHDR 参数：UI/RPC 入口 + 下发 + 持久化 ─────────────────────────────

int PlayerViewModel::effectiveUpHdrLuminance() const {
    return (int)lroundf(upHdrEffectiveNits_);
}

QVariantMap PlayerViewModel::upHdrLimits() const {
    using namespace truehdr_params;
    QVariantMap m;
    m["lumMin"] = kLuminanceMin;   m["lumMax"] = kLuminanceMax;
    m["lumDef"] = kLuminanceDefault;
    m["satMin"] = kSaturationMin;  m["satMax"] = kSaturationMax;
    m["satDef"] = kSaturationDefault;
    m["conMin"] = kContrastMin;    m["conMax"] = kContrastMax;
    m["conDef"] = kContrastDefault;
    m["mgMin"]  = kMiddleGrayMin;  m["mgMax"]  = kMiddleGrayMax;
    m["mgDef"]  = kMiddleGrayDefault;
    return m;
}

void PlayerViewModel::pushTrueHdrParams() {
    if (!mpv_) return;
    pushVf("truehdr", "saturation", std::to_string(upHdrSaturation_));
    pushVf("truehdr", "contrast", std::to_string(upHdrContrast_));
    pushVf("truehdr", "middle-gray", std::to_string(upHdrMiddleGray_));
    // UI 语义"抗色带开" = SDK `DebandingOff` 0（反相；默认开，铁律 6）
    pushVf("truehdr", "debanding-off", upHdrDebanding_ ? "0" : "1");
    pushVf("truehdr", "luminance", std::to_string(effectiveUpHdrLuminance()));
}

void PlayerViewModel::initTrueHdr() {
    upHdrEnabled_ = persistUpHdrEnabled_;
    upHdrLumOverride_ = persistUpHdrLumOverride_;
    upHdrLuminance_ = persistUpHdrLuminance_;
    upHdrSaturation_ = persistUpHdrSaturation_;
    upHdrContrast_ = persistUpHdrContrast_;
    upHdrMiddleGray_ = persistUpHdrMiddleGray_;
    upHdrDebanding_ = persistUpHdrDebanding_;
    // 显示信息还没到 → 生效值先按"覆盖打开就用用户值，否则 SDK 默认 650"，
    // 策略随后经 setUpconvert 回调纠正为面板峰值。
    upHdrEffectiveNits_ = upHdrLumOverride_ ? (float)upHdrLuminance_
                                            : (float)truehdr_params::kLuminanceDefault;
    // 通知策略（opt-in + 峰值覆盖 + 链上是否有滤镜）：installPolicy 之前调用
    // 只是存值；策略首次 reevaluate 会用到，之后每次变化都会重新决策 + 回调解钩子。
    // `--fruc-order pre`（仅 VFG 可选）下 vfOption() 不插 truehdr（方案 §8.1）→
    // 上变换不可能发生，OSD 的内容标记必须跟着关掉（否则声称 SDR → HDR10 却
    // 没有帧被处理）。frucOrderPre 只由 CLI 决定，此刻已是终值。
    hdr::setUpconvertInChain(!frucOrderPre());
    hdr::setUpconvertOptIn(upHdrEnabled_.load());
    hdr::setUpconvertLuminanceOverride(upHdrLumOverride_, upHdrLuminance_);
    MLOG_INFO("truehdr: params = %s, saturation=%d contrast=%d middle-gray=%d "
              "debanding=%s, peak=%s", upHdrEnabled_.load() ? "on" : "off",
              upHdrSaturation_, upHdrContrast_, upHdrMiddleGray_,
              upHdrDebanding_ ? "on" : "off(diagnostic)",
              upHdrLumOverride_ ? "user override" : "auto (panel)");
}

void PlayerViewModel::persistUpHdrParams() {
    saveSettings("upHdrLuminance", upHdrLuminance_);
    saveSettings("upHdrSaturation", upHdrSaturation_);
    saveSettings("upHdrContrast", upHdrContrast_);
    saveSettings("upHdrMiddleGray", upHdrMiddleGray_);
}

void PlayerViewModel::setUpHdrEnabled(bool on) {
    if (on && !aiAllowed("truehdr")) return;
    if (upHdrEnabled_.load() == on) return;
    upHdrEnabled_ = on;
    emit upHdrEnabledChanged();
    saveSettings("upHdrEnabled", on);
    MLOG_INFO("truehdr: user switch -> %s", on ? "on" : "off");
    // 策略重算 → 目标模式可能随之切换（SDR 内容 × HDR 屏 × opt-in → Hdr10），
    // 最终 enable 由策略回调 setUpconvert 下发。
    hdr::setUpconvertOptIn(on);
}

void PlayerViewModel::setUpHdrLuminanceOverride(bool on) {
    if (upHdrLumOverride_ == on) return;
    upHdrLumOverride_ = on;
    // 打开覆盖时把滑块**种子**成当前自动值：避免"一开覆盖画面就跳"
    //（用户拖动前不改变生效值）。
    if (on && upHdrAutoNits_ >= truehdr_params::kLuminanceMin)
        upHdrLuminance_ = (int)lroundf(upHdrAutoNits_);
    emit upHdrLuminanceOverrideChanged();
    emit upHdrLuminanceChanged();
    saveSettings("upHdrLumOverride", on);
    saveSettings("upHdrLuminance", upHdrLuminance_);
    // 声明里的内容峰值也要跟着变（HdrOutput 单一事实源）→ 它会回调钩子
    hdr::setUpconvertLuminanceOverride(on, upHdrLuminance_);
}

void PlayerViewModel::setUpHdrLuminance(int nits) {
    using namespace truehdr_params;
    nits = clampInt(nits, kLuminanceMin, kLuminanceMax);
    if (upHdrLuminance_ == nits) return;
    upHdrLuminance_ = nits;
    emit upHdrLuminanceChanged();
    if (!upHdrLumOverride_) return;   // 覆盖关：值只暂存，不生效（也不下发）
    hdr::setUpconvertLuminanceOverride(true, nits);
}

void PlayerViewModel::setUpHdrSaturation(int v) {
    using namespace truehdr_params;
    v = clampInt(v, kSaturationMin, kSaturationMax);
    if (upHdrSaturation_ == v) return;
    upHdrSaturation_ = v;
    emit upHdrSaturationChanged();
    pushVf("truehdr", "saturation", std::to_string(v));
}

void PlayerViewModel::setUpHdrContrast(int v) {
    using namespace truehdr_params;
    v = clampInt(v, kContrastMin, kContrastMax);
    if (upHdrContrast_ == v) return;
    upHdrContrast_ = v;
    emit upHdrContrastChanged();
    pushVf("truehdr", "contrast", std::to_string(v));
}

void PlayerViewModel::setUpHdrMiddleGray(int v) {
    using namespace truehdr_params;
    v = clampInt(v, kMiddleGrayMin, kMiddleGrayMax);
    if (upHdrMiddleGray_ == v) return;
    upHdrMiddleGray_ = v;
    emit upHdrMiddleGrayChanged();
    pushVf("truehdr", "middle-gray", std::to_string(v));
}

void PlayerViewModel::setUpHdrDebanding(bool on) {
    if (upHdrDebanding_ == on) return;
    upHdrDebanding_ = on;
    emit upHdrDebandingChanged();
    saveSettings("upHdrDebanding", on);
    MLOG_INFO("truehdr: debanding -> %s (on by default; disabling exposes banding on "
              "affected shots; engine cost is roughly 1.6-4.3x)", on ? "on" : "off");
    pushVf("truehdr", "debanding-off", on ? "0" : "1");
}

void PlayerViewModel::replayStereoMap() {
    if (!mpv_ || !aiAvailable_.load()) return;
    const int l = stereoLayout_.load();
    pushVf("vsr", "stereo",
           l < 0 ? "off"
                 : std::string(l ? "tab " : "sbs ")
                       + (stereoHalf_.load() ? "half" : "full"));
    // 单眼输出同样要重放（链重建会把运行期 vf-command 全部抹掉）
    static const char *kNames[] = {"off", "left", "right"};
    const int em = eyeMode_.load();
    pushVf("eye", "eye", kNames[em < 0 || em > 2 ? 0 : em]);
    pushVf("eye", "eye",
           std::string("stereo ") + (eyeLayout_.load() ? "tab " : "sbs ")
                 + (eyeHalf_.load() ? "half" : "full"));
}

void PlayerViewModel::setStereoMap(bool active, int layout, int half) {
    const int nl = active ? (layout == 1 ? 1 : 0) : -1;
    const int nh = half ? 1 : 0;
    const int old = stereoLayout_.exchange(nl);
    const int oldHalf = stereoHalf_.exchange(nh);
    if (old == nl && oldHalf == nh) return;
    // 预览的单眼裁剪只依赖 layout/half（与 AI 可用性无关）——放在下面
    // 两个早退（无 mpv / 无 AI）之前。
    updatePreviewSource();
    if (!mpv_) return;
    applyAspect();   // 3D 的每眼比例换算因子随 layout/half/active 变化
    if (!aiAvailable_.load()) return;   // 链上没插 vsr，vf-command 无处可发
    // 3D：auto 倍率按"单眼视口 vs 单眼源像素"算（见 vf_vsr compute_adaptive_scale）
    pushVf("vsr", "stereo",
           nl < 0 ? "off"
                  : std::string(nl ? "tab " : "sbs ") + (nh ? "half" : "full"));
}

void PlayerViewModel::setEyeState(int mode, int layout, int half) {
    const int nm = (mode < 0 || mode > 2) ? 0 : mode;
    // layout/half < 0 = 保持当前源格式（RPC/菜单只改眼别时不必重复传布局）
    const int nl = (layout < 0) ? eyeLayout_.load() : (layout == 1 ? 1 : 0);
    const int nh = (half < 0) ? eyeHalf_.load() : (half ? 1 : 0);
    const int oldMode = eyeMode_.exchange(nm);
    const int oldLayout = eyeLayout_.exchange(nl);
    const int oldHalf = eyeHalf_.exchange(nh);
    if (oldMode == nm && oldLayout == nl && oldHalf == nh)
        return;
    if (nm != oldMode)
        emit eyeModeChanged();
    updatePreviewSource();   // 单眼看片时缩略图也只取那只眼
    if (!mpv_)
        return;
    // Per-eye aspect / crop state is independent of AI availability; the
    // non-CUDA path applies it at the VO instead of with vf_eye.
    applyAspect();
    applyEyeCrop();
    static const char *kNames[] = {"off", "left", "right"};
    MLOG_INFO("eye: mode=%s layout=%s size=%s", kNames[nm],
              nl ? "tab" : "sbs", nh ? "half" : "full");
    // 链上没插 eye 时（AI 不可用 → 只有 hwup+rot）vf-command 无处可发；
    // 链重建后由 syncVfOptions() 重放。
    if (!aiAvailable_.load())
        return;
    pushVf("eye", "eye", kNames[nm]);
    pushVf("eye", "eye",
           std::string("stereo ") + (nl ? "tab " : "sbs ") + (nh ? "half" : "full"));
}

void PlayerViewModel::setEyePref(int pref) {
    const int np = pref ? 1 : 0;
    if (eyePref_.exchange(np) != np)
        emit eyePrefChanged();
    // 只改偏好；若单眼模式正在跑，把当前显示的眼同步成新偏好（同一个选项的
    // 即时生效，不是跨选项联动）。
    if (eyeMode_.load() != 0)
        setEyeState(np ? 2 : 1, -1, -1);
}

void PlayerViewModel::syncVfOptions() {
    if (!mpv_) return;
    if (!aiAvailable_.load()) return;   // 链上没插滤镜，vf-command 无处可发
    int fruc = frucFps_.load();
    // VFG 倍率模式与 RIFE benchmark 倍率（CLI 2/3/4）都只经 vfOption 配置
    // （fps/scale 参数），此处重放 fps 值即可（RIFE benchmark 分支忽略
    // fps，无破坏；VFG 的 fps 即倍率）；VFG 的 mode 同理由 vfOption 初始
    // 化，链重建后一并重放（RIFE 无此参数，不发送）。
    pushVf(frucFilterName(), "fps", fruc == -1 ? "off" : std::to_string(fruc));
    // 质量档（仅 VFG 有此参数；RIFE 无 mode——发送会得到 vf-command 失败）。
    if (fruc::kModeSelectable)
        pushVf(frucFilterName(), "mode", fruc::modeName(frucQuality_.load()));
    // 输出帧率上限（仅 VFG；理由同上）。
    if (fruc::kMaxFpsSelectable)
        pushVf(frucFilterName(), "max-fps", std::to_string(frucMaxFps_.load()));
    // Portrait staging rotation (VFG only; chain rebuild restores the default
    // from vfOption, so replay the current setting here too).
    if (fruc::kPortraitRotateSelectable)
        pushVf(frucFilterName(), "portrait-rotate",
               frucPortraitRotate_.load() ? "yes" : "no");
    pushVf("vsr", "scale", scaleStr());
    pushVf("vsr", "quality", qualityStr());
    pushVf("vsr", "denoise", denoiseStr());
    // SDR→HDR10 上变换（VFX TrueHDR）：vf-command 只改 filter 实例 opts，
    // 链重建（stop/换片）后回到链串默认 enable=no → 必须重放策略状态，
    // 否则"上变换开了但重播就没了"。
    pushVf("truehdr", "enable", upconvertOn_.load() ? "1" : "0");
    pushTrueHdrParams();   // 5 个参数全量重放（链重建后回到链串默认值）
    // 旋转：链重建后回到链串里的 angle（初始值 = 持久化值，正常情况
    // 无需重放；这里仍推一次，保证运行期改过角度后换片不丢）。
    pushVf("rot", "angle", std::to_string(rotMode_.load()));
    // 单眼输出（vf_eye）：链重建后运行期 vf-command 全被抹掉 → 重放模式与源格式。
    {
        static const char *kEyeNames[] = {"off", "left", "right"};
        const int em = eyeMode_.load();
        pushVf("eye", "eye", kEyeNames[em < 0 || em > 2 ? 0 : em]);
        pushVf("eye", "eye",
               std::string("stereo ") + (eyeLayout_.load() ? "tab " : "sbs ")
                     + (eyeHalf_.load() ? "half" : "full"));
    }
    MLOG_INFO("syncVfOptions: truehdr enable=%d lum=%d sat=%d contrast=%d mg=%d deband=%d",
              int(upconvertOn_.load()), effectiveUpHdrLuminance(), upHdrSaturation_,
              upHdrContrast_, upHdrMiddleGray_, int(upHdrDebanding_));
}

// ── 主线程状态更新（值由事件线程传入，不调 mpv API）─────────────────

void PlayerViewModel::updatePlaying(bool p) {
    if (playing_ != p) { playing_ = p; emit playingChanged(); }
}

void PlayerViewModel::notifyPaint() {
    // Counting/timestamps only, no side effects (counterpart of frameRenderedCb_).
    paintCalls_.fetch_add(1);
    lastPaintMs_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count());
}

void PlayerViewModel::notifyFrameRendered() {
    lastRenderMs_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
    // 暂停时不计数：暂停时 mpv 的 OSD 重绘/重复帧也产生 uf>0——
    // 计数会与 osd-msg1 推送形成自激（推送→渲染→计数→文本变→推送，
    // 实测暂停时 rendered 每秒 +10 虚增）。playing_ 乐观更新（主线程
    // 立即翻转），暂停瞬间即停计。
    if (!playing_) return;
    renderedFrames_.fetch_add(1);
}

void PlayerViewModel::resetSegmentCounters(int64_t dropBase) {
    renderedFrames_.store(0);
    droppedBase_.store(dropBase);
    fpsPrevRendered_ = 0;          // 段重置 → 下次 tick 差值从 0 起算
    resetNetworkAutoMeasure();
    emit osdDataChanged();
}

void PlayerViewModel::updateTime(int64_t t, int64_t d) {
    if (t != currentTime_.load()) { currentTime_.store(t); emit currentTimeChanged(); }
    if (d != duration_.load()) {
        duration_.store(d);
        emit durationChanged();
        // 时长从"未知"变成已知（点播解析完成）→ 重新评估能否做预览
        //（直播没有已知时长，正好被排除）。
        updatePreviewSource();
    }
}


void PlayerViewModel::updateSpeed(double s) {
    if (speed_.load() != s) { speed_.store(s); emit speedChanged(); }
}

// announce=false：这是**本文件第一次**读到真实状态（此前解码器还没建立、
// hwdec-current 不可用）→ 只设值不打"X -> Y"日志，否则会凭空造出一次
// 并不存在的软/硬切换（旧行为：每个文件起播都打一条 software -> hardware）。
void PlayerViewModel::updateHwDecoding(bool hw, bool announce) {
    if (hwDecoding_.load() != hw) {
        hwDecoding_.store(hw);
        if (announce)
            MLOG_INFO("decoder: actual %s -> %s (preference=%s hwdec=%s)",
                      hw ? "software" : "hardware", hw ? "hardware" : "software",
                      hwDecodeEnabled_.load() ? "hardware" : "software",
                      hwdecInit_.empty() ? "?" : hwdecInit_.c_str());
        emit hwDecodingChanged();
    }
}

// 当前文件能否硬解：
//   - 用户偏好 = 软解（hwDecodeEnabled_=false）→ 视为"可切换"（随时能切回
//     硬解，只是这个文件能不能硬解要切了才知道）
//   - 解码器尚未就绪（decoderName_ 空）→ 保持原值，避免加载瞬间误禁用
//   - hwdec-current 还**没读到过**（hwdecKnown_=false，解码器刚建立但 mpv
//     尚未报告）→ 保持原值；否则会把"还没开始解码"当成"软解回退"，
//     起播瞬间误禁用开关（2026-10-29 修，见 hwdec-current 观察器注释）
//   - 偏好=硬解、解码器已就绪、hwdec-current 明确=no → **mpv 回退了**，
//     即该文件只能软解 → false（UI 显示"软解"并禁用切换按钮）
void PlayerViewModel::refreshHwDecodeAvailability() {
    bool avail;
    if (!hwDecodeEnabled_.load())        // 用户偏好=软解 → 随时可切回硬解
        avail = true;
    else if (decoderName_.isEmpty())     // 解码器还没起来（加载中）→ 保持原值
        return;
    else if (!hwdecKnown_)               // 解码器在，但 hwdec-current 还没读到
        return;
    else                                 // 偏好=硬解却实际软解 → 这个文件只能软解
        avail = hwDecoding_.load();
    if (hwDecodeAvailable_.load() == avail)
        return;
    hwDecodeAvailable_.store(avail);
    // ⚠ 不写"为什么"：硬解能不能用是 **hwdec API × codec × 驱动** 三者的事
    //（ally 上 mpeg2video 会走 vaapi 但初始化失败，h264 又正常；本机用 nvdec）。
    // 用 `aiAvailable`（CUDA）当"设备能不能硬解"的代理会说成"没有 CUDA"，
    // 在 VAAPI 机器上是错的（2026-11-30 用户报）。mpv 没有 per-codec 能力查询，
    // 所以这里只陈述"这个文件在软解"这个事实；诊断信息进日志。
    MLOG_INFO("decoder: decode toggle %s (preference=%s actual=%s decoder=%s hwdec=%s)",
              avail ? "available" : "disabled: this file is software-only",
              hwDecodeEnabled_.load() ? "hardware" : "software",
              hwDecoding_.load() ? "hardware" : "software",
              decoderName_.isEmpty() ? "-" : decoderName_.toUtf8().constData(),
              hwdecInit_.empty() ? "?" : hwdecInit_.c_str());
    emit hwDecodeAvailableChanged();
}

void PlayerViewModel::updateVideoInfo(const QString &f) {
    if (f.isEmpty()) return;
    if (videoInfo_ != f) { videoInfo_ = f; emit videoInfoChanged(); }
}

void PlayerViewModel::updateLoopMode(int m) {
    if (loopMode_ != m) { loopMode_ = m; emit loopModeChanged(); }
}

void PlayerViewModel::updateLoopModeFromEventThread() {
    if (!mpv_) return;
    std::string lf = mpv_->propertyString("loop-file");
    std::string lp = mpv_->propertyString("loop-playlist");
    int m = (lf == "inf") ? 1 : (lp == "inf") ? 2 : 0;
    QMetaObject::invokeMethod(this, [this, m] { updateLoopMode(m); },
                              Qt::QueuedConnection);
}

void PlayerViewModel::onFileLoadedFromEventThread() {
    if (!mpv_) return;
    std::string p = mpv_->propertyString("path");
    bool paused = mpv_->propertyFlag("pause");
    // Sync the requested target from mpv's actual volume (e.g. a passthrough
    // --volume). The property observer remains the single UI writer.
    const double loadedVolume = mpv_->propertyDouble("volume") / 100.0;
    int64_t drops = mpv_->propertyInt64("frame-drop-count");
    // 直播/线性流 ⇔ **不能 seek**。只此一条，不再把 `partially-seekable` 当直播信号。
    //
    // `partially-seekable` 的语义是"能 seek，但只能在本段/本 title 之内"（mpv 对每张盘都
    // 这么报：demux_disc.c `partially_seekable = !is_cdda`；`--force-seekable` 也走这条），
    // 对续播和缩略图都够用——它和"直播"没有任何关系。以前把两者混在一起，后果是每张盘的
    // FILE_LOADED 都打 `live/linear source`、盘的 watch_later 被删、缩略图被永久关掉
    // （预览源判据里有 `!isLiveSource()`），当时用 `file-format == "disc"` 给盘打的补丁
    // 只是绕过症状。
    //
    // 真正的直播流（滑动窗口）mpv 往往仍报 `seekable=yes`，靠的是 seek 失败那条路径：
    // main.cpp 收到 mpv 的 "Cannot seek" 后调 noteLiveSeekFailure() → markLiveSource()。
    const bool linear = !mpv_->propertyFlag("seekable");
    // 新文件：上一个文件的盘菜单字幕状态作废（否则会残留一次 restore）。
    discMenuSub_ = false;
    discMenuSidBefore_.clear();
    QMetaObject::invokeMethod(this, [this, p, paused, drops, linear, loadedVolume] {
        setFileLoaded(true);
        if (loadedVolume >= 0.0 && loadedVolume <= 1.0)
            requestedVolume_ = loadedVolume;
        idlePlayIndex_ = -1;   // 已有活动文件 → idle 的"待载入索引"作废
        // 按文件记忆：即时落盘保证旧文件状态已随动作写盘，无需在此保存。
        // external 轨随文件切换被 mpv 清除——pending 待确认列表作废
        //（其内容已随 sub-add 动作落盘，此处只防陈旧路径并入新文件）。
        pendingSubs_.clear();
        if (!p.empty())
            lastPath_ = QString::fromStdString(p);
        // 这次载入成功 → 该条目先前的失败标记作废（mpv 的状态变了）
        if (!lastPath_.isEmpty() && entryErrors_.remove(lastPath_))
            refreshPlaylistErrors();
        // 每次加载完成重新同步 playing = !pause。path 在曲目切换时
        // 会临时清空（误触发 updatePlaying(false)），而 pause 值未变
        // 时 mpv 不通知——此回调保证 UI 状态必然收敛到真实值。
        updatePlaying(!paused);
        resetSegmentCounters(drops);   // 新文件 → 段统计归零
        if (editionPinned_) {
            editionPinned_ = false;
            emit networkSelectionAutoChanged();
        }
        manualEdition_ = -1;
        autoSwitchPending_ = -1;
        autoExhausted_ = false;
        resetNetworkAutoMeasure();
        scanSubtitleFiles(lastPath_);  // 新文件 → 扫描其目录的字幕
        if (liveSourcePending_) {      // 检测早于本次加载 → 此刻归属到该文件
            liveSourcePath_ = lastPath_;
            liveSourcePending_ = false;
        }
        if (linear)
            markLiveSource("not seekable");
        else if (mpv_)
            mpv_->setPropertyFlagAsync("save-position-on-quit", true);   // 普通文件恢复位置记忆
        restoreTrackMemory(lastPath_); // 按文件恢复轨道/字幕记忆（再次打开对应文件才恢复）
        // 上一条目的延迟写入若还在 debounce 里，丢弃（否则会把旧文件的偏移写进新文件）
        delaySendTimer_.stop();
        delaySubDirty_ = false;
        delayAudioDirty_ = false;
        // 换文件 → 网络源重新进入"懒加载"状态（不悬停就不拉流）；
        // 但**有滞留的悬停请求时不能重置**：用户打开网络流后立刻把指针放在进度条上，
        // 那次悬停发生在实例就绪之前（pendingPreviewMs_ 有值），这里一清就等于
        // 把"想看"抹掉 → 整个文件期间都不装载（2026-11-15 实测：只有再动一次
        // 鼠标才出图）。"时长在增长"的直播判定也复位。
        if (pendingPreviewMs_ < 0)
            previewWanted_ = false;
        pendingNetworkHoverMs_ = -1;
        previewDwellTimer_.stop();
        // ⚠ 这里**不能**清 pendingPreviewMs_：它记录的正是"这个文件刚载入前用户
        // 就已经悬停过"，清掉就永远补发不了（2026-11-15 实测：装载成功后
        // ready 但 serial 永远 0，必须再动一次鼠标）。真正让它作废的是
        // cancelPreview()（指针离开进度条）。
        updatePreviewSource();         // 换文件 → 预览实例 loadfile（懒创建）
        syncVfOptions();               // 链重建后重放运行时 vf 状态（fps/vsr 防 UI 修改丢失）
        refreshHwDecodeAvailability(); // 换片后重算"该文件能否硬解"（软解回退不改偏好）
        applyDeinterlace();            // re-apply the global deinterlace after load
        // Re-apply the global aspect after load. It can also be a per-eye
        // value derived from the 3D layout; without this, a stale value can
        // make the picture stretch after switching files.
        applyAspect();
        // Re-apply option-level rotation/crop after the filter chain is rebuilt.
        applyVideoRotate(true);
        applyEyeCrop(true);
    }, Qt::QueuedConnection);
}

// ── OSD 文本合成（主线程 1s 周期 pull；纯本地数据）──────────────────
// 渲染走 mpv 内部 OSD（osd-msg1，benchmark 同方案）——OSD 在 mpv VO
// 合成阶段画进视频帧，不经过 Qt 场景图，不竞争主线程渲染循环
//（QML 文本每秒重绘曾使渲染链抖动 → VO 误判 drop 每秒 +1）。
// setPropertyStringAsync：异步投递，不阻塞、不拿 core lock。

/// OSD 文本计算属性（事件线程 idle 回调拉取；纯本地读，零 mpv API）。
/// 数据源 = viewModel 状态（观察器填充）——OSD 显示真实数据且与 UI
/// 同源。rendered/dropped 段内语义保留；渲染 fps = Δrendered/Δt。
std::string PlayerViewModel::osdTextString() {
    QStringList lines;
    // 标签走翻译（Source→源 等，.ts 提供）。对齐按**显示宽度**补空格：
    // 非 Latin-1 字符（中文）monospace 下约占 2 个英文字符宽——按字符数
    // leftJustified 会错位（"源"+7 空格 ≠ "解码器"+5 空格）。
    // ⚠ `tr()` 的参数必须是**字面量**，否则 lupdate 扫不到：历史上这里写成
    // `tr(t)`（t 是形参）→ 所有标签条目被 lupdate 标成 `type="vanished"` →
    // lrelease 不把它们编进 .qm → 运行时 tr() 查不到 → **整个 OSD 标签全英文**
    //（2026-10-18 实测：lconvert 反查 .qm 里没有 <source>Source</source>）。
    // 因此标签在**调用点** tr("Source")，本 lambda 只负责宽度对齐。
    auto tag = [](const QString &label) {
        QString s = label;
        int w = 0;
        for (QChar c : s)
            w += (c.unicode() > 0xFF) ? 2 : 1;
        if (w < 8)
            s += QString(8 - w, ' ');
        return s;
    };

    // 除 label 外 OSD 统一不翻译（用户拍板）：状态行（vsr-status、插帧
    // 状态行 vfg-status/fruc-status 的 mode=/reason=/数值参数）原样英文
    // 显示——翻译会引入语义错位（如 mode=active 是 FRUC 的"插帧中"，
    // vsr-status 共用后超分行误显示）；设定段（auto/Denoise/off 等）同样
    // 保持英文。label 仍走 tr()。

    // Source：源信息（解码尺寸/codec/色深/容器帧率/总帧数）；无视频显示占位
    if (videoWidth_.load() <= 0) {
        lines << tag(tr("Source")) + QStringLiteral("–");
    } else {
        double fps = videoFps_.load();
        QString fpsStr = fps > 0 ? QString::number(fps, 'f', 2)
                                 : QStringLiteral("–");
        int bd = videoBitDepth_.load();
        QString bdStr = bd > 0 ? QStringLiteral("%1bit").arg(bd)
                               : QStringLiteral("–");
        QString srcLine = tag(tr("Source")) + QStringLiteral("%1×%2 %3 %4 %5fps · %6f")
            .arg(videoWidth_.load()).arg(videoHeight_.load())
            .arg(videoCodec_).arg(bdStr).arg(fpsStr).arg(decodedFrames_.load());
        // 内容(片源)侧的 HDR 状态（峰值 / 上变换标记 / 未上屏原因）——归"源"行
        //（用户 2026-11-28；HDR 行只留输出/显示侧）。
        {
            std::lock_guard<std::mutex> lk(hdrContentMtx_);
            if (!hdrContent_.empty())
                srcLine += QStringLiteral(" · content ")
                         + QString::fromStdString(hdrContent_);
        }
        lines << srcLine;
    }

    // Output：视频视口物理尺寸 + 实际渲染视频帧率（Δt 实测差值）
    {
        qint64 dtMs = fpsTimer_.isValid() ? fpsTimer_.restart()
                                          : (fpsTimer_.start(), (qint64)0);
        int64_t rendered = renderedFrames_.load();
        if (dtMs <= 0) {
            renderFps_.store(0.0);   // 首拉取（打开/重置后）无 Δt
        } else {
            renderFps_.store((rendered - fpsPrevRendered_) * 1000.0 / dtMs);
        }
        fpsPrevRendered_ = rendered;
        QString out = QStringLiteral("%1×%2 %3fps")
            .arg(viewportWidth_.load()).arg(viewportHeight_.load())
            .arg(renderFps_.load(), 0, 'f', 1);
        // 实际输出模式 + 显示能力（`HDR10 · BT.2020/PQ · display 380nit` / `SDR`）：
        // 语义 = "输出到显示的是什么"。HDR 行现在讲 TrueHDR 开关/状态（用户
        // 2026-11-28），显示侧信息全部归本行。
        {
            std::lock_guard<std::mutex> lk(hdrStatusMtx_);
            if (!hdrStatus_.empty())
                out += QStringLiteral(" · ") + QString::fromStdString(hdrStatus_);
            else {
                std::lock_guard<std::mutex> lk2(hdrOutputMtx_);
                if (!hdrOutput_.empty())
                    out += QStringLiteral(" · ") + QString::fromStdString(hdrOutput_);
            }
        }
        lines << tag(tr("Output")) + out;
    }

    // VSR：设定 | 状态（原 Render 行合并：输出帧尺寸——倍率由设定段
    // 已表达，移除重复显示；vsr-status 并入同一状态段）。
    {
        QStringList parts;
        double scale = scale_.load();
        int quality = quality_.load();
        int denoise = denoise_.load();
        if (scale > 1)
            parts << QStringLiteral("%1× %2").arg(scaleStr().c_str())
                     .arg(qualityName(quality));
        else if (scale == 0)
            parts << QStringLiteral("auto %1").arg(qualityName(quality));
        if (denoise != -1)
            parts << QStringLiteral("Denoise %1").arg(denoiseName(denoise));
        // **off 就是 off**（用户 2026-11-28）：关着时整行只有 `off`，不再带
        // 输出尺寸 / `mode=passthrough scale=1.00` 这类噪音。开着时状态段 =
        // 输出尺寸 + 滤镜报告（active 带 cost/fps；passthrough 才说明"为什么
        // 没干活"，如 auto 判定 1:1）。denoise 档 scale 也是 -1，但它真的在
        // 跑 → 不算 off。
        const bool vsrOff = (scale_ < -0.5 && denoise_.load() == -1);
        QStringList st;   // 状态段：输出尺寸 + vsr-status
        if (!vsrOff) {
            int renderW = renderWidth_.load();
            if (renderW > 0)
                st << QStringLiteral("%1×%2").arg(renderW).arg(renderHeight_.load());
            std::lock_guard<std::mutex> lk(vsrStatusMtx_);
            if (!vsrStatus_.empty())
                st << QString::fromStdString(vsrStatus_);
        }
        QString line = tag(tr("VSR")) +
            (parts.isEmpty() ? QStringLiteral("off") : parts.join(" "));
        // AI 不可用（本卡没有匹配的 CUDA 设备）：设定值仍然显示，但必须
        // 明确标注没在跑——否则 OSD 会声称在做超分而链上根本没插滤镜。
        if (!aiAvailable_.load() && !parts.isEmpty())
            line += QStringLiteral(" | AI unavailable");
        else if (!st.isEmpty())
            line += " | " + st.join(" ");
        lines << line;
    }

    // TrueHDR：设定（开关 + 峰值）| 实际状态（滤镜状态行，同 vsr/vfg 的约定：
    // HDR 内容 → mode=passthrough；真正在上变换 → mode=active cost=…）。
    // 开关关着时不显示状态段（与 VSR off / FRUC off 同口径）。
    {
        const bool on = upHdrEnabled_.load();
        QString setting = on ? QStringLiteral("on") : QStringLiteral("off");
        if (on) {
            const float nits = effectiveUpHdrLuminance();
            if (nits > 0)
                setting += QStringLiteral(" %1nit").arg(nits, 0, 'f', 0);
        }
        QString line = tag(tr("TrueHDR")) + setting;
        if (!on) {
            // off 就是 off：不再补 `mode=passthrough`（用户 2026-11-28）。
        } else if (!aiAvailable_.load()) {
            line += QStringLiteral(" | AI unavailable");
        } else {
            // 开着时原样并入滤镜报告（HDR 内容 → mode=passthrough）。
            std::lock_guard<std::mutex> lk(truehdrStatusMtx_);
            if (!truehdrStatus_.empty())
                line += " | " + QString::fromStdString(truehdrStatus_);
        }
        lines << line;
    }

    // FRUC：设定（目标帧率/倍率，off 显示"off"——整行不删除）|
    // 实际状态（滤镜的插帧状态行，事件线程按后端前缀提取——
    // VFG "vfg-status:" / RIFE "fruc-status:"，见 FrucBackend.h；off 时
    // 无状态段）。设定段语义随编译分支：VFG 只有倍率档（-1/2/3/4 →
    // "off"/"K×"），RIFE 保持目标帧率档（40/48/60 → "N fps"）。
    {
        int fruc = frucFps_.load();
        QString target;
        if (fruc == -1)
            target = QStringLiteral("off");
        else if (fruc == 2 || fruc == 3 || fruc == 4)
            target = QStringLiteral("%1×").arg(fruc);
        else if (fruc > 0)
            target = QStringLiteral("%1 fps").arg(fruc);
        // 设定段与 VSR 对齐：倍率后面带质量档（VFG mode = Low/Medium/High）。
        // ⚠ 与 VSR 一样**不翻译**（VSR 用 qualityName() 的原样英文；OSD 除
        // label 外统一不翻译——见 osdTextString 头注释）。RIFE 分支没有这个
        // 参数（kModeSelectable=false）→ 不显示。
        if (fruc != -1 && fruc::kModeSelectable) {
            const int q = frucQuality_.load();
            for (std::size_t i = 0; i < fruc::kModePresetCount; ++i) {
                if (fruc::kModePresets[i].value == q) {
                    target += QLatin1Char(' ')
                            + QLatin1String(fruc::kModePresets[i].label);
                    break;
                }
            }
        }
        QString line = tag(tr("FRUC")) + target;
        if (fruc == -1) {
            // off 就是 off：不补 `mode=passthrough reason=off`（用户 2026-11-28）。
        } else if (!aiAvailable_.load()) {
            line += QStringLiteral(" | AI unavailable");
        } else {
            // 开着时原样并入滤镜报告（撞 max-fps 上限 → passthrough reason=max-fps）。
            std::lock_guard<std::mutex> lk(frucStatusMtx_);
            if (!frucStatus_.empty())
                line += " | " + QString::fromStdString(frucStatus_);
        }
        lines << line;
    }

    // 硬解显示实际格式（hw-pixelformat，如 p010/nv12）——pixelformat
    // 是 cuda 包装名无信息量
    // Decoder：实际解码器——软解输出解码器名（libdav1d 等），硬解输出
    // codec + hwdec API（av1 nvdec）+ 像素格式。解码器名不可用时兜底
    // 软解/硬解标签。
    if (hwDecoding_.load()) {
        QString hd = hwdecName_;
        hd.remove("-copy");   // nvdec-copy → nvdec（copy 模式无信息价值）
        lines << tag(tr("Decoder")) + QStringLiteral("%1 %2 %3")
            .arg(decoderName_.isEmpty() ? QStringLiteral("NVDEC") : decoderName_,
                 hd.isEmpty() ? QStringLiteral("NVDEC") : hd,
                 hwPixelFormat_.isEmpty() ? decoderPixelFormat_ : hwPixelFormat_);
    } else {
        lines << tag(tr("Decoder")) + QStringLiteral("%1 %2")
            .arg(decoderName_.isEmpty() ? QStringLiteral("Software") : decoderName_,
                 hwPixelFormat_.isEmpty() ? decoderPixelFormat_ : hwPixelFormat_);
    }

    lines << tag(tr("Speed")) + QStringLiteral("%1×").arg(speed_.load(), 0, 'f', 2);

    lines << tag(tr("Time")) + QStringLiteral("%1 / %2")
        .arg(formatTime(currentTime_.load())).arg(formatTime(duration_.load()));

    // Frames：段内统计（rendered 客户端计数 / dropped 差值）
    lines << tag(tr("Frames")) + QStringLiteral("rendered %1  dropped %2")
        .arg(renderedFrames_.load()).arg(droppedFrames());

    if (!gpuName_.isEmpty())
        lines << tag(tr("GPU")) + gpuName_;

    if (audioSampleRate_.load() > 0)
        lines << tag(tr("Audio")) + QStringLiteral("%1Hz %2ch")
            .arg(audioSampleRate_.load()).arg(audioChannels_.load());

    return lines.join('\n').toStdString();
}

/// OSD 拉取推送（事件线程 idle 回调，~100ms）：osdVisible 时拉取文本
/// 并推送 osd-msg1/osd-level。事件线程调 mpv API 安全（线程安全；
/// 主线程调 osd-msg1 更新会与 untimed 渲染死锁，实测卡死）。
void PlayerViewModel::osdPoll() {
    if (!mpv_) return;
    const bool visible = osdVisible_.load();
    // 3D：mpv 的 OSD 会被合成器按左/右半幅切开（每行只剩一半字），改用
    // QML 覆盖层渲染 osdText —— mpv 侧强制 osd-level=0（单一 osdVisible 状态）。
    const bool useMpvOsd = visible && !stereo3d_.load();
    if (useMpvOsd != osdLevelApplied_) {
        osdLevelApplied_ = useMpvOsd;
        mpv_->setPropertyString("osd-level", useMpvOsd ? "1" : "0");
    }
    if (!visible) return;

    const std::string text = osdTextString();
    bool textChanged = false;
    if (text != osdLastText_) {
        osdLastText_ = text;
        textChanged = true;
        if (useMpvOsd)
            mpv_->setPropertyString("osd-msg1", osdLastText_);
    }
    // 3D 的 QML 覆盖层读这份缓存。切换渲染器（进出 3D）时即使文本没变也要
    // 在下次轮询把最新文本交给 QML；emit 只在内容真变时才发（避免每秒刷）。
    if (stereo3d_.load() || textChanged) {
        const QString qt = QString::fromStdString(osdLastText_);
        bool qChanged = false;
        {
            std::lock_guard<std::mutex> lk(osdTextMu_);
            if (osdText_ != qt) { osdText_ = qt; qChanged = true; }
        }
        if (qChanged)
            emit osdTextChanged();
    }
}

QString PlayerViewModel::osdText() const {
    std::lock_guard<std::mutex> lk(osdTextMu_);
    return osdText_;
}

void PlayerViewModel::initNetworkAuto(bool enabled, double low_fps_threshold_override)
{
    networkAutoEnabled_.store(enabled);
    autoLowFpsThresholdOverride_ =
        low_fps_threshold_override > 0.0 ? low_fps_threshold_override : 0.0;
    if (!enabled) {
        MLOG_INFO("network auto: auto downgrade disabled");
    } else if (autoLowFpsThresholdOverride_ > 0.0) {
        MLOG_INFO("network auto: auto downgrade enabled (threshold override %.1f fps)",
                  autoLowFpsThresholdOverride_);
    } else {
        MLOG_INFO("network auto: auto downgrade enabled (threshold = 0.75 x source fps)");
    }
}

void PlayerViewModel::resetNetworkAutoMeasure()
{
    autoWarmupStartMs_ = 0;
    autoWindowStartMs_ = 0;
    autoWindowStartFrames_ = 0;
    autoStrikes_ = 0;
    autoLastReason_ = AutoStrikeReason::None;
    autoAwaitFirstFrame_ = true;
    autoFirstFrameBase_ = renderedFrames_.load();
    autoLastStallSeq_ = netCacheStallSeq_.load();
    autoWindowSawStall_ = false;
}

void PlayerViewModel::networkAutoPoll()
{
    if (!networkAutoEnabled_.load() || !mpv_) return;
    const qint64 now = steadyNowMs();
    if (now - autoPollLastMs_ < 250) return;
    autoPollLastMs_ = now;

    // Sample mpv's cache health on the event thread. The GUI tick consumes the
    // latch/counter; it must not call back into mpv for these properties.
    bool underrun = false;
    mpv_node node;
    if (mpv_get_property(mpv_->handle(), "demuxer-cache-state", MPV_FORMAT_NODE,
                         &node) >= 0) {
        if (node.format == MPV_FORMAT_NODE_MAP && node.u.list) {
            for (int i = 0; i < node.u.list->num; i++) {
                if (!strcmp(node.u.list->keys[i], "underrun") &&
                    node.u.list->values[i].format == MPV_FORMAT_FLAG) {
                    underrun = node.u.list->values[i].u.flag != 0;
                    break;
                }
            }
        }
        mpv_free_node_contents(&node);
    }
    const bool stalled = mpv_->propertyFlag("paused-for-cache") || underrun;
    if (stalled) {
        if (!netCacheStalled_.exchange(true))
            netCacheStallSeq_.fetch_add(1);
    } else {
        netCacheStalled_.store(false);
    }

    if (autoTickPending_.exchange(true)) return;
    QMetaObject::invokeMethod(this, [this] {
        autoTickPending_.store(false);
        networkAutoTick();
    }, Qt::QueuedConnection);
}

void PlayerViewModel::networkAutoTick()
{
    if (!networkAutoEnabled_.load()) return;
    const bool eligible = networkAutoMatchSupported_ && networkAutoMatch_ &&
                          mpv_ && networkSource_ && !discSource_ && playing_ &&
                          !seekingNow_ && !editionPinned_ && !autoExhausted_ &&
                          autoSwitchPending_ < 0 && editions_.size() > 1 &&
                          currentEdition_ >= 0;
    if (!eligible) {
        resetNetworkAutoMeasure();
        return;
    }

    // Lower sensitivity than the first version: wait for the new stream's first
    // frame, let it settle for 5 s, then require three consecutive 3 s windows
    // of the same condition. A short network hiccup or a stream switch cannot
    // step the quality down by itself.
    const qint64 now = steadyNowMs();
    constexpr qint64 kWarmupMs = 5000;
    constexpr qint64 kWindowMs = 3000;
    constexpr double kLowFpsFactor = 0.75;
    constexpr int kStrikesNeeded = 3;

    // Latch a cache stall even if it started and ended between GUI ticks.
    const int64_t stall_seq = netCacheStallSeq_.load();
    const bool stalled_now = netCacheStalled_.load();
    if (autoWindowStartMs_ != 0 &&
        (stalled_now || stall_seq != autoLastStallSeq_))
        autoWindowSawStall_ = true;
    autoLastStallSeq_ = stall_seq;

    if (autoAwaitFirstFrame_) {
        if (renderedFrames_.load() <= autoFirstFrameBase_) return;
        autoAwaitFirstFrame_ = false;
        autoWarmupStartMs_ = now;
        autoWindowStartMs_ = 0;
        autoWindowStartFrames_ = renderedFrames_.load();
        autoStrikes_ = 0;
        autoLastReason_ = AutoStrikeReason::None;
        autoWindowSawStall_ = false;
        autoLastStallSeq_ = stall_seq;
        return;
    }
    if (now - autoWarmupStartMs_ < kWarmupMs) return;
    if (autoWindowStartMs_ == 0) {
        autoWindowStartMs_ = now;
        autoWindowStartFrames_ = renderedFrames_.load();
        autoWindowSawStall_ = false;
        autoLastStallSeq_ = stall_seq;
        return;
    }
    const qint64 elapsed_ms = now - autoWindowStartMs_;
    if (elapsed_ms < kWindowMs) return;
    const int64_t now_frames = renderedFrames_.load();
    if (now_frames < autoWindowStartFrames_) {
        resetNetworkAutoMeasure();
        return;
    }
    const double measured =
        double(now_frames - autoWindowStartFrames_) * 1000.0 / double(elapsed_ms);
    const bool window_stalled = autoWindowSawStall_ || stalled_now;
    autoWindowStartMs_ = now;
    autoWindowStartFrames_ = now_frames;
    autoWindowSawStall_ = false;
    autoLastStallSeq_ = stall_seq;

    const double src_fps = videoFps_.load();
    double threshold = 0.0;
    if (autoLowFpsThresholdOverride_ > 0.0)
        threshold = autoLowFpsThresholdOverride_;
    else if (src_fps > 0.0)
        threshold = src_fps * kLowFpsFactor;

    AutoStrikeReason reason = AutoStrikeReason::None;
    if (window_stalled) {
        reason = AutoStrikeReason::Bandwidth;
    } else if (threshold > 0.0 && measured < threshold) {
        reason = AutoStrikeReason::Performance;
    }
    if (reason == AutoStrikeReason::None) {
        if (autoStrikes_ > 0) {
            if (autoLastReason_ == AutoStrikeReason::Bandwidth)
                MLOG_INFO("network auto: buffering recovered (fps %.1f)", measured);
            else if (autoLastReason_ == AutoStrikeReason::Performance && threshold > 0.0)
                MLOG_INFO("network auto: fps recovered %.1f >= %.1f", measured, threshold);
        }
        autoStrikes_ = 0;
        autoLastReason_ = AutoStrikeReason::None;
        return;
    }

    if (reason != autoLastReason_) {
        autoStrikes_ = 0;
        autoLastReason_ = reason;
    }
    autoStrikes_++;
    if (reason == AutoStrikeReason::Bandwidth) {
        MLOG_INFO("network auto: cache stalled (fps %.1f, window=%.1fs, strike=%d/%d)",
                  measured, double(elapsed_ms) / 1000.0, autoStrikes_,
                  kStrikesNeeded);
    } else {
        MLOG_INFO("network auto: low fps %.1f < %.1f (src=%.1f, window=%.1fs, strike=%d/%d)",
                  measured, threshold, src_fps, double(elapsed_ms) / 1000.0,
                  autoStrikes_, kStrikesNeeded);
    }
    if (autoStrikes_ < kStrikesNeeded) return;
    autoStrikes_ = 0;

    const int cur_h = videoHeight_.load();
    int target = -1;
    int target_h = 0;
    QString target_codec;
    for (const QVariant &v : editions_) {
        const QVariantMap m = v.toMap();
        const int id = m.value(QStringLiteral("id")).toInt();
        if (id == currentEdition_) continue;
        const EditionMeta meta =
            parseEditionMeta(m.value(QStringLiteral("title")).toString());
        if (!meta.ok || meta.height <= 0 || meta.height >= cur_h) continue;
        if (meta.height > target_h) {
            target_h = meta.height;
            target = id;
            target_codec = meta.codec;
        }
    }
    const char *reason_name =
        reason == AutoStrikeReason::Bandwidth ? "bandwidth" : "performance";
    if (target < 0) {
        autoExhausted_ = true;
        MLOG_INFO("network auto: no lower-resolution edition "
                  "(current height=%d, reason=%s)", cur_h, reason_name);
        return;
    }

    autoSwitchPending_ = target;
    resetNetworkAutoMeasure();
    MLOG_INFO("network auto: switch edition %d -> %d (height %d -> %d, codec %s, reason %s)",
              currentEdition_, target, cur_h, target_h,
              target_codec.toUtf8().constData(), reason_name);
    mpv_->setPropertyInt64Async("edition", target);
}

// ── 进度条缩略图（PreviewThumbnailer 的接口层）─────────────────────────
//
// 单一事实源：
//  - "能不能预览"只在这里判定（有视频轨、非直播、非网络源、非 benchmark）；
//  - 3D/单眼的裁剪也只在这里算（stereoLayout_ 优先，其次 eyeMode_），
//    预览实例只接收 eye/layout/half 的结果，不自己猜布局。

PreviewWorker *PlayerViewModel::thumbnailer() const {
    return preview_;
}

quint64 PlayerViewModel::previewSerial() const {
    return preview_ ? preview_->serial() : 0;
}

QSize PlayerViewModel::previewImageSize() const {
    return preview_ ? preview_->imageSize() : QSize();
}

QImage PlayerViewModel::previewImage() const {
    return preview_ ? preview_->image() : QImage();
}

// ── 播放阶段（用户 2026-11-15）────────────────────────────────────
// 只服务 UI 的空状态区：opening = "正在打开…"、failed = "无法播放"。
// 事件（FILE_LOADED / END_FILE）都在观察器/事件线程里，写入一律排队到 GUI 线程。
/// 预热（首次运行编译 AI 内核）期间的状态卡：标题由 QML 给 "Opening…"，
/// 这里只说明"为什么还没开始播"——它是唯一能解释首播慢的地方。
void PlayerViewModel::notePrewarm() {
    setMediaPhase(1, tr("First run: compiling AI kernels…"));
}

void PlayerViewModel::setMediaPhase(int phase, const QString &detail,
                                    bool isFolder, const QString &title) {
    if (mediaPhase_ == phase && mediaPhaseDetail_ == detail &&
        mediaPhaseIsFolder_ == isFolder && mediaPhaseTitle_ == title)
        return;
    mediaPhase_ = phase;
    mediaPhaseDetail_ = detail;
    mediaPhaseIsFolder_ = isFolder;
    mediaPhaseTitle_ = title;
    emit mediaPhaseChanged();
}

// ── VFX 节点的结构化失败（滤镜 `vfx-error:` 行，见 vfx_fatal.h）──────────
// 策略（用户 2026-11-27 定）：明确的资源错误与驱动错误 → **停止播放并显示
// 错误卡**；SDK 缺失 → 直通 + 禁用 VFX 面板；其它引擎失败 → 直通（OSD 状态
// 行已带 reason）。不做预防性判定，也不静默降级。
int PlayerViewModel::vfxNodeCostMiB(const QString &node) {
    // 4K 输出时的上界（本机 1440p 实测：VSR +409、VFG +243、TrueHDR ~0 基线
    // 噪声；输出按面积放大到 4K 约 ×2.25，再留一档余量）。只用于把
    // "引擎 Load 失败" 归类成显存问题，宁高不低——偏高的后果是多停一次播放
    // 并给出提示，偏低则是静默直通（用户明确不接受）。
    if (node == QLatin1String("vsr")) return 900;
    if (node == QLatin1String("vfg")) return 600;
    return 400;   // truehdr
}

void PlayerViewModel::noteVfxRuntimeInstalled() {
    if (!vfxUnavailable_) return;
    vfxUnavailable_ = false;
    emit vfxUnavailableChanged();
    MLOG_INFO("vfx: runtime installed -> VFX controls re-enabled");
}

void PlayerViewModel::onVfxError(const QString &line) {
    auto field = [&line](const char *key) {
        const QString k = QString::fromLatin1(key) + QLatin1Char('=');
        const int i = line.indexOf(k);
        if (i < 0) return QString();
        int j = line.indexOf(QLatin1Char(' '), i);
        if (j < 0) j = line.size();
        return line.mid(i + k.size(), j - i - k.size());
    };
    const QString node     = field("node");
    const QString reason   = field("reason");
    const QString dims     = field("dims");
    const qint64 err       = field("err").toLongLong();
    const qint64 freeMiB   = field("free").toLongLong() / (1024 * 1024);
    const qint64 totalMiB  = field("total").toLongLong() / (1024 * 1024);

    if (reason == QLatin1String("sdk")) {
        MLOG_WARN("vfx: node=%s reason=sdk -> VFX controls disabled",
                  node.toUtf8().constData());
        if (!vfxUnavailable_) {
            vfxUnavailable_ = true;
            emit vfxUnavailableChanged();
        }
        return;
    }

    const char *why = nullptr;   // 归类后的停播原因；nullptr = 只直通
    if (reason == QLatin1String("resource")) {
        why = "gpu-memory";
    } else if (reason == QLatin1String("driver")) {
        why = "driver";
    } else if (reason == QLatin1String("engine")) {
        // 引擎自己拒绝：SDK 的 CUDA 失败码（-1000 及以下）就是显存/驱动层面的
        // 失败（滤镜侧通常已归成 resource，这里兜一层）；其余码只有当刻空闲
        // 显存低于该节点开销时才算"显存不足"。
        if (err <= -1000) {
            why = "gpu-memory";
        } else if (freeMiB > 0 && freeMiB < vfxNodeCostMiB(node)) {
            why = "gpu-memory";
        }
    }

    MLOG_WARN("vfx: node=%s reason=%s free=%lldMiB total=%lldMiB err=%lld dims=%s%s%s",
              node.toUtf8().constData(),
              why ? why : "passthrough",
              (long long)freeMiB, (long long)totalMiB, (long long)err,
              dims.toUtf8().constData(),
              why ? "" : " (kept playing, node disabled)",
              "");
    if (!why)
        return;

    // Host memory is not handled here on purpose: the system kills a process
    // that runs out of RAM, so there is no playback left to stop (user 2026-11-28).
    const QString title = qstrcmp(why, "gpu-memory") == 0
        ? tr("Out of video memory, playback stopped")
        : tr("Playback stopped: graphics driver error");

    const QString name = QFileInfo(lastPath_).fileName();
    // 显存不足**不指向日志**（用户 2026-11-28）：直接给两个可能原因——① VFX 参数
    // 过高；② 应用自身的显存泄漏。驱动错误仍然带"详见日志"（那种情况日志才有用）。
    const QString detail = qstrcmp(why, "gpu-memory") == 0
        ? tr("Possible cause: VFX settings too high / app VRAM leak")
        : (name.isEmpty()
           ? tr("See the log for details")
           : name + QStringLiteral(" · ") + tr("See the log for details"));
    stopWithFatalError(title, detail);
}

void PlayerViewModel::stopWithFatalError(const QString &title,
                                         const QString &detail) {
    if (!mpv_)
        return;
    vfxFatalStop_ = true;
    playing_ = false;
    emit playingChanged();
    setFileLoaded(false);
    updatePreviewSource();
    // 与用户按停止同一条 mpv 命令（保留播放列表；END_FILE reason=stop 不会再
    // 触发"无法播放"卡）。渲染层置黑由 playlistEmptied 承担。
    mpv_->commandAsync({"stop", "keep-playlist", nullptr});
    emit playlistEmptied();
    setMediaPhase(3, detail, false, title);
    MLOG_WARN("vfx: playback stopped (%s)", title.toUtf8().constData());
}


bool PlayerViewModel::canRetryOpen() const {
    return mediaPhase_ == 3 && pendingOpenIsNetwork_ && !pendingOpenPath_.isEmpty();
}

void PlayerViewModel::retryOpen() {
    if (!canRetryOpen()) return;
    openFiles(QStringList{pendingOpenPath_}, 0);
}

void PlayerViewModel::logEndFile(int reason, int error) {
    // Read-only property (reading mpv properties from the event thread is fine;
    // a synchronous read on the GUI thread is what deadlocks).
    const char *rs = "unknown";
    switch (reason) {
    case MPV_END_FILE_REASON_EOF:      rs = "eof"; break;
    case MPV_END_FILE_REASON_STOP:     rs = "stop"; break;
    case MPV_END_FILE_REASON_QUIT:     rs = "quit"; break;
    case MPV_END_FILE_REASON_ERROR:    rs = "error"; break;
    case MPV_END_FILE_REASON_REDIRECT: rs = "redirect"; break;
    }
    int64_t pos = -1, count = -1;
    double tpos = -1.0, dur = -1.0;
    char *path = nullptr;
    if (mpv_) {
        mpv_handle *h = mpv_->handle();
        mpv_get_property(h, "playlist-pos", MPV_FORMAT_INT64, &pos);
        mpv_get_property(h, "playlist-count", MPV_FORMAT_INT64, &count);
        mpv_get_property(h, "time-pos", MPV_FORMAT_DOUBLE, &tpos);
        mpv_get_property(h, "duration", MPV_FORMAT_DOUBLE, &dur);
        mpv_get_property(h, "path", MPV_FORMAT_STRING, &path);
    }
    if (reason == MPV_END_FILE_REASON_ERROR) {
        MLOG_WARN("end-file: reason=%s error=%d (%s) pos=%lld/%lld t=%.1f/%.1f path=%s",
                  rs, error, mpv_error_string(error), (long long)pos, (long long)count,
                  tpos, dur, path ? path : "(none)");
    } else {
        MLOG_INFO("end-file: reason=%s pos=%lld/%lld t=%.1f/%.1f path=%s",
                  rs, (long long)pos, (long long)count, tpos, dur,
                  path ? path : "(none)");
    }
    mpv_free(path);
}

QString PlayerViewModel::loadErrorText(int code) const {
    // mpv 的错误码是"事实"，但显示文本必须是我们自己的（要进 i18n）。
    // 只覆盖载入阶段实际可能出现的码；其余归到通用文案。
    switch (code) {
    case MPV_ERROR_UNKNOWN_FORMAT:    return tr("Unrecognized format");
    case MPV_ERROR_NOTHING_TO_PLAY:   return tr("Nothing to play");
    case MPV_ERROR_LOADING_FAILED:    return tr("Could not load the file");
    case MPV_ERROR_UNSUPPORTED:       return tr("Not supported");
    case MPV_ERROR_AO_INIT_FAILED:    return tr("Audio output failed to start");
    case MPV_ERROR_VO_INIT_FAILED:    return tr("Video output failed to start");
    case MPV_ERROR_INVALID_PARAMETER: return tr("Invalid request");
    case MPV_ERROR_NOT_IMPLEMENTED:   return tr("Not implemented");
    case MPV_ERROR_NOMEM:             return tr("Out of memory");
    default:
        return pendingOpenIsNetwork_ ? tr("Could not open the stream")
                                     : tr("Could not open the file");
    }
}

void PlayerViewModel::noteLoadFailed(qint64 entryId, int error) {
    // 由 vfx-error 触发的停播已经给出更准确的卡片（显存/内存/驱动）——
    // mark_failed/END_FILE 随后的通用"无法播放"不得覆盖它。
    if (vfxFatalStop_) {
        MLOG_INFO("noteLoadFailed ignored (playback already stopped by a VFX error)");
        return;
    }
    // mpv 的事实：这个条目载入失败（end-file reason=error，错误码见 error）。
    // 客户端只做两件事——把错误码挂到该条目上；单条目时把它显示出来。
    const QString path = entryPathById_.value(entryId);
    const bool isDir = !path.isEmpty() && QFileInfo(path).isDir();
    if (!path.isEmpty())
        entryErrors_.insert(path, error);

    // 单条目（打开单个文件/文件夹，没有列表可参考）→ 才弹错误卡。
    // 多条目时 mpv 会继续；是否停下由 mpv 自己决定（全失败时它会 idle），
    // 我们只在列表里给该条目打标，不打断播放。
    if (playlistCount_ <= 1) {
        // 目录 + "无法识别格式" = 空文件夹：文案用它自己的说法，
        // 而不是把 mpv 的 "unrecognized file format" 当成播放错误展示。
        const bool emptyFolder = isDir && error == MPV_ERROR_UNKNOWN_FORMAT;
        setMediaPhase(3, emptyFolder ? QString() : loadErrorText(error),
                      emptyFolder);
        // 失败时把画面置黑：否则错误卡片后面还停在上一段的最后一帧。
        emit playlistEmptied();
    } else {
        refreshPlaylistErrors();
    }
}

void PlayerViewModel::refreshPlaylistErrors() {
    QVector<int> errs(playlistModel_.count(), 0);
    for (int i = 0; i < playlistModel_.count(); i++)
        errs[i] = entryErrors_.value(playlistModel_.pathAt(i), 0);
    playlistModel_.setErrors(errs);
}

bool PlayerViewModel::previewUnavailable() const {
    // 实例报过错且当前没有可用源 → 气泡显示"无法获取"（面板形态/尺寸不变）
    return preview_ && previewActive_ && !preview_->hasSource() &&
           !preview_->lastError().isEmpty();
}

bool PlayerViewModel::previewReady() const {
    return preview_ && previewActive_ && preview_->hasSource();
}

void PlayerViewModel::onDiscPlaylist(int playlist) {
    if (playlist == discPlaylist_)
        return;
    discPlaylist_ = playlist;
    // 只对蓝光有意义（DVD 没有 playlist）。这条行同时是"盘真的在播某条时间轴"
    // 的信号：未进入正片（盘菜单/首播）时也会来，按 discMenuActive_ 过滤。
    MLOG_INFO("disc: playlist %d (main instance)", playlist);
    updatePreviewSource();
}

void PlayerViewModel::forgetDiscPlaylist() {
    if (discPlaylist_ < 0)
        return;
    discPlaylist_ = -1;
    MLOG_VERBOSE("disc: playlist forgotten (source change)");
    // 立刻收回：新盘/新源载入后再由 `bd-playlist:` 补上（不收回的话会拿旧盘的
    // 号去开新盘——`bd://mpls/5//<新盘>` 打 "Couldn't start playlist '00005'"）。
    updatePreviewSource();
}

QString PlayerViewModel::dvdPreviewSource() const {
    if (lastPath_.isEmpty() || editions_.isEmpty())
        return QString();
    // `dvd://<title>/<device>`（title 0 起，与 stream_dvdnav.c 的 open_s 解析一致）。
    // ⚠ 必须带 title：不带时 dvdnav 从**首播（first-play）**开始，时间轴与正在播的
    // 正片不是同一条（本机测试盘：普通路径 = 33.8s 首播，正片 title 1:50:00）。
    // 预览实例因此会 seek 到错误的位置、整片缩略图全黑——这条 URL 是它的唯一依据，
    // 与蓝光用 `bd://mpls/<N>` 同一个思路。
    const int ed = currentEdition_;
    if (ed < 0 || ed >= editions_.size())
        return QString();   // 还不知道在播哪条 title：宁可不预览，也不给错画面
    return QStringLiteral("dvd://%1/%2").arg(ed).arg(lastPath_);
}

QString PlayerViewModel::discPreviewSource() const {
    if (discPlaylist_ < 0 || lastPath_.isEmpty())
        return QString();
    const QString device = blurayDeviceFor(lastPath_);
    if (device.isEmpty())
        return QString();
    // 与 stream_bluray.c 的 URL 解析对齐：`bd://mpls/<n>/<device>`；设备是绝对
    // 路径（前导 `/`）时就成了 `mpls/<n>//abs/path`，正是它的分隔形态。
    return QStringLiteral("bd://mpls/%1/%2").arg(discPlaylist_).arg(device);
}

void PlayerViewModel::updatePreviewSource() {
    if (!preview_) return;
    const bool haveVideo = videoWidth_.load() > 0 && videoHeight_.load() > 0;
    const QString path = lastPath_;
    // 网络流**允许**，且**不再预先判断是不是直播**（用户 2026-11-30 定）：
    // 直播的判据（`seekable`、`duration` 增长…）都不可靠——实测 bilibili 直播
    // `seekable=yes`、`partially-seekable=no`，`duration` 还在涨；而 HLS 点播的
    // `duration` 也可能暂时未知。所以这里不做任何"是不是直播"的判断：**能不能
    // 出图完全由取帧结果决定**——预览实例开一次、seek 成功就出图（直播的滑动
    // 窗口内照样能取到过去的画面），seek 失败就只显示时间气泡（预览实例自己的
    // seek 看门狗会放弃，不会卡住面板）。
    // 光盘源：预览实例**绝不打开光盘路径本身**（2026-11-29 崩溃根因，勿删）：
    // 一张盘是一个 libdvdread/libdvdnav 句柄，而 libdvdread（<= 7.1.1）的输入
    // 后端是**进程级全局函数指针**（dvdinput_open/seek/read 各只有一个，
    // `dvdinput_setup()` 按盘类型改写）。同一个进程里第二个 mpv 再开同一张盘，
    // 就会把后端从 builtin 切到 libdvdcss，另一个活着的句柄里 dvdcss==NULL →
    // `dvdcss_seek(NULL)` 段错误（崩溃栈 UDFFindFile→dvdcss_seek，rdi=0；本机
    // libdvdread 编译时没有 DVD-Audio 头，`DVDOpenAudio` 走 builtin，另一次打开
    // 走 css → 混用即崩）。预览已经整体搬到**子进程**（PreviewWorker），所以这
    // 条不再靠"不预览"来规避；但仍然只给预览两种**可定位**的源：
    //  · 蓝光 → `bd://mpls/<主实例当前 playlist>/<设备>`：纯 libbluray、零
    //    libdvdread，且直接开正在播的那条 playlist（不走盘菜单/导航）。playlist
    //    号来自主实例的 `bd-playlist:` 行（onDiscPlaylist）——title 索引在 BD-J
    //    盘上不可靠，不能当键（见 AGENTS「光盘」）。
    //  · DVD → 没有 playlist 概念（discPlaylist_ 恒 -1），只能开盘本身；由
    //    **子进程**后端去开 `dvd://<title>/<device>`（title 号来自主实例的
    //    `current-edition`，见 dvdPreviewSource 与 PreviewWorker.h）。
    // 盘菜单期间（discMenuActive_）也不喂：那时播的是菜单 playlist，取出来的只是
    // 菜单背景；正片开始后 `bd-playlist:` / `current-edition` 会再来一条
    //（缩略图只对正片有意义）。
    const bool discLike = isDiscPath(path);
    const QString discSrc = discLike ? discPreviewSource() : QString();
    // DVD（盘上拿不到 bd://mpls/<n>，即没有 Blu-ray playlist）：只能开盘本身，
    // 用 `dvd://<title>/<device>` 指到正在播的那条 title（见 dvdPreviewSource）。
    const bool dvdDisc = discLike && discSrc.isEmpty();
    const QString dvdSrc = dvdDisc ? dvdPreviewSource() : QString();
    const bool discReady = !discLike ||
        (!discMenuActive_ && (dvdDisc ? !dvdSrc.isEmpty() : !discSrc.isEmpty()));

    // 兜底：mpv 说这是盘（`file-format == "disc"`）但路径侧没认出 → 也不喂。
    // 宁可这段时间不出图，也不能让预览实例去开一张盘（见上面的崩溃根因）。
    const bool discUnsafe = discSource_ && !discLike;
    const bool usable = previewEnabled_ && previewThumbnails_ && fileLoaded_ &&
                        !path.isEmpty() && haveVideo &&
                        discReady && !discUnsafe;

    PreviewParams p;
    p.shortEdge = thumbRenderShortEdge();
    // 网络源**懒加载**（用户 2026-11-15 定）：没悬停过就不让预览实例去 load，
    // 免得不悬停也把同一路流拉第二遍。悬停一次后 previewWanted_ 置真，
    // 本次文件内保持载入（拖动/反复悬停都命中缓存）。
    // 光盘也**懒加载**：只有用户真的悬停进度条，才去开第二条 playlist——
    // 盘还在播首播/菜单时不去多开一个 reading 会话（省掉启动期的第二次打开 +
    // AACS 握手），代价是首次悬停要等这次打开（大头仍然是每次 seek）。
    // ⚠ 不因为"失败"而隐藏面板：面板形态固定（无图时是时间气泡），
    // 开不开缩略图由「界面 → 缩略图」开关决定，不随某个源的成功/失败变脸。
    //
    // 网络源的**实际播放地址**用主实例已解析出的 `stream-open-filename`
    //（mpv 的 ytdl_hook 会把它做成自包含的 `edl://`：内含签名直链 + 请求头，
    //  bilibili 与 YouTube 实测都是这种形态），预览实例直接开它即可 ——
    // 于是**不再跑第二次 yt-dlp**（也就绕开了"预览实例没有 cookie"和
    // `ytdl-format=worst` 在部分站点不存在这两个坑）。拿不到解析结果时才退回
    // 自解析（最后手段）。
    // 网络源：只用主实例解析出来的 `stream-open-filename`。解析还没到位
    //（刚 loadfile、ytdl_hook 还在跑）时**什么都不做**——等它的观察器回调
    // 再进来一次；绝不让预览实例自己跑 yt-dlp（它拿不到 cookie，`worst`
    // 这种格式也未必存在，2026-11-15 就是这么一直出不了图的）。
    const bool resolved = !networkSource_ || !openFilename_.isEmpty();
    // DVD 的预览源就是盘本身（交给子进程去开）；蓝光走 bd://mpls/<n>。
    const QString src = networkSource_ ? openFilename_
                                       : (discLike ? (dvdDisc ? dvdSrc : discSrc) : path);
    const bool deferLoad = (networkSource_ || discLike) && !previewWanted_;
    p.path = (usable && !deferLoad && resolved) ? src : QString();
    p.ytdl = false;
    p.userAgent = previewUserAgent_;
    p.headers = previewHeaders_;
    p.rotate = rotMode_.load();
    p.hdr = videoHdr_;

    // 诊断（低频，仅 -v）：预览为什么这次不装载/装载什么
    MLOG_VERBOSE("preview: update net=%d wanted=%d defer=%d resolved=%d active=%d "
                 "edl=%d disc=%d playlist=%d menu=%d path=%s",
                 networkSource_ ? 1 : 0, previewWanted_ ? 1 : 0, deferLoad ? 1 : 0,
                 resolved ? 1 : 0, usable ? 1 : 0, int(openFilename_.size()),
                 discLike ? 1 : 0, discPlaylist_, discMenuActive_ ? 1 : 0,
                 (p.path.isEmpty() ? "(none)" : "set"));

    const int layout = stereoLayout_.load();   // -1 = 3D 未激活
    if (layout >= 0) {
        // 3D 输出：缩略图取单眼（默认左/上眼；预览面板在桌面窗口，是 2D UI，
        // 不需要逐眼复制）。half = 源里每眼已被压扁，实例内会还原宽高比。
        p.eye = 0;
        p.layout = layout;
        p.half = stereoHalf_.load() != 0;
    } else if (eyeMode_.load() == 1 || eyeMode_.load() == 2) {
        // 单眼看片（vf_eye 已把画面裁成一只眼）：缩略图跟随同一只眼。
        // The thumbnailer crops with its own lavfi chain, so this does not
        // depend on the CUDA-only vf_eye filter.
        p.eye = eyeMode_.load() - 1;
        p.layout = eyeLayout_.load();
        p.half = eyeHalf_.load() != 0;
    } else {
        p.eye = -1;
    }

    if (previewActive_ != usable) {
        previewActive_ = usable;
        emit previewStateChanged();
    }
    preview_->setParams(p);
    // "刚变可用"这一刻也要补发：文件载入是异步的，两条路径先后不定
    //（实例先载入完、预览后变可用 → 只靠 stateChanged 补发会漏掉）。
    maybeReplayDeferredPreview();
}

void PlayerViewModel::maybeReplayDeferredPreview() {
    if (pendingPreviewMs_ < 0 || !preview_ || !previewActive_)
        return;
    if (!preview_->hasSource()) {
        // 还没装载：这次滞留的悬停就是"用户想看"的证据 → 允许立刻开始懒加载
        //（装载完成会再走 stateChanged 回到这里补发）。
        // 网络与光盘都是懒加载（见 updatePreviewSource）。
        if ((networkSource_ || isDiscPath(lastPath_)) && !previewWanted_) {
            previewWanted_ = true;
            updatePreviewSource();
        }
        return;
    }
    const qint64 ms = pendingPreviewMs_;
    pendingPreviewMs_ = -1;
    MLOG_INFO("preview: replay deferred hover request (%.1fs)", double(ms) / 1000.0);
    preview_->request(ms);
}

void PlayerViewModel::requestPreview(qint64 ms) {
    if (!preview_) return;
    MLOG_VERBOSE("preview: hover %.1fs (net=%d wanted=%d active=%d)", double(ms) / 1000.0,
                 networkSource_ ? 1 : 0, previewWanted_ ? 1 : 0, previewActive_ ? 1 : 0);
    // 网络源/光盘懒加载：第一次悬停才让预览实例去 load（之后本文件内保持）。
    // ⚠ 这一步必须在"是否就绪"判断**之前**：实测（2026-11-15，b 站）进入播放
    // 瞬间就悬停时，edl 还没解析出来，旧代码在这里直接 return，连"想看"都没记，
    // 结果整段只有时间气泡，必须再动一次鼠标才出图。
    // ⚠ 网络源还要先过"停留门控"（kNetworkPreviewDwellMs）：扫过进度条的悬停
    // 不值得在远端多开一路连接，等指针停住再开。
    if ((networkSource_ || isDiscPath(lastPath_)) && !previewWanted_) {
        if (networkSource_) {
            startNetworkPreviewDwell(ms);
            return;
        }
        previewWanted_ = true;
        updatePreviewSource();
    }
    if (!previewActive_) {
        pendingPreviewMs_ = ms;   // 实例就绪后补发（不是失败重试）
        return;
    }
    pendingPreviewMs_ = -1;
    preview_->request(ms);
}

void PlayerViewModel::cancelPreview() {
    pendingPreviewMs_ = -1;
    // 指针离开：还没到停留门控就取消掉（扫过进度条不该在远端留下连接）。
    pendingNetworkHoverMs_ = -1;
    previewDwellTimer_.stop();
    if (preview_) preview_->cancel();
}

void PlayerViewModel::startNetworkPreviewDwell(qint64 ms)
{
    pendingNetworkHoverMs_ = ms;
    if (!previewDwellTimer_.isActive()) {
        previewDwellTimer_.start();
        MLOG_VERBOSE("preview: network hover, waiting %dms before opening a second connection",
                     kNetworkPreviewDwellMs);
    }
}

void PlayerViewModel::onPreviewDwellTimeout()
{
    if (pendingNetworkHoverMs_ < 0 || previewWanted_ || !networkSource_)
        return;
    const qint64 ms = pendingNetworkHoverMs_;
    pendingNetworkHoverMs_ = -1;
    previewWanted_ = true;
    // 滞留的悬停交给"实例就绪后补发"那条路径（maybeReplayDeferredPreview），
    // 子进程启动/拉流都发生在它之后。
    pendingPreviewMs_ = ms;
    MLOG_INFO("preview: network hover held %dms - loading preview source (%d bytes url)",
              kNetworkPreviewDwellMs, int(openFilename_.size()));
    updatePreviewSource();
}

int PlayerViewModel::thumbRenderWidth() const {
    // 渲染（物理）宽（16:9 等效）：RPC 显式覆盖优先，否则"逻辑宽 × DPR"。
    if (thumbWidthOverride_ > 0)
        return thumbWidthOverride_;
    const qreal dpr = dpr_ > 0.0 ? dpr_ : 1.0;
    return std::max(1, int(std::lround(kThumbLogicalWidth * dpr)));
}

int PlayerViewModel::thumbRenderShortEdge() const {
    // 预览实例按**短边**定尺寸（长边由画面宽高比算），16:9 时等于原来的渲染宽×9/16。
    return std::max(1, int(std::lround(double(thumbRenderWidth()) * 9.0 / 16.0)));
}

void PlayerViewModel::setPreviewThumbWidth(int px) {
    // 显式覆盖（RPC `set-preview-width`）：只给测试/脚本用，单位是**渲染像素**
    // （跳过 DPR 换算），不落盘、不参与任何自动决策（窗口/屏幕缩放不会改它）。
    px = std::clamp(px, 160, 640);
    thumbWidthOverride_ = px;
    if (previewThumbWidth_ == px) return;
    previewThumbWidth_ = px;
    emit previewThumbWidthChanged();
    updatePreviewSource();   // 宽度变化 → 清缓存，下次请求按新宽度渲
}

void PlayerViewModel::noteDevicePixelRatio(qreal dpr) {
    // QML 上报所在窗口的 DPR（换屏/系统缩放会变）：渲染宽跟着变，逻辑宽不变。
    if (dpr <= 0.0 || qFuzzyCompare(dpr + 1.0, dpr_ + 1.0))
        return;
    dpr_ = dpr;
    if (thumbWidthOverride_ > 0)
        return;   // 测试覆盖优先，DPR 不影响渲染宽
    const int px = thumbRenderWidth();
    if (previewThumbWidth_ == px)
        return;
    previewThumbWidth_ = px;
    emit previewThumbWidthChanged();
    updatePreviewSource();   // 渲染宽变化 → 清缓存，下次请求按新宽度渲
}

void PlayerViewModel::setPreviewEnabled(bool on) {
    if (previewEnabled_ == on) return;
    previewEnabled_ = on;
    if (preview_) preview_->setEnabled(on);
    updatePreviewSource();
}

QString PlayerViewModel::formatTime(qint64 ms) const {
    return vsrClockFromMs(ms);   // single source of truth: TimeFormat.h
}

QString PlayerViewModel::chapterTitleAt(qint64 ms) const {
    const double t = double(ms) / 1000.0;
    QString title;
    for (const QVariant &v : chapters_) {
        const QVariantMap m = v.toMap();
        if (t + 1e-3 < m.value(QStringLiteral("time")).toDouble())
            break;   // chapter-list 按时间有序
        title = m.value(QStringLiteral("title")).toString();
    }
    return title;
}

void PlayerViewModel::setPreviewDebugHoverMs(int ms) {
    if (previewDebugHoverMs_ == ms) return;
    previewDebugHoverMs_ = ms;
    emit previewDebugHoverMsChanged();
    if (ms < 0) {
        cancelPreview();
    } else {
        setOverlaysVisible(true);   // 测试钩子同时把 UI 显示出来（否则抓不到面板）
        requestPreview(ms);
    }
}

void PlayerViewModel::setPreviewThumbnails(bool on) {
    if (previewThumbnails_ == on) return;
    previewThumbnails_ = on;
    emit previewThumbnailsChanged();
    saveSettings("previewThumbnails", on);
    if (!on) {
        cancelPreview();
        previewWanted_ = false;   // 重新打开后网络源同样从"第一次悬停"开始
    }
    // 关掉 → 预览实例卸载（不再解码）；打开 → 重新 loadfile，下次悬停即出图。
    updatePreviewSource();
    MLOG_INFO("preview: thumbnails %s", on ? "on" : "off (time bubble only)");
}

void PlayerViewModel::toggleUiElement(int id) {
    switch (id) {
    case 0: setPreviewThumbnails(!previewThumbnails_); break;
    case 1: setMenuHideInvalid(!menuHideInvalid_); break;
    case 2: setShow3dMenu(!show3dMenu_); break;
    default: break;
    }
}

bool PlayerViewModel::toggleUpHdr() {
    const bool on = !upHdrEnabled_.load();
    setUpHdrEnabled(on);
    return on;
}

void PlayerViewModel::setShow3dMenu(bool on) {
    if (show3dMenu_ == on) return;
    show3dMenu_ = on;
    emit show3dMenuChanged();
    saveSettings("show3dMenu", on);
}

void PlayerViewModel::setNetworkAutoMatch(bool on) {
    if (networkAutoMatch_ == on) return;
    networkAutoMatch_ = on;
    emit networkAutoMatchChanged();
    saveSettings("networkAutoMatch", on);
    resetNetworkAutoMeasure();
    applyNetworkStreamRawOptions();
    MLOG_INFO("network match: automatic stream selection %s", on ? "on" : "off");
}

void PlayerViewModel::setNetworkLowFpsDowngrade(bool on) {
    if (networkLowFpsDowngrade_ == on) return;
    networkLowFpsDowngrade_ = on;
    networkAutoEnabled_.store(on);
    emit networkLowFpsDowngradeChanged();
    saveSettings("networkLowFpsDowngrade", on);
    resetNetworkAutoMeasure();
    MLOG_INFO("network auto: auto downgrade %s", on ? "on" : "off");
}

void PlayerViewModel::initNetworkStreamOptions(const std::string &base_raw,
                                               const std::string &sort_append,
                                               bool supported)
{
    networkBaseRawOptions_ = base_raw;
    networkSortRawAppend_ = sort_append;
    networkAutoMatchSupported_ = supported && !sort_append.empty();
}

void PlayerViewModel::applyNetworkStreamRawOptions() {
    if (!mpv_) return;
    std::string raw = networkBaseRawOptions_;
    const bool sort_on = networkAutoMatchSupported_ && networkAutoMatch_;
    if (sort_on && !networkSortRawAppend_.empty()) {
        if (!raw.empty() && raw.back() != ',') raw += ',';
        raw += networkSortRawAppend_;
    }
    // mpv's option subtree is writable at runtime; ytdl_hook reads it on the next
    // network file, so this changes future videos without reloading the current one.
    mpv_->setPropertyStringAsync("options/ytdl-raw-options", raw);
    MLOG_INFO("network match: ytdl format-sort %s", sort_on ? "on" : "off");
}

void PlayerViewModel::setEditionAuto() {
    if (!mpv_ || !networkAutoMatchSupported_ || !networkAutoMatch_ ||
        editions_.isEmpty())
        return;
    if (!editionPinned_ && autoSwitchPending_ < 0) return;

    manualEdition_ = -1;
    editionPinned_ = false;
    emit networkSelectionAutoChanged();
    saveTrackMemory();
    autoExhausted_ = false;
    autoSwitchPending_ = -1;
    resetNetworkAutoMeasure();
    const int target = editions_.first().toMap().value(QStringLiteral("id")).toInt();
    if (target == currentEdition_) {
        MLOG_INFO("network match: automatic selection restored (edition %d)", target);
        return;
    }
    autoSwitchPending_ = target;
    MLOG_INFO("network match: automatic selection restored -> edition %d", target);
    mpv_->setPropertyInt64Async("edition", target);
}

void PlayerViewModel::setMenuHideInvalid(bool on) {
    if (menuHideInvalid_ == on) return;
    menuHideInvalid_ = on;
    emit menuHideInvalidChanged();
    saveSettings("menuHideInvalid", on);
}
