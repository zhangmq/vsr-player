#pragma once
#include <QQuickItem>
#include <QSize>
#include "CompositeParams.h"
#include <vulkan/vulkan.h>
#include <atomic>
#include <functional>
#include <string>

class MpvController;
class StereoController;

/// Single-threaded video renderer.
/// mpv work (update→render→reportSwap) happens in updatePaintNode on the main thread.
/// No locks, no threads — basic render loop only.
///
/// Render target (rtImage) is sized to the item's window framebuffer size
/// (width × dpr). Recreated on size change; the descriptor set handle stays
/// stable across recreations (contents updated via vkUpdateDescriptorSets).
class Video : public QQuickItem {
    Q_OBJECT
public:
    explicit Video(QQuickItem *parent = nullptr);
    ~Video() override;

    void setMpvController(MpvController *mpv);
    /// Benchmark mode deliberately bypasses the compositor's frame cadence:
    /// requestRender() then posts a synthetic UpdateRequest so the render loop
    /// can run at filter throughput instead of the display refresh rate.
    void setBenchmarkUnthrottled(bool on) { benchmarkUnthrottled_ = on; }
    /// 3D 输出：合成片元着色器从该 controller 取布局/眼序/缩放。
    void setStereoController(StereoController *s) { stereo_ = s; }
    /// 源视频整帧比例（W/H），由 main.cpp 接 viewModel 的 videoWidth/Height。
    void setSourceAspectProvider(std::function<double()> fn) { srcAspectFn_ = std::move(fn); }
    void setSourceSizeProvider(std::function<QSize()> fn) { srcSizeFn_ = std::move(fn); }
    StereoCompositeParams stereoParams(int outW, int outH) const;
    /// 合成输出宽度：向上取偶。Wayland 分数缩放会让 framebuffer 宽成为
    /// 奇数（本机 2844×1.35 = 3839），奇数宽无法被左右眼均分（1919.5），
    /// 两眼映射会差半个像素 → 整幅画面恒定水平视差。渲染目标/合成视口都
    /// 按这个宽度分配：多出的 1 列落在窗口外被裁掉（右眼最外侧一列）。
    static int compositeWidth(int w) { return w > 0 ? w + (w & 1) : w; }
    bool initRenderTarget(VkDevice dev, VkPhysicalDevice pd, uint32_t qfi, VkQueue queue);
    void setCompositeObjects(VkPipeline pipe, VkPipelineLayout layout);
    /// 合成节点在**渲染阶段**读这两个 getter（而不是缓存句柄）：运行期
    /// SDR↔HDR10 切换会重建 pipeline，缓存句柄会变成已销毁对象
    ///（校验层 vkCmdBindPipeline-pipeline-parameter）。
    VkPipeline compositePipeline() const { return pipe_; }
    VkPipelineLayout compositePipelineLayout() const { return pipeLayout_; }

    /// 渲染目标格式（mpv 渲染 & composite 采样用）。默认 SDR
    /// R8G8B8A8_UNORM（= 改动前行为）；HDR10 时由 main.cpp 在首帧前设为
    /// VK_FORMAT_A2B10G10R10_UNORM_PACK32（见 HdrOutput.h）。
    /// 设置渲染目标格式。**格式变化时置脏**：下一帧 updatePaintNode 必须
    /// 立刻重建 rtImage——否则 mpv 会用新格式写进旧格式的 image（校验错误）。
    void setRenderFormat(VkFormat f) {
        if (renderFormat_ != f) {
            renderFormat_ = f;
            formatDirty_ = true;
        }
    }
    VkFormat renderFormat() const { return renderFormat_; }

    /// (Re)create render target for the given pixel size. Rebuilds
    /// image + view, then updates the descriptor set contents in place.
    /// Idempotent when size **and format** unchanged（格式变化必须重建：
    /// image/view/描述符都与格式绑定）。
    bool ensureRenderTarget(int w, int h);

    VkImage image() const { return rtImage_; }
    VkDescriptorSetLayout descriptorSetLayout() const { return compDsLayout_; }
    int width() const { return w_; }
    int height() const { return h_; }

    /// Set by the update callback: mpv requests rendering (new frame or
    /// state change — seek/reconfig produce no new frame but still need
    /// render to consume pending VO work; see vo_libmpv flip_page).
    std::atomic<bool> renderRequested_{false};

    /// 没有可显示的画面（播放列表被清空）：合成阶段直接输出纯黑。
    /// 不能指望 mpv 清掉 rtImage —— 渲染循环是"有新帧才画"，清空后没有
    /// 新帧，rtImage 里留着最后一帧（用户实测："列表清空了，画面还停在
    /// 最后播放状态"）。
    std::atomic<bool> blank_{false};

    /// Benchmark counters (updated on the render/main thread, read by the
    /// event thread on END_FILE — hence atomic).
    std::atomic<int> benchFrames_{0};
    /// Diagnostic: how often the mpv update callback drove requestRender (tells
    /// "mpv still notifies" from "notifications stopped" when it stalls).
    std::atomic<int64_t> updateReqs_{0};
    int64_t updateRequests() const { return updateReqs_.load(); }
    std::atomic<double> benchT0_{0.0};

    /// 渲染新帧回调（uf>0 分支，主线程）——viewModel 段内 rendered 计数。
    void setFrameRenderedCallback(std::function<void()> cb) { frameRenderedCb_ = std::move(cb); }
    /// Called on every updatePaintNode() (GUI thread). Distinguishes "Qt keeps
    /// painting but mpv delivers no new frame" from "Qt was never asked to
    /// repaint" -- used by the RPC get-render-stats diagnostics.
    void setPaintCallback(std::function<void()> cb) { paintCb_ = std::move(cb); }

public slots:
    void kickstart();
    /// Diagnostic hook (RPC force-render): force one repaint -- sets
    /// renderRequested_, calls update() and posts an UpdateRequest. Used to test
    /// whether a stalled pipeline only lacks a trigger.
    void forceRender();
    /// 标记"无画面"：true 时合成输出纯黑（播放列表清空），有新文件载入时复位。
    void setBlank(bool on);
    /// mpv update callback（核心线程）invokeMethod(QueuedConnection) 驱动
    /// 的渲染请求（社区标准模式，见 trin94/qtquick-mpv）。GUI 线程执行：
    /// 条件检查（need_render）→ update() + postEvent 投递渲染请求。
    void requestRender();

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;

private:
    MpvController   *mpv_ = nullptr;
    StereoController *stereo_ = nullptr;
    std::function<double()> srcAspectFn_;
    std::function<QSize()> srcSizeFn_;
    /// 诊断：3D 映射参数变化时打一行 INFO（用户报“不满屏/两眼错位”时
    /// 直接看这行的 out/src/全半/每眼实际像素尺寸，不用猜）。
    mutable StereoCompositeParams loggedMap_{};
    mutable bool loggedMapValid_ = false;
    VkDevice         dev_ = VK_NULL_HANDLE;
    VkPhysicalDevice pd_ = VK_NULL_HANDLE;
    VkQueue          queue_ = VK_NULL_HANDLE;

    VkFormat         renderFormat_ = VK_FORMAT_R8G8B8A8_UNORM;  // SDR 默认
    VkImage          rtImage_ = VK_NULL_HANDLE;
    VkDeviceMemory   rtMem_ = VK_NULL_HANDLE;
    VkImageView      rtView_ = VK_NULL_HANDLE;
    VkSampler        rtSampler_ = VK_NULL_HANDLE;
    VkCommandPool    cmdPool_ = VK_NULL_HANDLE;
    int w_ = 0, h_ = 0;      // current render target pixel size
    VkFormat fmt_ = VK_FORMAT_UNDEFINED;   // 已创建 rtImage 的格式
    bool formatDirty_ = false;             // 格式变更 → 跳过 resize 节流立即重建

    VkPipeline       pipe_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout compDsLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool      compDsPool_ = VK_NULL_HANDLE;
    VkDescriptorSet       compDs_ = VK_NULL_HANDLE;

    std::function<void()> frameRenderedCb_;
    std::function<void()> paintCb_;
    bool benchmarkUnthrottled_ = false;

    // ── 临时诊断：帧级黑帧探测（VSR_LOG_BLACK=1 时启用）─────────────────
    // 渲染完 mpv 的一帧后，从 rtImage 中心读回一小块，算平均亮度并按帧打
    // 一行日志。用途：判断"切集黑屏"是 mpv 真的输出黑帧，还是合成器/
    // 上屏环节的问题——只在本机排查时开，正常播放零开销。
    bool blackProbe_ = false;
    VkBuffer blackBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory blackMem_ = VK_NULL_HANDLE;
    void *blackMap_ = nullptr;
    void probeFrameBlack();
    /// 读回 rtImage 中心 32x32 的平均亮度（0 = 全黑）。成功返回 true。
    bool sampleRtMean(double &mean);

    // ── Diagnostic: dump the whole render target (VSR_DUMP_RT=<dir>) ─────
    // Writes the first few rendered frames to <dir>/rt_NN_WxH_fmtF.raw as raw
    // 32-bit words in the render target's own format (R8G8B8A8_UNORM for SDR,
    // A2B10G10R10_UNORM_PACK32 for HDR10). Answers one question without a
    // compositor-side capture: is the picture already wrong in rtImage, or
    // does it only break when we sample it into the scene graph?
    // Off by default (zero cost); see the file header comment in Video.cpp.
    bool dumpRt_ = false;
    std::string dumpDir_;
    int dumpIdx_ = 0;
    int dumpMax_ = 3;
    VkBuffer dumpBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory dumpMem_ = VK_NULL_HANDLE;
    VkDeviceSize dumpBufSize_ = 0;
    void *dumpMap_ = nullptr;
    void dumpRenderTarget();
    void destroyDumpResources();


    // ── RT resize 节流（稳定计数）─────────────────────────────────
    // resize 拖动时每帧尺寸变化，直接 ensureRenderTarget 会每帧重建
    // rt + 触发 mpv reconfig（VSR 分辨率重配）→ 卡顿。改为：尺寸连续
    // RT_STABLE_FRAMES 帧未变才重建。拖动中零重建；停止后 ~10 帧重建
    //（0.17s@60fps / 0.42s@24fps，2026-08-06 由 30 缩短——快速 resize
    // 压测实测 30 帧节流吞掉 RT 重建，resize 无响应；10 帧兼顾跟手与
    // 防每帧重建卡顿）。全屏/窗口切换的尺寸连续变化会重置 stableCount，
    // 重建自然延后到切换完成后（modeset 与 render target 重建的 GPU
    // 操作错开）。Xid 109 竞态的完整修复链见 memory nvidia-xid109。
    static constexpr int RT_STABLE_FRAMES = 10;
    int pendingW_ = 0, pendingH_ = 0;
    int stableCount_ = 0;
};
