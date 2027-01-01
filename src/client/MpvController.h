#pragma once
#include <vulkan/vulkan.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_vk.h>
#include <atomic>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <thread>
#include <vector>

/// Thin wrapper around libmpv render API + ADVANCED_CONTROL.
///
/// Threading model:
///  - render API (update/render/reportSwap) on the main thread only
///  - client API (commands, properties) from any thread (client.h
///    "Multithreading" — serialized through the core lock)
///  - event loop on a dedicated thread (mpv_wait_event: only one thread
///    may call it per handle)
class MpvController {
public:
    /// @param vf_opt       full mpv `vf` option string (e.g. "vsr:scale=4:...")
    /// @param passthrough  additional mpv options as (key, value) pairs
    /// @param dev_exts     device extensions enabled on `dev` (required for
    ///                     pl_vulkan_import: FD export/import fns stay NULL
    ///                     otherwise → SIGSEGV in cuda_vk interop)
    /// 注意：启动不在此处设 pause——"有历史进度就不自动载入"由调用方
    /// （main.cpp 的 idle 启动）决定；用户显式 `-- --pause=yes` 经
    /// passthrough 设选项，mpv 语义（命令行 > 配置）不变。
    /// @param hwdec        mpv `hwdec` value chosen by the caller ("no" disables
    ///                     hardware decoding). The caller owns the policy because
    ///                     only it knows whether a CUDA device matches the Vulkan
    ///                     device used for rendering.
    /// @param drm_render_fd DRM render node fd of the GPU we render on (-1 when
    ///                     unknown). Passed to mpv as
    ///                     MPV_RENDER_PARAM_DRM_DISPLAY_V2: without it mpv's
    ///                     vaapi interop cannot create a VA display on our GPU
    ///                     ("Could not create a VA display.") and every hwdec
    ///                     falls back to *-copy. The fd stays owned by the caller.
    bool init(VkInstance inst, VkPhysicalDevice pd, VkDevice dev,
              uint32_t qfi, bool benchmark, const char *hwdec,
              const char *vf_opt,
              const std::vector<std::pair<std::string, std::string>> &passthrough,
              const VkPhysicalDeviceFeatures2 *features,
              const char *const *dev_exts, int num_dev_exts,
              int drm_render_fd);
    void destroy();

    /// watch-later 目录（`~/.config/vsr-player/watch_later`，HOME 不可用则空）。
    /// 单一事实源：init() 用它配 mpv 的 watch-later-directory，
    /// PlayerViewModel::hasResumeState() 用它定位条目文件。
    static std::string watchLaterDir();

    /// HDR 输出目标（运行期可切换；目标属性异步下发，之后 render() 每帧带下去）。
    /// hdr=false 时行为与加这个接口之前完全一致（mpv_vulkan_image.hdr=0）。
    /// minLuma/maxLuma：显示能力（nit，来自合成器；读不到就别猜）。
    void setHdrTarget(bool hdr, float minLuma, float maxLuma);

    uint64_t update();  // → MPV_RENDER_UPDATE_FRAME
    void render(VkImage img, VkFormat fmt, int w, int h);
    void skipRender(VkImage img, VkFormat fmt, int w, int h);
    void reportSwap();
    void loadFile(const char *path);
    /// 追加播放列表条目（`loadfile <path> append`，不开始播放）。启动时
    /// 载入多条输入（mpv 语义的位置参数/--playlist）用：首条 loadFile
    ///（replace + 播放），其余逐条 appendFile。
    void appendFile(const char *path);
    void setUpdateCallback(void (*cb)(void*), void *data);
    /// 摘除 update 回调（mpv VO 线程在锁下检查 null，摘除即安全）。
    /// teardown 时必须先摘除——否则 VO 线程仍可能触发回调，invokeMethod
    /// 打到正在析构的 QML 对象（use-after-free，退出崩溃根因）。
    void clearUpdateCallback();

    // ── Generic property access (thread-safe per client.h) ────────────
    int64_t propertyInt64(const char *name);
    double propertyDouble(const char *name);
    bool propertyFlag(const char *name);
    std::string propertyString(const char *name);
    /// 同 propertyString，但区分"属性不可用/读失败"与"读到空串"。
    /// 用途：`hwdec-current` 在**解码器还没建**时返回 M_PROPERTY_UNAVAILABLE
    /// （mpv player/command.c: mp_property_hwdec_current 没有 track->dec 就返回
    /// UNAVAILABLE），而不是 "no"；把它当 "no" 会把"还没开始解码"误判成软解。
    bool propertyStringIfAvailable(const char *name, std::string &out);
    bool setPropertyString(const char *name, const std::string &value);
    // 注意：FLAG/DOUBLE 同步 set（setPropertyFlag/setPropertyDouble）已删——
    // 405e7fb 起一律走下方 Async 版本（主线程同步 set 会与解码 DR 分配互等死锁）

    // ── Async property set / command (no core-lock blocking) ──────────
    /// 主线程安全、立即返回：请求投递到 mpv 核心队列异步执行。
    /// 参数在调用时同步复制（client.c: m_option_copy /
    /// mp_input_parse_cmd_strv），局部变量无需保活。播放中调用。
    /// 返回 false 表示投递失败（记录日志），执行结果不追踪。
    bool setPropertyDoubleAsync(const char *name, double value);
    bool setPropertyStringAsync(const char *name, const std::string &value);
    /// Async 版 int64 / flag 属性设置（轨道切换 sid/aid/vid、字幕可见性）。
    bool setPropertyInt64Async(const char *name, int64_t value);
    bool setPropertyFlagAsync(const char *name, bool value);
    /// Async 版 commandV（如 vf-command）。
    void commandAsync(std::initializer_list<const char *> args);

    // ── Generic commands ───────────────────────────────────────────────
    /// args must not contain nullptr; a trailing nullptr is appended.
    void commandV(std::initializer_list<const char *> args);
    void commandStr(const char *cmd);

    /// Start the dedicated event thread (mpv_wait_event loop).
    /// Handler is called on the event thread; must not call mpv APIs
    /// that would block (thread-safe mpv calls are fine).
    void startEvents(std::function<void(mpv_event *)> handler);
    /// Stop and join the event thread. Safe to call multiple times
    /// (idempotent; destroy() also stops it).
    void stopEvents();

    /// Property observation. Register BEFORE startEvents (the observer
    /// list is read by the event thread; it must not change afterwards).
    /// The callback runs on the event thread — marshal to the main
    /// thread with QMetaObject::invokeMethod if it touches QObject state.
    using PropertyObserver = std::function<void()>;
    void observeProperty(const char *name, mpv_format format, PropertyObserver cb);

    /// 事件循环空闲回调（每次 mpv_wait_event 超时醒来时调用，~100ms）。
    /// 必须在 startEvents 前注册（与 observeProperty 同约束）。
    /// 事件线程执行——可调 mpv API（线程安全）。OSD 拉取推送用。
    void setIdlePollCallback(std::function<void()> cb) { idlePollCb_ = std::move(cb); }

    /// Per-file `vf` chain selection, driven by mpv's `on_preloaded` hook.
    ///
    /// The callback runs on the event thread for every file load, at the point
    /// where the demuxer has opened the file (track-list populated, so the
    /// Dolby Vision profile is known) but the video chain has not been created
    /// yet. It returns the chain to install, or std::nullopt to leave whatever
    /// was configured at startup alone. mpv blocks playback until the hook is
    /// continued, so the callback must not wait on the GUI thread. Must be set
    /// before startEvents.
    void setPreloadChainCallback(std::function<std::optional<std::string>()> cb) {
        preloadChainCb_ = std::move(cb);
    }

    // mpv 日志行回调（事件线程，LOG_MESSAGE 先经此再转发 stderr）——
    // 用于提取结构化状态行（插帧滤镜的 "vfg-status:"/"fruc-status:"，
    // 前缀随后端编译分支，见 FrucBackend.h）。
    void setLogMessageCallback(std::function<void(const char *text)> cb) {
        logCb_ = std::move(cb);
    }

    mpv_handle *handle() { return mpv_; }
    int64_t videoWidth()  { return propertyInt64("width"); }
    int64_t videoHeight() { return propertyInt64("height"); }

private:
    void eventLoop();
    struct PropObs { std::string name; mpv_format format; PropertyObserver cb; };

    mpv_handle          *mpv_  = nullptr;
    mpv_render_context  *mctx_ = nullptr;
    std::thread eventThread_;
    std::atomic<bool> eventsRunning_{false};
    std::function<void(mpv_event *)> eventHandler_;
    std::function<void()> idlePollCb_;   // 事件线程空闲回调（~100ms）
    std::function<std::optional<std::string>()> preloadChainCb_;
    std::function<void(const char *text)> logCb_;
    std::vector<PropObs> propObs_;  // written before startEvents, read by event thread

    // HDR 上屏目标（默认 SDR = 现状；setHdrTarget 在播放前设一次）
    bool  hdrTarget_ = false;
    float hdrMinLuma_ = 0.0f;
    float hdrMaxLuma_ = 0.0f;
    // target-trc/target-prim 属性的**最近一次已入队**状态（-1=未知/未设，0=auto，1=pq）：
    // 幂等判等用，避免重复入队（见 setHdrTarget 的异步说明）。
    int   hdrTrcApplied_ = -1;
};
