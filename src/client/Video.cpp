#include "Video.h"
#include "Log.h"
#include "MpvController.h"
#include "StereoController.h"
#include <QSGRenderNode>
#include <QSGRendererInterface>
#include <QQuickWindow>
#include <QCoreApplication>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <chrono>

extern "C" {
void vkCmdPipelineBarrier(VkCommandBuffer, VkPipelineStageFlags, VkPipelineStageFlags, VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t, const VkBufferMemoryBarrier*, uint32_t, const VkImageMemoryBarrier*);
void vkCmdBindPipeline(VkCommandBuffer, VkPipelineBindPoint, VkPipeline);
void vkCmdBindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkDescriptorSet*, uint32_t, const uint32_t*);
void vkCmdDraw(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t);
void vkCmdSetViewport(VkCommandBuffer, uint32_t, uint32_t, const VkViewport*);
void vkCmdSetScissor(VkCommandBuffer, uint32_t, uint32_t, const VkRect2D*);
void vkCmdPushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags, uint32_t, uint32_t, const void*);
VkResult vkQueueWaitIdle(VkQueue);
VkResult vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*);
VkResult vkEndCommandBuffer(VkCommandBuffer);
VkResult vkAllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
void vkFreeCommandBuffers(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer*);
VkResult vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
void vkCmdClearColorImage(VkCommandBuffer, VkImage, VkImageLayout, const VkClearColorValue*, uint32_t, const VkImageSubresourceRange*);
VkResult vkCreateBuffer(VkDevice, const VkBufferCreateInfo*, const VkAllocationCallbacks*, VkBuffer*);
void vkDestroyBuffer(VkDevice, VkBuffer, const VkAllocationCallbacks*);
void vkGetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements*);
VkResult vkBindBufferMemory(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
VkResult vkMapMemory(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkMemoryMapFlags, void**);
void vkCmdCopyImageToBuffer(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t, const VkBufferImageCopy*);
}

static double now() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}
static double g_video_t0 = 0;
// 渲染循环逐帧诊断，默认关闭（VSR_LOG_VIDEO=1 开启）——对应规划中
// 的 DBG 语义，以环境变量门控避免误开（调试期不需要改代码）。
static bool g_video_verbose = getenv("VSR_LOG_VIDEO") != nullptr;
#define VLOG(fmt, ...) do { \
    if (g_video_verbose) { \
        double t = now() - g_video_t0; \
        fprintf(stderr, "[V %8.1fms] " fmt "\n", t * 1000.0, ##__VA_ARGS__); \
        fflush(stderr); \
    } \
} while(0)

// ── CompositeRenderNode ──────────────────────────────────────────────────

class CompositeRenderNode : public QSGRenderNode {
public:
    QQuickWindow *win = nullptr;
    Video *owner = nullptr;          ///< 渲染阶段从 owner 取当前 pipeline（见下）
    VkDevice dev = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;          ///< 兜底（owner 为空时）
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkDescriptorSet curDs = VK_NULL_HANDLE;
    VkImage srcImage = VK_NULL_HANDLE;
    int w = 0, h = 0;

    // This node issues **raw Vulkan** commands (vkCmdBindPipeline /
    // vkCmdBindDescriptorSets / vkCmdSetViewport / vkCmdSetScissor / vkCmdDraw)
    // into Qt's command buffer. Qt's RHI caches its own pipeline/state, so the
    // node must declare every state it touches, otherwise the renderer believes
    // its state is still current and draws the following Qt items (the whole
    // UI!) with our pipeline: on some drivers (RADV) that shows up as
    // "window shows only the video/black quad, no UI, popups invisible".
    // Declaring all flags makes Qt re-apply its own state for subsequent nodes.
    StateFlags changedStates() const override
    {
        return DepthState | StencilState | ScissorState | ColorState |
               BlendState | CullState | ViewportState | RenderTargetState;
    }

    void render(const RenderState *) override {
        if (!srcImage || !win) return;
        auto *rif = win->rendererInterface();
        if (!rif || rif->graphicsApi() != QSGRendererInterface::Vulkan) return;
        void *r = rif->getResource(win, QSGRendererInterface::CommandListResource);
        if (!r) return;
        VkCommandBuffer cb = *static_cast<VkCommandBuffer*>(r);

        qreal dpr = win->devicePixelRatio();
        int fbW = (int)(win->width() * dpr), fbH = (int)(win->height() * dpr);
        if (fbW <= 0 || fbH <= 0) return;
        // 与渲染目标一致：宽度向上取偶（奇数宽无法被左右眼均分）。
        fbW = Video::compositeWidth(fbW);
        VkViewport vp = { 0, 0, (float)fbW, (float)fbH, 0, 1 };
        VkRect2D sc = { {0, 0}, {(uint32_t)fbW, (uint32_t)fbH} };
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);

        // Transition into SHADER_READ_ONLY_OPTIMAL for sampling and back to
        // GENERAL afterwards: mpv's contract is "you get it in GENERAL and the
        // next frame takes it back in GENERAL" (libmpv_vk.c: hold_ex(GENERAL) on
        // submit, release_ex(GENERAL) on the next vk_start_frame).
        // ⚠ This used to read oldLayout = UNDEFINED with srcAccessMask = 0,
        // i.e. "throw the current contents away and skip the write→read cache
        // dependency". NVIDIA and RADV happen to tolerate that (the pixels are
        // already in memory, so the sample comes out right); Intel ANV takes it
        // literally and samples whatever is left in the render target cache —
        // the video layer turns into "structure visible, rest noise/black"
        // while the UI stays clean (reading rtImage back is fine, see
        // dumpRenderTarget()). UNDEFINED is not allowed on a path that reads
        // the contents.
        constexpr VkAccessFlags kRtWrites =
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT |
            VK_ACCESS_TRANSFER_WRITE_BIT;
        constexpr VkPipelineStageFlags kRtWriteStages =
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT |
            VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        b.srcAccessMask = kRtWrites;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.image         = srcImage;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
        vkCmdPipelineBarrier(cb, kRtWriteStages,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                             0, nullptr, 0, nullptr, 1, &b);

        // 运行时取当前 pipeline：切换 SDR↔HDR10 时 composite pipeline 会被
        // 重建，缓存句柄在"没有 updatePaintNode 的帧"里会变成已销毁对象。
        const VkPipeline pipeNow = owner ? owner->compositePipeline() : pipe;
        const VkPipelineLayout layoutNow = owner ? owner->compositePipelineLayout() : pipeLayout;
        if (!pipeNow || !layoutNow) return;
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeNow);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layoutNow,
                                0, 1, &curDs, 0, nullptr);
        // 3D 合成参数：每帧取一次（布局/眼序/缩放可运行期切换）。
        const StereoCompositeParams sp = owner
            ? owner->stereoParams(fbW, fbH) : StereoCompositeParams{};
        vkCmdPushConstants(cb, layoutNow, VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(sp), &sp);
        vkCmdDraw(cb, 3, 1, 0, 0);

        // Hand it back in GENERAL — the next frame's mpv render takes it over
        // in that layout and rewrites the whole frame anyway.
        VkImageMemoryBarrier b2 = b;
        b2.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b2.dstAccessMask = kRtWrites;
        b2.oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b2.newLayout     = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             kRtWriteStages, 0,
                             0, nullptr, 0, nullptr, 1, &b2);
    }

    RenderingFlags flags() const override { return {}; }
    QRectF rect() const override { return QRectF(0, 0, w, h); }
};

// ── Video ────────────────────────────────────────────────────────────────

Video::Video(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents);
    blackProbe_ = getenv("VSR_LOG_BLACK") != nullptr;
    // Full render-target dump (see dumpRenderTarget()): VSR_DUMP_RT=<dir>
    // writes the first VSR_DUMP_RT_MAX (default 3) rendered frames.
    if (const char *dir = getenv("VSR_DUMP_RT")) {
        if (*dir) {
            dumpRt_ = true;
            dumpDir_ = dir;
            if (const char *n = getenv("VSR_DUMP_RT_MAX")) {
                const int v = atoi(n);
                if (v > 0) dumpMax_ = v;
            }
        }
    }
}

// ── 临时诊断：帧级黑帧探测 ────────────────────────────────────────────
// 在 mpv 渲染完一帧（vkQueueWaitIdle 之后）从 rtImage 中心读回 32x32 像素，
// 算平均亮度并打一行日志：
//   2026-10-29 排查"网络播放列表切下一集偶尔黑屏"用。两路证据（窗口截图 +
//   mpv 自身 screenshot-to-file）同时为黑，说明黑帧来自 mpv 输出；但 mpv
//   的截图采样率只有 ~2Hz，抓不到 0.3~0.9s 的黑窗。这里逐帧读回，能精确
//   定位黑帧边界，并和 `Playing:` / `decoder:` / `vf chain` 日志对时间。
// 只在 VSR_LOG_BLACK=1 时启用（默认零开销）。
bool Video::sampleRtMean(double &meanOut) {
    const int bw = 32, bh = 32;
    if (!rtImage_ || w_ < bw || h_ < bh)
        return false;
    const int x = (w_ - bw) / 2, y = (h_ - bh) / 2;
    const VkDeviceSize need = VkDeviceSize(bw) * bh * 4;

    if (!blackBuf_) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = need;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(dev_, &bci, nullptr, &blackBuf_) != VK_SUCCESS)
            return false;
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(dev_, blackBuf_, &mr);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(pd_, &mp);
        uint32_t idx = 0;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            if ((mr.memoryTypeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags &
                 (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                    (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                idx = i;
                break;
            }
        }
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = idx;
        if (vkAllocateMemory(dev_, &mai, nullptr, &blackMem_) != VK_SUCCESS ||
            vkBindBufferMemory(dev_, blackBuf_, blackMem_, 0) != VK_SUCCESS ||
            vkMapMemory(dev_, blackMem_, 0, need, 0, &blackMap_) != VK_SUCCESS) {
            return false;
        }
    }

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = cmdPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    if (vkAllocateCommandBuffers(dev_, &cbai, &cb) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    if (vkBeginCommandBuffer(cb, &cbbi) != VK_SUCCESS) {
        vkFreeCommandBuffers(dev_, cmdPool_, 1, &cb);
        return false;
    }
    // mpv 把帧交给我们时 image 处于 VK_IMAGE_LAYOUT_GENERAL
    //（src/mpv/video/out/vulkan/libmpv_vk.c: pl_vulkan_hold_ex(.layout=GENERAL)），
    // 读回后必须原样交还 GENERAL，否则下一帧 mpv 的布局假设被破坏。
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.image = rtImage_;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy region = {};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = { x, y, 0 };
    region.imageExtent = { (uint32_t)bw, (uint32_t)bh, 1 };
    vkCmdCopyImageToBuffer(cb, rtImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           blackBuf_, 1, &region);
    VkImageMemoryBarrier b2 = b;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b2.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b2);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue_);
    vkFreeCommandBuffers(dev_, cmdPool_, 1, &cb);

    const unsigned char *px = static_cast<const unsigned char *>(blackMap_);
    unsigned long long sum = 0;
    const int n = bw * bh;
    for (int i = 0; i < n; i++) {
        const unsigned char *p = px + i * 4;
        sum += (unsigned)p[0] + p[1] + p[2];   // R8/RGB10 低字节都够用于"是否全黑"
    }
    meanOut = double(sum) / double(n * 3);
    return true;
}

// 开发用逐帧探针（VSR_LOG_BLACK=1）：每帧一行，用来精确定位黑帧边界
// 并与 `Playing:` / `decoder:` / `vf chain` 日志对时间。
void Video::probeFrameBlack() {
    double mean = 0.0;
    if (!sampleRtMean(mean))
        return;
    // flags: 1=PRESENT 2=REDRAW 4=REPEAT 8=BLOCK_VSYNC
    // blank/ds/img/view 一起打：判"粘住的黑屏"到底是
    //   ① blank_ 卡住（合成器直接输出 vec4(0)）→ mean 亮但 blank=1；
    //   ② descriptor 里的 image view 过期（重建后没更新）→ ds 不变而 view 变了；
    //   ③ mpv 真的在输出黑帧 → mean=0 且 blank=0。
    MLOG_INFO("black probe: mean=%.1f (0=全黑) blank=%d rt=%dx%d", mean,
              blank_.load() ? 1 : 0, w_, h_);
}

// ── Diagnostic: full render-target dump (VSR_DUMP_RT=<dir>) ─────────────
// The video layer is sampled out of rtImage by our 2D composite shader and then
// handed to the Qt scene graph, so a compositor screen grab only shows the end
// of that chain. This copies the *whole* image to host memory immediately after
// mpv finished a frame and writes it out, which splits the chain in two:
//   · dump clean   → rtImage is right, the corruption happens when we sample it
//   · dump corrupt → mpv's rendering into our wrapped VkImage is already wrong
// Raw layout = tightly packed 32-bit words in the render target's own format
// (R8G8B8A8_UNORM for SDR, A2B10G10R10_UNORM_PACK32 for HDR10), row pitch =
// width * 4 (vkCmdCopyImageToBuffer detiles for us). Off by default, and the
// host readback costs a vkQueueWaitIdle per dumped frame — diagnostics only.
void Video::dumpRenderTarget() {
    if (!dumpRt_ || dumpIdx_ >= dumpMax_ || !rtImage_ || w_ <= 0 || h_ <= 0)
        return;
    const VkDeviceSize need = VkDeviceSize(w_) * VkDeviceSize(h_) * 4;

    if (dumpBuf_ && dumpBufSize_ < need)
        destroyDumpResources();
    if (!dumpBuf_) {
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bci.size = need;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        if (vkCreateBuffer(dev_, &bci, nullptr, &dumpBuf_) != VK_SUCCESS) {
            MLOG_WARN("rt dump: vkCreateBuffer failed, dumping disabled");
            dumpRt_ = false;
            return;
        }
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(dev_, dumpBuf_, &mr);
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(pd_, &mp);
        uint32_t idx = UINT32_MAX;
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            if ((mr.memoryTypeBits & (1u << i)) &&
                (mp.memoryTypes[i].propertyFlags &
                 (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
                    (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                idx = i;
                break;
            }
        }
        if (idx == UINT32_MAX) {
            MLOG_WARN("rt dump: no host-visible coherent memory type, dumping disabled");
            destroyDumpResources();
            dumpRt_ = false;
            return;
        }
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = idx;
        if (vkAllocateMemory(dev_, &mai, nullptr, &dumpMem_) != VK_SUCCESS ||
            vkBindBufferMemory(dev_, dumpBuf_, dumpMem_, 0) != VK_SUCCESS ||
            vkMapMemory(dev_, dumpMem_, 0, need, 0, &dumpMap_) != VK_SUCCESS) {
            MLOG_WARN("rt dump: allocation/map failed, dumping disabled");
            destroyDumpResources();
            dumpRt_ = false;
            return;
        }
        dumpBufSize_ = need;
    }

    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = cmdPool_;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    if (vkAllocateCommandBuffers(dev_, &cbai, &cb) != VK_SUCCESS)
        return;
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    if (vkBeginCommandBuffer(cb, &cbbi) != VK_SUCCESS) {
        vkFreeCommandBuffers(dev_, cmdPool_, 1, &cb);
        return;
    }
    // mpv hands the image over in GENERAL (pl_vulkan_hold_ex(.layout=GENERAL))
    // and the next frame assumes it is still there — go back afterwards.
    VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
    b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.image = rtImage_;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    VkBufferImageCopy region = {};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = { (uint32_t)w_, (uint32_t)h_, 1 };
    vkCmdCopyImageToBuffer(cb, rtImage_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           dumpBuf_, 1, &region);
    VkImageMemoryBarrier b2 = b;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b2.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b2);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(queue_);
    vkFreeCommandBuffers(dev_, cmdPool_, 1, &cb);

    char path[1024];
    snprintf(path, sizeof(path), "%s/rt_%02d_%dx%d_fmt%d.raw",
             dumpDir_.c_str(), dumpIdx_, w_, h_, int(fmt_));
    FILE *f = fopen(path, "wb");
    if (!f) {
        MLOG_WARN("rt dump: cannot write %s", path);
        dumpIdx_++;
        return;
    }
    const size_t wrote = fwrite(dumpMap_, 1, (size_t)need, f);
    fclose(f);
    dumpIdx_++;
    MLOG_INFO("rt dump: %s (%zu/%llu bytes, %dx%d fmt=%d)",
              path, wrote, (unsigned long long)need, w_, h_, int(fmt_));
}

void Video::destroyDumpResources() {
    if (!dev_) return;
    if (dumpMap_) { vkUnmapMemory(dev_, dumpMem_); dumpMap_ = nullptr; }
    if (dumpBuf_) { vkDestroyBuffer(dev_, dumpBuf_, nullptr); dumpBuf_ = VK_NULL_HANDLE; }
    if (dumpMem_) { vkFreeMemory(dev_, dumpMem_, nullptr); dumpMem_ = VK_NULL_HANDLE; }
    dumpBufSize_ = 0;
}

void Video::setBlank(bool on) {
    if (blank_.exchange(on) == on)
        return;
    // 清空时最后一帧还在 rtImage 里，必须重绘一次才能变黑；复用时也要
    // 立刻重画（新文件首帧到达前的空窗）。
    renderRequested_.store(true);
    update();
    MLOG_INFO("video: %s", on ? "blank (no media)" : "content");
}

void Video::forceRender() {
    if (!window()) return;
    renderRequested_.store(true, std::memory_order_release);
    update();
    QCoreApplication::postEvent(window(), new QEvent(QEvent::UpdateRequest));
}

void Video::requestRender() {
    updateReqs_.fetch_add(1, std::memory_order_relaxed);
    // GUI 线程（mpv update callback 经 QMetaObject::invokeMethod
    // QueuedConnection 驱动——Qt 官方跨线程通道，社区标准模式）。
    // 条件检查：mpv 有渲染请求（新帧/seek/reconfig）才投递——播放时
    // 每帧命中，暂停/静默不命中（零渲染、零空转）。load() 只读不消费
    // ——消费在 updatePaintNode（need_render 判定，见 vo_libmpv flip_page
    // 语义）。
    if (!mpv_ || !window())
        return;
    bool need = mpv_->update() > 0 || renderRequested_.load();
    if (!need)
        return;
    update();  // 标记 dirty → sync 时 updatePaintNode 被调用
    if (benchmarkUnthrottled_) {
        // Benchmark-only: drive the next scene-graph update without waiting for
        // the compositor's frame callback. Normal playback deliberately follows
        // the display cadence, so do not remove this gate.
        if (auto *w = window())
            QCoreApplication::postEvent(w, new QEvent(QEvent::UpdateRequest));
    }
}

Video::~Video() {
    // Device outlives the QML object (view destroyed before mpv/pl_vulkan teardown).
    if (!dev_) return;
    destroyDumpResources();
    if (rtView_)   vkDestroyImageView(dev_, rtView_, nullptr);
    if (rtImage_)  vkDestroyImage(dev_, rtImage_, nullptr);
    if (rtMem_)    vkFreeMemory(dev_, rtMem_, nullptr);
    if (rtSampler_) vkDestroySampler(dev_, rtSampler_, nullptr);
    if (compDsLayout_) vkDestroyDescriptorSetLayout(dev_, compDsLayout_, nullptr);
    if (compDsPool_)   vkDestroyDescriptorPool(dev_, compDsPool_, nullptr);
    if (cmdPool_)  vkDestroyCommandPool(dev_, cmdPool_, nullptr);
}

void Video::setMpvController(MpvController *mpv) {
    mpv_ = mpv;
}

bool Video::initRenderTarget(VkDevice dev, VkPhysicalDevice pd, uint32_t qfi, VkQueue queue) {
    dev_ = dev; pd_ = pd; queue_ = queue;

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    cpci.queueFamilyIndex = qfi;
    vkCreateCommandPool(dev_, &cpci, nullptr, &cmdPool_);

    // One-shot resources: sampler, descriptor set layout, pool.
    // The image/view/descriptor-set contents are managed by ensureRenderTarget().
    VkSamplerCreateInfo sci = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    sci.magFilter = VK_FILTER_LINEAR; sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(dev_, &sci, nullptr, &rtSampler_);

    VkDescriptorSetLayoutBinding dslb = {
        0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        1, VK_SHADER_STAGE_FRAGMENT_BIT
    };
    VkDescriptorSetLayoutCreateInfo dslci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        nullptr, 0, 1, &dslb
    };
    vkCreateDescriptorSetLayout(dev_, &dslci, nullptr, &compDsLayout_);

    VkDescriptorPoolSize dps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
    VkDescriptorPoolCreateInfo dpci = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        nullptr, 0, 1, 1, &dps
    };
    vkCreateDescriptorPool(dev_, &dpci, nullptr, &compDsPool_);

    VkDescriptorSetAllocateInfo dsai = {
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, compDsPool_, 1, &compDsLayout_
    };
    vkAllocateDescriptorSets(dev_, &dsai, &compDs_);

    return true;
}

bool Video::ensureRenderTarget(int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (rtImage_ != VK_NULL_HANDLE && w == w_ && h == h_ &&
        renderFormat_ == fmt_) return true;

    // 销毁前无条件排空 GPU：原实现依赖"上一帧 need_render 时执行过
    // vkQueueWaitIdle"——但 need_render=false 的帧不 waitIdle，而场景图
    // 绘制命令（引用 rtImage）每帧提交——销毁旧 rtImage 时可能有在途
    // 命令引用它 → Vulkan UAF → GPU hang（Xid 109 根因，2026-08-05
    // 定位，4/4 压测验证）。vkDestroyImage 要求该 image 不被队列引用。
    vkQueueWaitIdle(queue_);

    if (rtImage_ != VK_NULL_HANDLE) {
        vkDestroyImageView(dev_, rtView_, nullptr);
        vkDestroyImage(dev_, rtImage_, nullptr);
        vkFreeMemory(dev_, rtMem_, nullptr);
    }

    VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    ici.imageType     = VK_IMAGE_TYPE_2D;
    ici.format        = renderFormat_;   // SDR=R8G8B8A8，HDR10=A2B10G10R10
    ici.extent        = { (uint32_t)w, (uint32_t)h, 1 };
    ici.mipLevels     = 1; ici.arrayLayers = 1;
    ici.samples       = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling        = VK_IMAGE_TILING_OPTIMAL;
    // COLOR_ATTACHMENT: mpv renders the frame into this image (libmpv_vk.c
    // wraps it with COLOR_ATTACHMENT usage). Declaring only SAMPLED|TRANSFER_DST
    // makes the image's usage flags a lie, which a driver may answer with a
    // layout that is not write-friendly for a render target.
    ici.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    vkCreateImage(dev_, &ici, nullptr, &rtImage_);

    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev_, rtImage_, &mr);
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(pd_, &memProps);
    uint32_t memTypeIdx = UINT32_MAX;
    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((mr.memoryTypeBits & (1u << i)) &&
            (memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
            memTypeIdx = i;
            break;
        }
    }
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    mai.allocationSize  = mr.size;
    mai.memoryTypeIndex = memTypeIdx;
    vkAllocateMemory(dev_, &mai, nullptr, &rtMem_);
    vkBindImageMemory(dev_, rtImage_, rtMem_, 0);

    // 首帧前清黑：新分配 image 内容未定义——引擎加载（rife/vsr init
    // 秒级）阻塞 mpv 首帧输出期间，场景图已采样 rtImage（VO 无帧），
    // 未初始化 GPU 内存上屏 = 噪点（冷启动/重启续播实证 2026-08-12，
    // 480p 明显 720p 无感——引擎加载窗口差异）。清黑后该窗口为黑屏。
    // mpv 首帧渲染以 UNDEFINED 转换（丢弃内容）重绘全帧，无冲突。
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cbai.commandPool = cmdPool_; cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    VkCommandBuffer cb;
    if (vkAllocateCommandBuffers(dev_, &cbai, &cb) == VK_SUCCESS) {
        VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        if (vkBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS) {
            VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b1.image = rtImage_;
            b1.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            b1.subresourceRange.levelCount = b1.subresourceRange.layerCount = 1;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &b1);
            VkClearColorValue cc = {{0, 0, 0, 1}};
            VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(cb, rtImage_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                 &cc, 1, &range);
            VkImageMemoryBarrier b2 = b1;
            b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            // Hand the image over in GENERAL, the layout mpv/libplacebo expects
            // to receive it in (libmpv_vk.c: pl_vulkan_release_ex(.layout=GENERAL)).
            b2.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b2.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                                 0, nullptr, 0, nullptr, 1, &b2);
            vkEndCommandBuffer(cb);
            VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
            si.commandBufferCount = 1; si.pCommandBuffers = &cb;
            vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
            vkQueueWaitIdle(queue_);
        }
        vkFreeCommandBuffers(dev_, cmdPool_, 1, &cb);
    }

    VkImageViewCreateInfo ivci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    ivci.image    = rtImage_;
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format   = renderFormat_;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = ivci.subresourceRange.layerCount = 1;
    vkCreateImageView(dev_, &ivci, nullptr, &rtView_);

    // Update descriptor set contents in place — the set handle never changes,
    // so the scene-graph render node needs no awareness of this recreation.
    VkDescriptorImageInfo dii = {
        rtSampler_, rtView_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    };
    VkWriteDescriptorSet wds = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
                                 compDs_, 0, 0, 1,
                                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                 &dii, nullptr, nullptr };
    vkUpdateDescriptorSets(dev_, 1, &wds, 0, nullptr);

    w_ = w; h_ = h; fmt_ = renderFormat_;
    MLOG_INFO("render target %dx%d fmt=%d", w_, h_, int(fmt_));
    return true;
}

StereoCompositeParams Video::stereoParams(int outW, int outH) const {
    StereoCompositeParams p;
    p.outAspect = outH > 0 ? float(outW) / float(outH) : 1.0f;
    p.outW = outW;
    p.outH = outH;
    p.srcAspect = p.outAspect;
    if (srcAspectFn_) {
        const double a = srcAspectFn_();
        if (a > 0.01 && a < 100.0)
            p.srcAspect = float(a);
    }
    if (srcSizeFn_) {
        const QSize s = srcSizeFn_();
        if (s.isValid()) {
            p.srcW = s.width();
            p.srcH = s.height();
        }
    }
    p.blank = blank_.load() ? 1 : 0;
    if (!stereo_ || !stereo_->active()) {
        if (stereo_)
            stereo_->setMapSnapshot(0, p.layout, p.swap, p.halfMode,
                                    p.srcW, p.srcH, p.outW, p.outH);
        return p;
    }
    p.active = 1;
    // 2D→3D 暂以“2D 复制到双眼”占位（无深度）；3D 片源走 SBS/上下。
    p.layout = stereo_->layout();
    p.swap = stereo_->swap() ? 1 : 0;
    p.halfMode = stereo_->half() ? 1 : 0;

    // 参数变化时打一行（含每眼实际像素尺寸）：3D 几何问题一律先看这行，
    // 与 composite.frag 用同一套整数算式（splitX = outW/2）。
    if (!loggedMapValid_ || std::memcmp(&loggedMap_, &p, sizeof(p)) != 0) {
        loggedMap_ = p;
        loggedMapValid_ = true;
        const int splitX = std::max(p.outW / 2, 1);
        const float eyeW = float(splitX), eyeH = float(p.outH);
        float imgW = float(p.srcW), imgH = float(p.srcH);
        if (p.halfMode == 0) {
            if (p.layout == 1) imgH *= 0.5f;
            else               imgW *= 0.5f;
        }
        float sc = 1.0f;
        if (imgW >= 1.0f && imgH >= 1.0f)
            sc = std::min(eyeW / imgW, eyeH / imgH);
        MLOG_INFO("stereo map: out=%dx%d splitX=%d src=%dx%d layout=%s half=%d swap=%d"
                  " -> eye=%.1fx%.1f content=%.1fx%.1f",
                  p.outW, p.outH, splitX, p.srcW, p.srcH,
                  p.layout == 1 ? "tab" : "sbs", p.halfMode, p.swap,
                  eyeW, eyeH, imgW * sc, imgH * sc);
    }
    // RPC `get-stereo` 的数据源（与上面这行日志同源，不截图也能核对满不满屏）
    stereo_->setMapSnapshot(1, p.layout, p.swap, p.halfMode,
                            p.srcW, p.srcH, p.outW, p.outH);
    return p;
}

void Video::setCompositeObjects(VkPipeline pipe, VkPipelineLayout layout) {
    pipe_ = pipe; pipeLayout_ = layout;
}

void Video::kickstart() {
    update();
}

// ── Scene graph ─────────────────────────────────────────────────────────

QSGNode *Video::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
    static int fc = 0; fc++;
    if (paintCb_) paintCb_();   // diagnostic: Qt really painted this frame (RPC get-render-stats)
    if (g_video_t0 == 0.0) g_video_t0 = now();
    double t_upn = now();

    auto *node = static_cast<CompositeRenderNode*>(old);
    if (!node) {
        node = new CompositeRenderNode();
        node->win = window();
        node->owner = this;
        node->dev = dev_;
    }
    // 每帧同步 pipeline/layout：运行期 SDR↔HDR10 切换会重建 composite
    // pipeline（新 attachment 格式），节点若继续用旧句柄就是**已销毁对象**
    // （校验层 VUID-vkCmdBindPipeline-pipeline-parameter + 合成画面不更新）。
    node->pipe = pipe_;
    node->pipeLayout = pipeLayout_;
    if (auto *w = window()) {
        qreal dpr = w->devicePixelRatio();
        node->w = (int)(w->width() * dpr);
        node->h = (int)(w->height() * dpr);
    }

    // ── render target sizing (window framebuffer size) ────────────────
    // resize 节流：尺寸连续 RT_STABLE_FRAMES 帧未变才重建。拖动中
    // 每帧尺寸变化 → 只更新 pending（零重建）；停止后 ~10 帧重建一次
    //（2026-08-06 由 30 缩短——快速 resize 时重建曾被节流吞掉）。
    // 重建会触发 mpv reconfig（VSR 分辨率重配 + vsr_reconfigure），
    // 若每帧重建 → resize 拖动全程卡顿。
    if (node->w > 0 && node->h > 0) {
        // 目标尺寸 = 窗口 framebuffer 尺寸，宽度向上取偶（见 compositeWidth）。
        const int tgtW = compositeWidth(node->w), tgtH = node->h;
        if (formatDirty_) {
            // 格式切换（SDR↔HDR10）：不能用稳定计数节流——mpv 在同一帧稍后
            // 就会用新格式渲染，旧格式的 image 必须已经换掉。
            pendingW_ = tgtW;
            pendingH_ = tgtH;
            stableCount_ = RT_STABLE_FRAMES;
            formatDirty_ = false;
        }
        if (tgtW == pendingW_ && tgtH == pendingH_) {
            stableCount_++;
            if (stableCount_ >= RT_STABLE_FRAMES) {
                const int oldW = w_, oldH = h_;
                if (ensureRenderTarget(pendingW_, pendingH_) &&
                    (oldW != w_ || oldH != h_))
                    // 新建的 rt 是空图；没有新帧时 mpv 不会自己再画一次 →
                    // 必须本帧强制渲染当前帧，否则 resize 后画面全黑（暂停时
                    // 切 3D 实测：rt 追平了但内容没重画）。
                    renderRequested_.store(true);
            }
        } else {
            if (tgtW != pendingW_ || tgtH != pendingH_)
                VLOG("rt resize pending %dx%d (was %dx%d)",
                     tgtW, tgtH, pendingW_, pendingH_);
            pendingW_ = tgtW;
            pendingH_ = tgtH;
            stableCount_ = 0;
        }
        // 没有新帧时（暂停、或拖动结束后静止）updatePaintNode 不会再被调用，
        // 上面的"连续 N 次同尺寸"计数永远到不了阈值 → 渲染目标停在上一个尺寸。
        // 3D 下这会表现为画面只占半屏：mpv 仍把 3840×1080 塞进旧的 16:9 rt
        //（rt 未重建、composite 却按新窗口取样）。尺寸未追平时自我驱动补帧，
        // 计数到阈值（重建成功或失败）后条件自然为假，不会无界循环。
        if ((tgtW != w_ || tgtH != h_) && stableCount_ < RT_STABLE_FRAMES)
            update();
    }

    // ── mpv work ─────────────────────────────────────────────────────
    // 播放结束由事件线程的 MPV_EVENT_END_FILE 判定（见 main.cpp），
    // 此处只负责渲染。
    if (mpv_ && rtImage_ != VK_NULL_HANDLE) {
        double t_upd0 = now();
        uint64_t uf = mpv_->update();
        double t_upd1 = now();
        // Render also when the update callback fired without a new frame:
        // seek/reconfig leaves pending VO work (vo_libmpv flip_page waits
        // on next_frame) which render() must consume, or the core declares
        // the render context stuck and ends playback.
        const bool req = renderRequested_.exchange(false);
        bool need_render = uf > 0 || req;
        if (need_render) {
            // 只统计真实新帧（uf>0）；renderRequested_ 触发的状态渲染
            // （seek/reconfig 消费 pending VO 工作）不计入 benchmark。
            if (uf > 0) {
                if (benchT0_.load() == 0.0) benchT0_.store(now());
                benchFrames_.fetch_add(1);
                if (frameRenderedCb_) frameRenderedCb_();   // 段内 rendered 计数
            }
            double t_rnd0 = now();
            mpv_->render(rtImage_, renderFormat_, w_, h_);
            double t_rnd1 = now();
            // Diagnostic: a normal render takes 1-15 ms. A long block (typically
            // while the window is closing/hidden: the VO stops producing frames
            // and render() waits for flip_page's next_frame) pins the GUI thread,
            // which shows up as "the player is closed but the process/terminal
            // never exits" (reported 2026-11-20).
            if ((t_rnd1 - t_rnd0) > 0.3)
                MLOG_WARN("render blocked %.0f ms (up=%llu requested=%d) — GUI thread stuck here would block quit",
                          (t_rnd1 - t_rnd0) * 1000.0, (unsigned long long)uf, req ? 1 : 0);
            mpv_->reportSwap();
            double t_wait0 = now();
            vkQueueWaitIdle(queue_);
            double t_wait1 = now();
            if (blackProbe_) {
                probeFrameBlack();
            }
            if (dumpRt_)
                dumpRenderTarget();
            VLOG("#%-5d upn up=%.0fus rnd=%.0fus wait=%.0fus tot=%.0fus",
                 fc, (t_upd1 - t_upd0) * 1e6, (t_rnd1 - t_rnd0) * 1e6,
                 (t_wait1 - t_wait0) * 1e6, (t_wait1 - t_upn) * 1e6);
        }
    }

    // ── pass to render node ──────────────────────────────────────────
    node->curDs = compDs_;
    node->srcImage = rtImage_;
    // dirty 由 requestRender（mpv update callback invokeMethod 驱动）
    // 条件设置——这里绝不无条件 update()/postEvent（那会制造渲染
    // 事件风暴抢占事件循环，实测 EVT 400-1350ms 饿死输入；15a6f15
    // 的 aboutToBlock 无条件投递曾致 UI 卡顿回归，已删除）。

    return node;
}
