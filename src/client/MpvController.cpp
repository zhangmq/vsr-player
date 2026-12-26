#include "MpvController.h"
#include <mpv/render_gl.h>
#include "FrucBackend.h"
#include "Log.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
static double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

std::string MpvController::watchLaterDir() {
    const char *home = getenv("HOME");
    if (!home || !*home)
        return std::string();
    // 独立目录：不污染系统 mpv 配置（~/.config/mpv）
    return std::string(home) + "/.config/vsr-player/watch_later";
}

bool MpvController::init(VkInstance inst, VkPhysicalDevice pd, VkDevice dev,
                         uint32_t qfi, bool benchmark, const char *hwdec,
                         const char *vf_opt,
                         const std::vector<std::pair<std::string, std::string>> &passthrough,
                         const VkPhysicalDeviceFeatures2 *features,
                         const char *const *dev_exts, int num_dev_exts,
                         int drm_render_fd) {
    mpv_ = mpv_create();
    if (!mpv_) { MLOG_ERR("mpv_create failed"); return false; }
    MLOG_INFO("mpv_create ok");

    mpv_vulkan_init_params vkp = {};
    vkp.instance            = inst;
    vkp.physical_device     = pd;
    vkp.device              = dev;
    vkp.get_proc_addr       = (PFN_vkGetInstanceProcAddr)vkGetInstanceProcAddr;
    vkp.graphics_queue_family = (int)qfi;
    vkp.graphics_queue_index  = 0;
    vkp.graphics_queue_count  = 1;
    vkp.features            = const_cast<VkPhysicalDeviceFeatures2*>(features);
    vkp.extensions          = dev_exts;
    vkp.num_extensions      = num_dev_exts;

    mpv_set_option_string(mpv_, "vo", "libmpv");
    // Only the resume position belongs to mpv. Every other per-file value
    // (volume, speed, track selection, subtitle visibility/delays, network
    // stream, aspect/rotation/deinterlace) is owned by the client; keeping
    // mpv's default watch-later list would restore stale values on top of it.
    {
        const int wl_rc = mpv_set_option_string(mpv_, "watch-later-options", "start");
        if (wl_rc < 0)
            MLOG_ERR("watch-later-options=start rejected: %s", mpv_error_string(wl_rc));
    }
    if (hwdec && *hwdec) {
        // Policy lives in main.cpp: "nvdec" when a CUDA device matches the
        // Vulkan device we render with (zero-copy path), "auto-safe" (mpv's
        // whitelisted autoprobe: nvdec before vaapi before drm) otherwise, and
        // "no" for --no-hwaccel. auto-unsafe is never used: it tries Vulkan
        // video decode (VK_KHR_video_decode_queue) first, and on drivers where
        // that probe fails AV1 does not fall back to nvdec ("Failed to get
        // pixel format").
        mpv_set_option_string(mpv_, "hwdec", hwdec);
    }
    if (vf_opt && *vf_opt) {
        // ⚠ 返回值必须检查：链里任何一个滤镜名在当前 libmpv 里不存在（例如滤镜
        // 没被注册的历史构建）都会让整条 vf 被 mpv 丢掉，AI 全静默直通、界面
        // 不报任何错。这里至少留一条 ERR + 明确原因。
        const int vf_rc = mpv_set_option_string(mpv_, "vf", vf_opt);
        if (vf_rc < 0) {
            // 两种可能，日志里都要能区分：
            //  · libmpv 用 -Dno_rtx=true 构建（无 N 卡测试安装）→ 预期行为，WARN；
            //  · 正常构建但滤镜漏注册（2026-11-28 的回归）→ 必须当 ERR 查。
            MLOG_ERR("mpv rejected the vf chain (%s): %s",
                     mpv_error_string(vf_rc), vf_opt);
            MLOG_WARN("playing without AI. Expected for a -Dno_rtx=true build; "
                      "otherwise the filters are missing from libmpv "
                      "(check: mpv --vf=help lists hwup/vsr/vfg/truehdr)");
        }
    }
    for (const auto &kv : passthrough)
        mpv_set_option_string(mpv_, kv.first.c_str(), kv.second.c_str());

    if (benchmark) {
        mpv_set_option_string(mpv_, "terminal", "no");
        mpv_set_option_string(mpv_, "audio", "no");
        mpv_set_option_string(mpv_, "untimed", "yes");
        mpv_set_option_string(mpv_, "video-sync", "display-desync");
        mpv_set_option_string(mpv_, "framedrop", "no");
        // 基准测量口径：禁用位置恢复（mpv 默认 resume-playback=yes，
        // 会按 watch_later 恢复起始位置 → 时长/吞吐失真）
        mpv_set_option_string(mpv_, "resume-playback", "no");
        // 全静默 + 例外：仅保留插帧滤镜的 status 通道（状态行 → OSD
        // 插帧状态；其余模块 no 保持测量口径）。模块名 = 滤镜名（mpv
        // filters/filter.c 用 info->name 建日志前缀），随后端分支，
        // 见 FrucBackend.h。
        mpv_set_option_string(mpv_, "msg-level", fruc::kMsgLevelBenchmark);
    } else {
        // 默认只输出 status 及以上（status=播放状态行——插帧滤镜的状态
        // 行（"<滤镜>-status:"）走该级别；info=状态变更节点，warn/err/fatal
        // 默认可见）。msg-level 在 log callback 之前过滤（mp_msg_test），
        // 必须提到 status 才能让 request_log_messages("status") 收到
        // 状态行。调试需要更细日志时 --msg-level all=v|dbg。
        mpv_set_option_string(mpv_, "msg-level", "all=status");
        // Drop late source frames before the VFX chain instead of at the VO.
        // The VO's late-frame drop path degrades behind playback to 10 FPS
        // (vo.c), which turns a small VFX budget overrun into single-digit
        // display FPS. The decoder-wrapper overlay implements the decoder
        // framedrop budget as explicit pre-filter drops; VO dropping is
        // disabled here so it cannot override that budget.
        mpv_set_option_string(mpv_, "framedrop", "decoder");
        // 关闭 mpv 自身 OSD：seek 进度/音量条等由 Qt UI 呈现，
        // mpv 的 seek OSD（osd-level=1 默认）会叠加显示进度。
        mpv_set_option_string(mpv_, "osd-level", "0");
        // ── 播放器完整性：位置记忆 + 字幕自动加载 ──────────────
        // watch-later 用独立目录（不污染系统 mpv 配置 ~/.config/mpv）。
        // 目录来源 = watchLaterDir()——与 PlayerViewModel::hasResumeState()
        // 查找条目同一事实源（改路径等于同时改"有无历史进度"的判定）。
        std::string wl = watchLaterDir();
        if (!wl.empty())
            mpv_set_option_string(mpv_, "watch-later-directory", wl.c_str());
        mpv_set_option_string(mpv_, "save-position-on-quit", "yes");
        mpv_set_option_string(mpv_, "resume-playback", "yes");
        // 启动暂停/自动载入**不在这里**：无参数启动且有历史进度时，客户端
        // 根本不载入媒体（main.cpp idle 启动 + restorePlaylistIdle），按播放
        // 才 loadfile——mpv 届时照常应用 watch_later 的 start 恢复位置。
        // 用户显式 `-- --pause=yes` 走上方的 passthrough（mpv 选项，命令行
        // 优先），此时照旧载入并停在暂停态。
        // 同名字幕自动加载（exact：同名精确，fuzzy 易误配）
        mpv_set_option_string(mpv_, "sub-auto", "exact");
        mpv_set_option_string(mpv_, "autoload-files", "yes");
    }

    int advanced = 1;
    // mpv 的 vaapi 互操作要用 DRM render node 建 VA display
    // （hwdec_vaapi.c: create_drm_va_display() 读 "drm_params_v2"）；不给它
    // 就只能走 vaapi-copy（GPU 解码 + 下载），即"硬解但非零拷贝"。
    mpv_opengl_drm_params_v2 drm_params = {};
    drm_params.fd = -1;
    drm_params.crtc_id = -1;
    drm_params.connector_id = -1;
    drm_params.render_fd = drm_render_fd;
    mpv_render_param mrp[] = {
        {MPV_RENDER_PARAM_API_TYPE, (void*)MPV_RENDER_API_TYPE_VULKAN},
        {MPV_RENDER_PARAM_VULKAN_INIT_PARAMS, &vkp},
        {MPV_RENDER_PARAM_DRM_DISPLAY_V2, &drm_params},
        {MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced},
        {MPV_RENDER_PARAM_INVALID, nullptr}
    };
    double t1 = now();
    int e = mpv_render_context_create(&mctx_, mpv_, mrp);
    double t2 = now();
    if (e < 0) { MLOG_ERR("mpv_render_context_create: %s", mpv_error_string(e)); return false; }
    MLOG_INFO("render_context_create: %.0fms", (t2 - t1) * 1000.0);

    t1 = now();
    e = mpv_initialize(mpv_);
    t2 = now();
    if (e < 0) { MLOG_ERR("mpv_initialize: %s", mpv_error_string(e)); return false; }
    MLOG_INFO("mpv_initialize: %.0fms", (t2 - t1) * 1000.0);

    // mpv 内部日志 → MPV_EVENT_LOG_MESSAGE 事件（事件线程转发 stderr）：
    // 请求 status 及以上——比 info 多收 MSGL_STATUS（播放状态行），插帧
    // 滤镜的状态行走该级别（周期性报告，非状态变更）；benchmark 请求
    // "no" 全静默（与 all=no 对齐）。不用 log-file——其过滤级别下限是
    // MSGL_DEBUG，会绕过 msg-level 把 verbose/debug 全灌进 stderr。
    // benchmark：仍请求 status（插帧滤镜的 status 通道已单独开——状态行
    // 供 OSD；其余模块被 all=no 过滤，转发量仅该状态行）
    mpv_request_log_messages(mpv_, "status");

    // Per-file vf chain selection (Dolby Vision) — see
    // PlayerViewModel::vfChainForPreloadedFile(). `on_preloaded` is the only
    // point where the demuxer has opened the file (so track-list, and with it
    // the DV profile, is available) while the video chain does not exist yet,
    // which is what makes a chain swap here free of a mid-playback rebuild.
    {
        const int hr = mpv_hook_add(mpv_, 0, "on_preloaded", 1);
        if (hr < 0)
            MLOG_WARN("mpv_hook_add(on_preloaded) failed: %s", mpv_error_string(hr));
    }

    return true;
}

void MpvController::destroy() {
    // 摘除 update 回调——防御：render_context_free 期间 VO 线程仍可能
    // 触发 update（free 内部按 null 处理），不能打到外部对象。
    clearUpdateCallback();
    // Stop event thread first — it holds the only mpv_wait_event caller.
    eventsRunning_.store(false);
    if (eventThread_.joinable()) {
        mpv_wakeup(mpv_);  // interrupt mpv_wait_event
        eventThread_.join();
    }
    if (mctx_) { mpv_render_context_free(mctx_); mctx_ = nullptr; }
    if (mpv_)  { mpv_terminate_destroy(mpv_); mpv_ = nullptr; }
}

void MpvController::startEvents(std::function<void(mpv_event *)> handler) {
    eventHandler_ = std::move(handler);
    eventsRunning_.store(true);
    eventThread_ = std::thread(&MpvController::eventLoop, this);
}

void MpvController::stopEvents() {
    eventsRunning_.store(false);
    if (eventThread_.joinable()) {
        mpv_wakeup(mpv_);  // interrupt mpv_wait_event
        eventThread_.join();
    }
}

void MpvController::eventLoop() {
    // 周期任务（OSD 拉取推送等）按时间间隔节流调用——不能依赖
    // MPV_EVENT_NONE：播放中属性观察事件流密集（estimated-frame-count
    // 每解码一帧变化一次），wait_event 几乎总是立即返回事件不超时，
    // NONE 只在毫秒级间隙出现（实测 osdPoll 5s 仅触发 1 次）。
    auto lastPoll = std::chrono::steady_clock::now();
    while (eventsRunning_.load()) {
        mpv_event *ev = mpv_wait_event(mpv_, 0.1);
        auto now = std::chrono::steady_clock::now();
        if (idlePollCb_ && now - lastPoll >= std::chrono::milliseconds(100)) {
            idlePollCb_();   // 事件线程执行，调 mpv API 安全
            lastPoll = now;
        }
        if (ev->event_id == MPV_EVENT_NONE)
            continue;
        if (ev->event_id == MPV_EVENT_LOG_MESSAGE) {
            // mpv 内部日志转发 stderr（级别由 request_log_messages 过滤，
            // 默认 status 及以上；benchmark 请求 "no" 不产生该事件）。
            // 状态行先经 logCb_（客户端提取结构化状态，插帧滤镜的
            // "<滤镜>-status:" 行，前缀随后端分支，见 FrucBackend.h）。
            auto *lm = (mpv_event_log_message *)ev->data;
            // mpv 自己的播放进度状态行（AV: ...，每秒一行）转发无价值——
            // 客户端 stderr 只转发真正的日志（非 status 前缀）；状态行
            // 内容由 logCb_ 消费后进 OSD。
            // The callback sees **every** forwarded message: not all of the
            // structured channels are at "status" level (the filters' vfx-error
            // line is MSGL_ERR). Status lines are consumed by logCb_ (OSD);
            // everything else is forwarded to stderr exactly as before.
            if (logCb_)
                logCb_(lm->text);
            if (strcmp(lm->level, "status") != 0)
                fprintf(stderr, "[mpv %s] %s", lm->level, lm->text);
            continue;
        }
        if (ev->event_id == MPV_EVENT_SHUTDOWN)
            break;
        if (ev->event_id == MPV_EVENT_PROPERTY_CHANGE) {
            auto *pc = (mpv_event_property *)ev->data;
            // 同名属性可注册多个观察者（合法 mpv 用法），逐个分发
            for (const auto &o : propObs_) {
                if (o.name == pc->name) o.cb();
            }
            continue;
        }
        if (ev->event_id == MPV_EVENT_HOOK) {
            auto *hk = (mpv_event_hook *)ev->data;
            // mpv's playback is blocked until this hook is continued, so the
            // continue must happen on every path (no callback, rejected chain,
            // ...). The property set below is synchronous and the core services
            // it while waiting for the hook (it is idling in the play loop).
            if (preloadChainCb_ && hk->name && !strcmp(hk->name, "on_preloaded")) {
                std::optional<std::string> chain = preloadChainCb_();
                if (chain) {
                    const int r = mpv_set_property_string(mpv_, "vf", chain->c_str());
                    if (r < 0)
                        MLOG_ERR("vf chain rejected (%s): %s", mpv_error_string(r),
                                 chain->c_str());
                }
            }
            mpv_hook_continue(mpv_, hk->id);
            continue;
        }
        if (eventHandler_)
            eventHandler_(ev);
    }
}

// ── Generic property access ────────────────────────────────────────────

int64_t MpvController::propertyInt64(const char *name) {
    int64_t v = 0;
    mpv_get_property(mpv_, name, MPV_FORMAT_INT64, &v);
    return v;
}

double MpvController::propertyDouble(const char *name) {
    double v = 0;
    mpv_get_property(mpv_, name, MPV_FORMAT_DOUBLE, &v);
    return v;
}

bool MpvController::propertyFlag(const char *name) {
    int v = 0;
    mpv_get_property(mpv_, name, MPV_FORMAT_FLAG, &v);
    return v != 0;
}

std::string MpvController::propertyString(const char *name) {
    char *s = nullptr;
    if (mpv_get_property(mpv_, name, MPV_FORMAT_STRING, &s) < 0 || !s)
        return {};
    std::string out(s);
    mpv_free(s);
    return out;
}

bool MpvController::setPropertyString(const char *name, const std::string &value) {
    return mpv_set_property_string(mpv_, name, value.c_str()) >= 0;
}

bool MpvController::propertyStringIfAvailable(const char *name, std::string &out) {
    char *s = nullptr;
    if (mpv_get_property(mpv_, name, MPV_FORMAT_STRING, &s) < 0 || !s)
        return false;
    out.assign(s);
    mpv_free(s);
    return true;
}

// ── Async property set / command ───────────────────────────────────────
// 主线程调用不阻塞：请求投递到 mpv 核心队列异步执行。参数在调用时
// 同步复制（mpv_set_property_async → m_option_copy；mpv_command_async
// → mp_input_parse_cmd_strv），无保活需求。失败（投递错误）记日志。

bool MpvController::setPropertyDoubleAsync(const char *name, double value) {
    int e = mpv_set_property_async(mpv_, 0, name, MPV_FORMAT_DOUBLE, &value);
    if (e < 0)
        MLOG_ERR("setPropertyAsync(\"%s\") failed: %s", name, mpv_error_string(e));
    return e >= 0;
}

bool MpvController::setPropertyStringAsync(const char *name, const std::string &value) {
    // MPV_FORMAT_STRING 的 data 约定是 char**（指针地址）——传 c_str()
    // 会被 m_option_copy 当指针读取（崩溃根因，2026-08-06）
    const char *v = value.c_str();
    int e = mpv_set_property_async(mpv_, 0, name, MPV_FORMAT_STRING, &v);
    if (e < 0)
        MLOG_ERR("setPropertyAsync(\"%s\") failed: %s", name, mpv_error_string(e));
    return e >= 0;
}

bool MpvController::setPropertyInt64Async(const char *name, int64_t value) {
    int e = mpv_set_property_async(mpv_, 0, name, MPV_FORMAT_INT64, &value);
    if (e < 0)
        MLOG_ERR("setPropertyAsync(\"%s\") failed: %s", name, mpv_error_string(e));
    return e >= 0;
}

bool MpvController::setPropertyFlagAsync(const char *name, bool value) {
    int v = value ? 1 : 0;
    int e = mpv_set_property_async(mpv_, 0, name, MPV_FORMAT_FLAG, &v);
    if (e < 0)
        MLOG_ERR("setPropertyAsync(\"%s\") failed: %s", name, mpv_error_string(e));
    return e >= 0;
}

void MpvController::commandAsync(std::initializer_list<const char *> args) {
    std::vector<const char *> v(args);
    v.push_back(nullptr);
    int e = mpv_command_async(mpv_, 0, v.data());
    if (e < 0) {
        MLOG_ERR("commandAsync failed: %s", mpv_error_string(e));
        for (const char *a : v) { if (!a) break; MLOG_ERR("  arg: %s", a); }
    }
}

// ── Generic commands ───────────────────────────────────────────────────

void MpvController::commandV(std::initializer_list<const char *> args) {
    std::vector<const char *> v(args);
    v.push_back(nullptr);
    mpv_command(mpv_, v.data());
}

void MpvController::commandStr(const char *cmd) {
    mpv_command_string(mpv_, cmd);
}

// ── Property observation ───────────────────────────────────────────────

void MpvController::observeProperty(const char *name, mpv_format format,
                                    PropertyObserver cb) {
    propObs_.push_back({name, format, std::move(cb)});
    mpv_observe_property(mpv_, 0, name, format);
}

uint64_t MpvController::update() {
    return mpv_render_context_update(mctx_);
}


void MpvController::setHdrTarget(bool hdr, float minLuma, float maxLuma) {
    hdrTarget_  = hdr;
    hdrMinLuma_ = minLuma;
    hdrMaxLuma_ = maxLuma;
    // 目标色彩空间**必须在这里声明**（而不是靠 ra_fbo.color_space）：
    // generic libmpv 渲染路径自己拼 struct ra_fbo、丢掉 backend 填的
    // color_space → gl_video 会把 FBO 当"色彩空间未指定"，对 HDR 内容回退成
    // gamma2.2 烘焙写进 PQ swapchain（实测同帧亮度 9.7 vs mpv 原生 23.1，
    // 观感"偏红/偏暗"）。gl_video 的 target-trc/target-prim 显式设置优先于
    // fbo csp，正是 mpv 自己的做法。
    // target-peak 保持 auto：**不预 tone map**，把 PQ 信号交给合成器映射到面板
    //（与 mpv --target-colorspace-hint 实测行为一致；填 203nit 会暗 2.4 倍）。
    //
    // ⚠ **必须幂等**：`mpv_set_property_string` 是**同步**调用（内部
    // `mp_dispatch_lock` 等 mpv core 到达锁点）。软解 + vo=libmpv 直渲时 core
    // 可能正卡在 `get_buffer2_direct → vo_get_image → dr_helper_get_image` 等
    // **渲染线程**交 DR 图像；GUI 线程若在此同步等 core 就成循环等待 —— 死锁
    //（2026-10-18 gdb 实证：Thread1 setHdrTarget/mp_dispatch_lock ↔ core
    // avcodec_send_packet/get_buffer2_direct ↔ dr_helper 等渲染）。
    // 策略重算会反复用**相同值**调本函数（首帧探测/显示能力到达/元数据变化），
    // 判等后绝大多数调用退化为 no-op，既省冗余属性写也避开上述窗口。
    // 目标只与 hdr 有关（nit 经 hdrMinLuma_/hdrMaxLuma_ 走 render 参数，不经属性）。
    const int want_trc = hdr ? 1 : 0;
    if (hdrTrcApplied_ != want_trc) {
        if (hdr) {
            setPropertyString("target-trc", "pq");
            setPropertyString("target-prim", "bt.2020");
        } else {
            setPropertyString("target-trc", "auto");
            setPropertyString("target-prim", "auto");
        }
        hdrTrcApplied_ = want_trc;
    }
    MLOG_INFO("mpv HDR target: %s (min=%.3f nit max=%.1f nit; target-trc/prim=%s)",
              hdr ? "HDR10 (PQ/BT.2020)" : "SDR", minLuma, maxLuma,
              hdr ? "pq/bt.2020 (no pre tone mapping)" : "auto/auto");
}

void MpvController::render(VkImage img, VkFormat fmt, int w, int h) {
    mpv_vulkan_image vi = {};
    vi.image = img; vi.format = fmt; vi.width = w; vi.height = h;
    vi.hdr      = hdrTarget_ ? 1 : 0;
    vi.min_luma = hdrMinLuma_;
    vi.max_luma = hdrMaxLuma_;
    int block = 0;
    mpv_render_param rp[] = {
        {MPV_RENDER_PARAM_VULKAN_IMAGE, &vi},
        {MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block},
        {MPV_RENDER_PARAM_INVALID, nullptr}
    };
    mpv_render_context_render(mctx_, rp);
}

void MpvController::skipRender(VkImage img, VkFormat fmt, int w, int h) {
    mpv_vulkan_image vi = {};
    vi.image = img; vi.format = fmt; vi.width = w; vi.height = h;
    vi.hdr      = hdrTarget_ ? 1 : 0;
    vi.min_luma = hdrMinLuma_;
    vi.max_luma = hdrMaxLuma_;
    int skip = 1;
    mpv_render_param rp[] = {
        {MPV_RENDER_PARAM_VULKAN_IMAGE, &vi},
        {MPV_RENDER_PARAM_SKIP_RENDERING, &skip},
        {MPV_RENDER_PARAM_INVALID, nullptr}
    };
    mpv_render_context_render(mctx_, rp);
}

void MpvController::reportSwap() {
    mpv_render_context_report_swap(mctx_);
}

void MpvController::loadFile(const char *path) {
    // 无 flags = mpv 默认 replace（清空列表 + 载入该条并播放，见
    // command.c get_load_action：type 0 → LOAD_TYPE_REPLACE）
    const char *cmd[] = {"loadfile", path, nullptr};
    mpv_command(mpv_, cmd);
}

void MpvController::appendFile(const char *path) {
    const char *cmd[] = {"loadfile", path, "append", nullptr};
    mpv_command(mpv_, cmd);
}

void MpvController::setUpdateCallback(void (*cb)(void*), void *data) {
    mpv_render_context_set_update_callback(mctx_, cb, data);
}

void MpvController::clearUpdateCallback() {
    if (mctx_)
        mpv_render_context_set_update_callback(mctx_, nullptr, nullptr);
}
