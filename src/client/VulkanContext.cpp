#include "VulkanContext.h"
#include "Log.h"
#include <libplacebo/vulkan.h>
#include <libplacebo/log.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include <fcntl.h>
#include <glob.h>
#include <unistd.h>

extern "C" {
PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance, const char*);
VkResult vkCreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance*);
VkResult vkEnumerateInstanceExtensionProperties(const char*, uint32_t*, VkExtensionProperties*);
VkResult vkEnumeratePhysicalDevices(VkInstance, uint32_t*, VkPhysicalDevice*);
void vkDestroyInstance(VkInstance, const VkAllocationCallbacks*);
void vkGetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties*);
void vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2*);
void vkGetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2*);
void vkGetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue*);
VkResult vkEnumerateDeviceExtensionProperties(VkPhysicalDevice, const char*, uint32_t*,
                                              VkExtensionProperties*);
}

/// loader 是否提供某个 instance 扩展（决定 HDR 色彩空间能否枚举）。
static bool instance_extension_available(const char *name) {
    uint32_t n = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr) != VK_SUCCESS || n == 0)
        return false;
    std::vector<VkExtensionProperties> exts(n);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &n, exts.data()) != VK_SUCCESS)
        return false;
    for (const auto &e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

/// Open a DRM render node and remember it (member is filled in init()).
bool VulkanContext::open_drm_render_node(const char *path, const char *source)
{
    const int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        MLOG_WARN("cannot open DRM render node %s (from %s): %s -- vaapi stays on "
                  "the copy path", path, source, strerror(errno));
        return false;
    }
    drmRenderFd_ = fd;
    drmRenderNode_ = path;
    MLOG_INFO("DRM render node %s (fd=%d, via %s) -> mpv vaapi/drmprime zero-copy",
              path, fd, source);
    return true;
}

/// 驱动是否提供某个 device 扩展（决定 dmabuf 零拷贝能否启用）。
static bool device_extension_available(VkPhysicalDevice pd, const char *name) {
    uint32_t n = 0;
    if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr) != VK_SUCCESS || n == 0)
        return false;
    std::vector<VkExtensionProperties> exts(n);
    if (vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data()) != VK_SUCCESS)
        return false;
    for (const auto &e : exts)
        if (std::strcmp(e.extensionName, name) == 0) return true;
    return false;
}

VulkanContext::~VulkanContext() {
    if (plVk_)  pl_vulkan_destroy(&plVk_);
    if (plLog_) pl_log_destroy(&plLog_);
    if (inst_)  vkDestroyInstance(inst_, nullptr);
    // mpv keeps the struct (talloc_memdup) but not an owned fd; main() declares
    // VulkanContext before MpvController, so mpv is gone by now.
    if (drmRenderFd_ >= 0) close(drmRenderFd_);
}

bool VulkanContext::init() {
    // HDR 上屏前提：VK_EXT_swapchain_colorspace 是 **instance** 扩展——未启用时
    // vkGetPhysicalDeviceSurfaceFormatsKHR 只返回 SRGB 色彩空间，
    // 于是 QRhiSwapChain::isFormatSupported(HDR10/scRGB/P3) 恒 false
    //（spike 实测：启用后同样一块 surface 列出 28 组 format/colorspace，
    //  HDR-capable 若干；见 docs/hdr-pipeline-investigation.md §10.1/§11.1）。
    // 防御：loader 不支持时**不能**让 vkCreateInstance 失败（老驱动/loader 上
    // 只是没有 HDR 能力），故先枚举可用性再决定是否加入。
    static const char *kSwapchainColorSpaceExt = "VK_EXT_swapchain_colorspace";
    // Define a graphics surface on the platform Qt will actually use. Wayland is
    // the primary target, but the AppImage also ships the xcb plugin; Xvfb /
    // Xwayland testing and X11 desktops select it. Enable only extensions the
    // loader exposes so an X11-only or Wayland-only host can still start.
    std::vector<const char *> instExts = { VK_KHR_SURFACE_EXTENSION_NAME };
    for (const char *ext : { "VK_KHR_wayland_surface", "VK_KHR_xcb_surface",
                             "VK_KHR_xlib_surface" }) {
        if (instance_extension_available(ext)) {
            instExts.push_back(ext);
            MLOG_INFO("instance ext %s enabled", ext);
        } else {
            MLOG_INFO("instance ext %s NOT available", ext);
        }
    }
    if (instance_extension_available(kSwapchainColorSpaceExt)) {
        instExts.push_back(kSwapchainColorSpaceExt);
        swapchainColorspaceExt_ = true;
        MLOG_INFO("instance ext %s enabled (HDR swapchain color spaces enumerable)",
                  kSwapchainColorSpaceExt);
    } else {
        MLOG_INFO("instance ext %s NOT available -> HDR output disabled (staying SDR)",
                  kSwapchainColorSpaceExt);
    }

    VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr,
                             "vsr-player", 0, "vsr", 0, VK_API_VERSION_1_2 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0,
                                 &ai, 0, nullptr,
                                 (uint32_t)instExts.size(), instExts.data() };
    if (vkCreateInstance(&ici, nullptr, &inst_) != VK_SUCCESS) {
        MLOG_ERR("vkCreateInstance failed");
        return false;
    }

    uint32_t nc = 0; vkEnumeratePhysicalDevices(inst_, &nc, nullptr);
    if (nc == 0) { MLOG_ERR("no physical devices"); return false; }
    std::vector<VkPhysicalDevice> pds(nc);
    vkEnumeratePhysicalDevices(inst_, &nc, pds.data());
    pd_ = pds[0];

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pd_, &props);
    devName_ = props.deviceName;

    // 物理设备 UUID：和 CUDA 设备做同一性判断的唯一可靠依据（nvdec + VSR
    // 的零拷贝要求 CUDA 上下文与 Vulkan 设备是同一张卡）。mpv 自己的
    // cuda_vk 也是按这个 16 字节 UUID 匹配的（hwdec_cuda_vk.c）。
    {
        VkPhysicalDeviceIDProperties idp = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &idp };
        vkGetPhysicalDeviceProperties2(pd_, &p2);
        static_assert(sizeof(uuid_) == sizeof(idp.deviceUUID), "uuid size");
        memcpy(uuid_, idp.deviceUUID, sizeof(uuid_));
        MLOG_INFO("GPU: %s uuid=%02x%02x%02x%02x…", devName_.c_str(),
                  uuid_[0], uuid_[1], uuid_[2], uuid_[3]);
    }

    vk12_.timelineSemaphore = VK_TRUE;
    vkGetPhysicalDeviceFeatures2(pd_, &f2_);

    // DRM render node of the GPU we render on — mpv creates its VA display from
    // it and its drmprime interop derives the DRM device from it
    // (mpv/include/mpv/render_gl.h: "DRM render node. Used for VAAPI interop.").
    // Without it every hardware-decoded frame falls back to *-copy.
    // Sources, in decreasing order of confidence:
    //   1. VSR_DRM_NODE=off | /dev/dri/renderDxxx — explicit override/escape hatch
    //   2. VK_EXT_physical_device_drm             — the node of *this* GPU, which
    //      is the only correct answer on a multi-GPU box (Mesa and NVIDIA both
    //      expose it; it is a **device** extension, queryable through
    //      vkGetPhysicalDeviceProperties2 without creating a device)
    //   3. by elimination: with exactly one render node on the system it has to
    //      be ours (mpv's own drmprime hwdec falls back to a hard-coded
    //      renderD128 here; we at least refuse to guess when there are several,
    //      because a wrong node silently disables the interop instead of
    //      enabling it).
    const char *node_env = getenv("VSR_DRM_NODE");
    if (node_env && (!*node_env || !strcmp(node_env, "0") ||
                     !strcmp(node_env, "off") || !strcmp(node_env, "no"))) {
        MLOG_INFO("DRM render node disabled by VSR_DRM_NODE=%s (vaapi stays on "
                  "the copy path)", node_env);
    } else if (node_env && node_env[0] == '/') {
        open_drm_render_node(node_env, "VSR_DRM_NODE");
    } else if (device_extension_available(pd_,
                                          VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME)) {
        VkPhysicalDeviceDrmPropertiesEXT drm = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 p2d = {
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drm };
        vkGetPhysicalDeviceProperties2(pd_, &p2d);
        if (drm.hasRender) {
            // The node name uses the DRM **minor** (renderD128 = minor 128);
            // renderMajor is just the char major (always 226 on Linux).
            char path[64];
            snprintf(path, sizeof path, "/dev/dri/renderD%llu",
                     (unsigned long long)drm.renderMinor);
            open_drm_render_node(path, "VK_EXT_physical_device_drm");
        } else {
            MLOG_INFO("physical device has no DRM render node (vaapi stays on the "
                      "copy path)");
        }
    } else {
        glob_t g = {};
        const int gr = glob("/dev/dri/renderD*", 0, nullptr, &g);
        if (gr == 0 && g.gl_pathc == 1) {
            open_drm_render_node(g.gl_pathv[0], "only render node on the system");
        } else {
            MLOG_INFO("no VK_EXT_physical_device_drm and %zu DRM render node(s) "
                      "found -> cannot tell which one is ours (vaapi stays on the "
                      "copy path)", gr == 0 ? g.gl_pathc : 0);
        }
        globfree(&g);
    }

    pl_log_params lc = {}; lc.log_level = PL_LOG_WARN;
    plLog_ = pl_log_create(PL_API_VER, &lc);

    // CUDA↔Vulkan interop (nvdec 帧导入 + VSR CUDA 输出导出) 需要 FD 导出/
    // 导入支持。mpv 的 cuda_vk mapper 通过 PL_HANDLE_FD 导入纹理，
    // 设备必须启用这两个扩展，否则 libplacebo 中 vkImportMemoryFdKHR 等
    // 函数指针为 NULL → SIGSEGV。
    devExts_ = { VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                 VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
                 VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME };
    // vaapi / drmprime 零拷贝：libplacebo 只有在设备启用了
    // VK_EXT_external_memory_dma_buf（并且能查 DRM format modifier）时才把
    // PL_HANDLE_DMA_BUF 放进 import_caps，而 mpv 的 dmabuf interop 正是靠它
    // （dmabuf_interop_pl.c: "requires support for PL_HANDLE_DMA_BUF import"）。
    // 缺了这两项，mpv 的零拷贝 hwdec 全部失效 → 静默掉到 vaapi-copy。
    // Both are needed (libplacebo only advertises PL_HANDLE_DMA_BUF when it can
    // also query the DRM format modifier), so report the pair as one feature.
    bool dmabuf_have = true;
    for (const char *ext : { VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
                             VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME }) {
        if (device_extension_available(pd_, ext)) {
            devExts_.push_back(ext);
            MLOG_INFO("device ext %s enabled (dmabuf hwdec interop)", ext);
        } else {
            dmabuf_have = false;
            MLOG_INFO("device ext %s NOT available -> dmabuf hwdec interop "
                      "disabled (mpv falls back to *-copy)", ext);
        }
    }
    dmaBufInterop_ = dmabuf_have;
    pl_vulkan_params vp = {};
    vp.instance = inst_; vp.get_proc_addr = vkGetInstanceProcAddr;
    vp.device = pd_; vp.features = &f2_;
    vp.extensions = devExts_.data(); vp.num_extensions = (int)devExts_.size();
    vp.queue_count = 1;
    plVk_ = pl_vulkan_create(plLog_, &vp);
    if (!plVk_) { MLOG_ERR("pl_vulkan_create failed"); return false; }
    dev_ = plVk_->device;
    qfi_ = plVk_->queue_graphics.index;
    vkGetDeviceQueue(dev_, qfi_, 0, &queue_);
    return true;
}
