#pragma once
#include <string>
#include <vector>
#include <vulkan/vulkan.h>
#include <libplacebo/vulkan.h>
#include <libplacebo/log.h>

/// Owns the VkInstance + shared VkDevice (via libplacebo pl_vulkan_create).
/// RAII: destroys plVk/log/instance in dtor.
class VulkanContext {
public:
    ~VulkanContext();

    /// Create instance → pick first physical device → enable features
    /// (timeline semaphore) → pl_vulkan_create (single graphics queue).
    /// Returns false with message printed to stderr on failure.
    bool init();

    VkInstance instance() const { return inst_; }
    VkPhysicalDevice physicalDevice() const { return pd_; }
    VkDevice device() const { return dev_; }
    VkQueue queue() const { return queue_; }
    uint32_t queueFamilyIndex() const { return qfi_; }
    const VkPhysicalDeviceFeatures2 *features() const { return &f2_; }
    /// Device-level extensions enabled on dev_ (for mpv's pl_vulkan_import —
    /// 必须如实上报，否则 libplacebo 不加载 FD 导出/导入函数 → SIGSEGV).
    const char *const *deviceExtensions(int *num) const {
        *num = (int)devExts_.size();
        return devExts_.data();
    }
    /// Physical device name (for the OSD GPU line).
    const char *deviceName() const { return devName_.c_str(); }
    /// DRM render node fd of the physical device we render on (-1 when the
    /// driver exposes no DRM node, e.g. headless/windowless setups).
    ///
    /// mpv needs it for its **VAAPI interop**: `hwdec_vaapi.c` creates the VA
    /// display from a DRM render node (`create_drm_va_display()` reads the
    /// "drm_params_v2" native resource, i.e. MPV_RENDER_PARAM_DRM_DISPLAY_V2),
    /// and without it the zero-copy vaapi hwdec cannot be created at all — mpv
    /// silently falls back to `vaapi-copy` (GPU decode + download). The fd is
    /// obtained from VK_EXT_physical_device_drm so that multi-GPU machines get
    /// the node of the GPU we actually render with.
    int drmRenderFd() const { return drmRenderFd_; }
    const char *drmRenderNode() const { return drmRenderNode_.c_str(); }
    /// 物理设备 UUID（VkPhysicalDeviceIDProperties.deviceUUID）。用于和 CUDA
    /// 设备做同一性判断：我们的超分/插帧是 CUDA 产出 + Vulkan 零拷贝导入，
    /// 两者必须是同一张卡（详见 main.cpp 的 AI 可用性检查）。
    const uint8_t *deviceUuid() const { return uuid_; }

    /// True when the device was created with the DMA-BUF extensions
    /// (VK_EXT_external_memory_dma_buf + VK_EXT_image_drm_format_modifier).
    /// Both libmpv's hwdec interop and our own vf_dovi_vk need them to share
    /// images zero-copy; without them the DV reshape has to round-trip through
    /// system memory.
    bool dmaBufInteropEnabled() const { return dmaBufInterop_; }

    /// VK_EXT_swapchain_colorspace 是否已在该 instance 上启用。false = 该环境
    /// 不可能枚举 HDR 色彩空间（Qt 的 isFormatSupported 恒 false）→ HDR 上屏
    /// 直接退 SDR，不必再往下探测。
    bool swapchainColorspaceEnabled() const { return swapchainColorspaceExt_; }

private:
    bool open_drm_render_node(const char *path, const char *source);

    mutable std::string devName_;   // filled in init()
    std::string drmRenderNode_;     // filled in init()（VK_EXT_physical_device_drm）
    int drmRenderFd_ = -1;          // filled in init()
    uint8_t uuid_[16] = {};         // filled in init()（VkPhysicalDeviceIDProperties）

private:
    bool swapchainColorspaceExt_ = false;
    bool dmaBufInterop_ = false;
    bool physicalDeviceDrmExt_ = false;
    VkInstance inst_ = VK_NULL_HANDLE;
    VkPhysicalDevice pd_ = VK_NULL_HANDLE;
    VkDevice dev_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t qfi_ = 0;
    pl_vulkan plVk_ = nullptr;
    pl_log plLog_ = nullptr;

    VkPhysicalDeviceVulkan12Features vk12_ = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
    VkPhysicalDeviceVulkan13Features vk13_ = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &vk12_ };
    VkPhysicalDeviceFeatures2 f2_ = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &vk13_ };

    std::vector<const char *> devExts_;
};
