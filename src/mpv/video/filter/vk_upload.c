// vk_upload.c — see vk_upload.h.
//
// This is the plumbing that vf_dovi_vk used to own: the private pl_vulkan
// device (matched to the VO's GPU by UUID), the pool of exportable output
// images, per-plane dmabuf import, the software upload path, and the
// hold/semaphore handshake that makes an exported dmabuf safe for the VO to
// sample. It moved out unchanged so that the generic upload filter (vf_vkup)
// and the Dolby Vision reshape can share it instead of growing two copies.

#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "video/img_format.h"
#include "video/fmt-conversion.h"
#include "video/mp_image.h"
#include "video/mp_image_pool.h"
#include "video/sws_utils.h"
#include "common/common.h"
#include "common/msg.h"
#include "options/m_option.h"

#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>

#include <libplacebo/colorspace.h>
#include <libplacebo/log.h>
#include <libplacebo/renderer.h>
#include <libplacebo/vulkan.h>

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dovi_meta.h"
#include "vk_upload.h"

// Upper bound on output slots (created lazily, only as many as are in flight at
// once). A slot is reused only after every frame referencing it has been
// released by the whole pipeline; the VO keeps a couple of frames, so the
// normal count is 2-3. 1080p: 8.3 MB per slot, 4K: 33 MB.
#define OUT_SLOTS 8

// DRM_FORMAT_ABGR2101010 = fourcc_code('A', 'B', '3', '0'): 10-bit ABGR with
// the padding in the top two bits, i.e. the DRM spelling of
// VK_FORMAT_A2B10G10R10_UNORM_PACK32 / IMGFMT_X2BGR10. libplacebo reports the
// same value as pl_fmt.fourcc; this constant is only a fallback.
#define DRM_FMT_ABGR2101010 0x30334241u

// ── Device / pool state ────────────────────────────────────────────────────

struct vk_ctx;

struct slot {
    struct vk_ctx *ctx;
    pl_tex tex;
    // Host-readable copy target for the diagnostic dump (VSR_DOVI_VK_SELFTEST).
    // The exported image itself must not ask for host access: RADV only
    // exposes DRM modifiers whose images are not host readable/writable, so
    // libplacebo cannot create an exportable texture with host flags there.
    // The dump is made through a blit instead.
    pl_tex dump;
    int fd;
    size_t size;
    size_t offset;
    size_t pitch;
    uint64_t modifier;
    int w, h;
    AVDRMFrameDescriptor desc;
    atomic_bool busy;   // an output frame still references this slot
    // Exporting to another VkDevice goes through pl_vulkan_hold/release, which
    // is what transitions the image into a layout other devices can read and
    // fires a semaphore when the render is done.
    VkSemaphore sem;
    uint64_t sem_value;
    bool held;
};

struct stage_tex {
    pl_tex tex;
    pl_fmt fmt;
    int w, h;
};

// Zero-copy export plane: a LINEAR-modifier VkImage backed by host-visible,
// exportable memory. The CPU writes the frame through `map`; nothing is
// submitted on the GPU, only the exported dmabuf is shared.
struct vkup_linear {
    VkImage image;
    VkDeviceMemory mem;
    int fd;
    size_t size, offset, pitch;
    void *map;
    bool coherent;
};

// Raw device entry points used only by the zero-copy export path (see
// vkup_linear_create). Loaded once from the device libplacebo created.
struct vkup_raw_fns {
    PFN_vkCreateImage CreateImage;
    PFN_vkDestroyImage DestroyImage;
    PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkBindImageMemory BindImageMemory;
    PFN_vkGetImageSubresourceLayout GetImageSubresourceLayout;
    PFN_vkGetMemoryFdKHR GetMemoryFdKHR;
    PFN_vkMapMemory MapMemory;
    PFN_vkUnmapMemory UnmapMemory;
    PFN_vkFlushMappedMemoryRanges FlushMappedMemoryRanges;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
};

// Refcounted GPU side: output frames outlive the filter (pin teardown happens
// after f_destroy), so device, renderer and pools are reference counted like
// the CUDA context in vf_hwup (see cuda_shared.h).
// YUV counterpart of `struct slot`: one exportable image per plane of an
// NV12/P010 frame, exported so the VO can import the dmabuf zero-copy.
struct yuv_slot {
    struct vk_ctx *ctx;
    pl_tex tex[2];
    // Same as `slot.dump`: host-readable copy target for VSR_VKUP_DUMP.
    pl_tex dump[2];
    // Zero-copy plane export (see `struct vkup_linear`): `tex`, `dump` and
    // `sem` stay unused when `linear` is set.
    bool linear;
    VkImage image[2];
    VkDeviceMemory vkmem[2];
    uint8_t *map[2], *host[2];
    bool coherent[2];
    int fd[2];
    size_t size[2], offset[2], pitch[2];
    uint64_t modifier[2];
    uint32_t fourcc;
    int imgfmt;
    int w, h;
    AVDRMFrameDescriptor desc;
    // Same handshake as `struct slot`: an exported texture's contents are
    // undefined until it has been released to the external reader
    // (pl_vulkan_hold), which is also what fires the semaphore.
    VkSemaphore sem;
    uint64_t sem_value;
    bool held;
    atomic_bool busy;
};

struct vk_ctx {
    atomic_int refs;
    const char *name;      // log prefix (the filter that created the context)
    bool path_logged;      // one-shot "how this frame got here" info line
    struct mp_log *log;
    pl_log plog;
    pl_vulkan vk;
    pl_gpu gpu;
    pl_renderer rr;
    pl_fmt fmt_out;
    pl_fmt fmt_r8, fmt_rg8, fmt_r16, fmt_rg16, fmt_rx10, fmt_rxgx10;
    int w, h;
    int num_slots;
    struct slot slots[OUT_SLOTS];
    int num_yslots;
    struct yuv_slot yslots[OUT_SLOTS];
    // Fallback upload paths when the zero-copy LINEAR export is unavailable:
    // can an exported plane image also be host-writable (direct pl_tex_upload),
    // or does the frame need a staging texture + blit?
    bool yuv_direct;
    // Zero-copy export path: exportable LINEAR-modifier images backed by
    // host-visible memory (works on RADV and ANV; the CPU writes the dmabuf
    // directly). The capability check runs once.
    bool yuv_linear, yuv_linear_probed, yuv_linear_logged;
    struct vkup_raw_fns vkf;
    bool vkf_ok;
    struct stage_tex stage[MP_MAX_PLANES];
    AVBufferRef *frames;   // AVHWFramesContext(DRM), for downloads
    AVBufferRef *frames_yuv; int frames_yuv_fmt;   // vf_vkup output
    // Per bit depth: this device cannot export the plane images at all
    // (driver/format limitation). Remembered so the filter stops retrying on
    // every frame and falls back once.
    bool yuv_export_failed[2];
    bool yuv_fallback_logged;
    AVBufferRef *drm_dev;  // AVHWDeviceContext(DRM), render node
    AVBufferRef *derived;  // AVHWFramesContext(DRM) derived from the decoder's
    const void *derived_src;
    int frame_num;
};

// ── Zero-copy plane export (raw Vulkan helpers) ───────────────────────────
//
// vf_vkup's exported planes normally go through libplacebo textures. That
// fails on RADV when the export image asks for host access: libplacebo adds
// VK_IMAGE_USAGE_HOST_TRANSFER_BIT (Mesa 26.2+ exposes VK_EXT_host_image_copy
// on RADV) and RADV's DRM-modifier formats do not support that usage, so
// pl_tex_create fails (and with it the direct upload). RADV and ANV do allow
// exportable LINEAR-modifier images backed by host-visible memory, so this
// path creates those VkImages directly, maps them once and lets the CPU write
// the frame into the dmabuf with plain memcpy: no GPU commands, no staging
// texture, no blit.

static bool vkup_load_fns(struct vk_ctx *c)
{
    if (c->vkf_ok)
        return true;
    PFN_vkGetInstanceProcAddr gipa = c->vk->get_proc_addr;
    if (!gipa)
        return false;
    PFN_vkGetDeviceProcAddr gdpa =
        (PFN_vkGetDeviceProcAddr)gipa(c->vk->instance, "vkGetDeviceProcAddr");
    if (!gdpa)
        return false;
#define VKUP_LOAD(field, name)                                             \
    do {                                                                   \
        c->vkf.field = (PFN_##name)gdpa(c->vk->device, #name);             \
        if (!c->vkf.field)                                                 \
            return false;                                                  \
    } while (0)
    VKUP_LOAD(CreateImage, vkCreateImage);
    VKUP_LOAD(DestroyImage, vkDestroyImage);
    VKUP_LOAD(GetImageMemoryRequirements, vkGetImageMemoryRequirements);
    VKUP_LOAD(AllocateMemory, vkAllocateMemory);
    VKUP_LOAD(FreeMemory, vkFreeMemory);
    VKUP_LOAD(BindImageMemory, vkBindImageMemory);
    VKUP_LOAD(GetImageSubresourceLayout, vkGetImageSubresourceLayout);
    VKUP_LOAD(GetMemoryFdKHR, vkGetMemoryFdKHR);
    VKUP_LOAD(MapMemory, vkMapMemory);
    VKUP_LOAD(UnmapMemory, vkUnmapMemory);
    VKUP_LOAD(FlushMappedMemoryRanges, vkFlushMappedMemoryRanges);
#undef VKUP_LOAD
    c->vkf.GetPhysicalDeviceMemoryProperties =
        (PFN_vkGetPhysicalDeviceMemoryProperties)
            gipa(c->vk->instance, "vkGetPhysicalDeviceMemoryProperties");
    if (!c->vkf.GetPhysicalDeviceMemoryProperties)
        return false;
    c->vkf_ok = true;
    return true;
}

static VkFormat vkup_vkfmt(struct vk_ctx *c, pl_fmt fmt)
{
    if (fmt == c->fmt_r8)
        return VK_FORMAT_R8_UNORM;
    if (fmt == c->fmt_rg8)
        return VK_FORMAT_R8G8_UNORM;
    if (fmt == c->fmt_r16)
        return VK_FORMAT_R16_UNORM;
    if (fmt == c->fmt_rg16)
        return VK_FORMAT_R16G16_UNORM;
    return VK_FORMAT_UNDEFINED;
}

static void vkup_linear_destroy(struct vk_ctx *c, struct vkup_linear *l)
{
    if (l->map && l->mem != VK_NULL_HANDLE)
        c->vkf.UnmapMemory(c->vk->device, l->mem);
    if (l->mem != VK_NULL_HANDLE)
        c->vkf.FreeMemory(c->vk->device, l->mem, NULL);
    if (l->image != VK_NULL_HANDLE)
        c->vkf.DestroyImage(c->vk->device, l->image, NULL);
    if (l->fd >= 0)
        close(l->fd);
    memset(l, 0, sizeof(*l));
    l->fd = -1;
}

static bool vkup_linear_create(struct vk_ctx *c, pl_fmt fmt, int w, int h,
                               struct vkup_linear *out)
{
    memset(out, 0, sizeof(*out));
    out->fd = -1;
    if (!c->vkf_ok)
        return false;
    VkFormat vkf = vkup_vkfmt(c, fmt);
    if (vkf == VK_FORMAT_UNDEFINED || fmt->texel_size <= 0)
        return false;

    uint32_t qfs[4];
    int nqf = 0;
    const uint32_t cand[3] = {
        c->vk->queue_graphics.index,
        c->vk->queue_compute.index,
        c->vk->queue_transfer.index,
    };
    for (int i = 0; i < 3; i++) {
        bool dup = false;
        for (int j = 0; j < nqf; j++)
            dup |= qfs[j] == cand[i];
        if (!dup)
            qfs[nqf++] = cand[i];
    }

    // Explicit LINEAR layout: RADV requires a non-zero rowPitch that is a
    // multiple of 256 bytes here (a zero, 128 or 192 rowPitch makes
    // vkCreateImage fail on RADV), so pad the plane rows to 256 bytes and
    // keep the final pitch from the driver's subresource layout.
    const VkDeviceSize rowbytes = (VkDeviceSize)w * fmt->texel_size;
    const VkDeviceSize padded = (rowbytes + 255) & ~(VkDeviceSize)255;
    VkSubresourceLayout plane_layout = {
        .rowPitch = padded,
        .offset = 0,
    };
    VkImageDrmFormatModifierExplicitCreateInfoEXT mod_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifier = 0, // DRM_FORMAT_MOD_LINEAR
        .drmFormatModifierPlaneCount = 1,
        .pPlaneLayouts = &plane_layout,
    };
    VkExternalMemoryImageCreateInfo ext_info = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
        .pNext = &mod_info,
    };
    VkImageCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &ext_info,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = vkf,
        .extent = { w, h, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        // The image is written on the CPU and sampled by the importer; no
        // host-transfer usage (that is what RADV rejects on modifiers).
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
        .sharingMode = nqf > 1 ? VK_SHARING_MODE_CONCURRENT
                               : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = (uint32_t)nqf,
        .pQueueFamilyIndices = qfs,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkDevice dev = c->vk->device;
    if (c->vkf.CreateImage(dev, &ici, NULL, &out->image) != VK_SUCCESS)
        goto fail;

    VkMemoryRequirements req;
    c->vkf.GetImageMemoryRequirements(dev, out->image, &req);
    VkPhysicalDeviceMemoryProperties mp;
    c->vkf.GetPhysicalDeviceMemoryProperties(c->vk->phys_device, &mp);
    VkDeviceMemory mem = VK_NULL_HANDLE;
    bool coherent = false;
    // Prefer host-coherent memory so the CPU writes need no explicit flush;
    // fall back to any host-visible type and flush when needed.
    for (int pass = 0; pass < 2 && mem == VK_NULL_HANDLE; pass++) {
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            if (!(req.memoryTypeBits & (1u << i)))
                continue;
            const VkMemoryPropertyFlags pf =
                mp.memoryTypes[i].propertyFlags;
            if (!(pf & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
                continue;
            if (pass == 0 && !(pf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
                continue;
            VkExportMemoryAllocateInfo emi = {
                .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
                .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
            };
            VkMemoryDedicatedAllocateInfo ded = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
                .image = out->image,
            };
            emi.pNext = &ded;
            VkMemoryAllocateInfo mai = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                .pNext = &emi,
                .allocationSize = req.size,
                .memoryTypeIndex = i,
            };
            if (c->vkf.AllocateMemory(dev, &mai, NULL, &mem) == VK_SUCCESS) {
                coherent = (pf & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
                break;
            }
        }
    }
    if (mem == VK_NULL_HANDLE)
        goto fail;
    out->mem = mem;
    if (c->vkf.BindImageMemory(dev, out->image, mem, 0) != VK_SUCCESS)
        goto fail;

    VkSubresourceLayout layout = {0};
    VkImageSubresource sub = {
        .aspectMask = VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT,
    };
    c->vkf.GetImageSubresourceLayout(dev, out->image, &sub, &layout);
    if (layout.rowPitch < rowbytes)
        goto fail;

    void *map = NULL;
    if (c->vkf.MapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &map) != VK_SUCCESS)
        goto fail;
    out->map = map;
    VkMemoryGetFdInfoKHR fd_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
        .memory = mem,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
    };
    int fd = -1;
    if (c->vkf.GetMemoryFdKHR(dev, &fd_info, &fd) != VK_SUCCESS || fd < 0)
        goto fail;
    out->fd = fd;
    out->size = (size_t)req.size;
    out->offset = (size_t)layout.offset;
    out->pitch = (size_t)layout.rowPitch;
    out->coherent = coherent;
    return true;

fail:
    vkup_linear_destroy(c, out);
    return false;
}

static void vkup_slot_linear_clear(struct vk_ctx *c, struct yuv_slot *s)
{
    for (int p = 0; p < 2; p++) {
        if (s->map[p])
            c->vkf.UnmapMemory(c->vk->device, s->vkmem[p]);
        if (s->vkmem[p] != VK_NULL_HANDLE)
            c->vkf.FreeMemory(c->vk->device, s->vkmem[p], NULL);
        if (s->image[p] != VK_NULL_HANDLE)
            c->vkf.DestroyImage(c->vk->device, s->image[p], NULL);
        if (s->fd[p] >= 0)
            close(s->fd[p]);
        s->map[p] = s->host[p] = NULL;
        s->vkmem[p] = VK_NULL_HANDLE;
        s->image[p] = VK_NULL_HANDLE;
        s->fd[p] = -1;
    }
    s->linear = false;
}

static bool vkup_linear_probe(struct vk_ctx *c)
{
    struct vkup_linear probe;
    if (!vkup_linear_create(c, c->fmt_r16, 64, 64, &probe))
        return false;
    vkup_linear_destroy(c, &probe);
    return true;
}

static struct vk_ctx *ctx_ref(struct vk_ctx *c)
{
    atomic_fetch_add_explicit(&c->refs, 1, memory_order_relaxed);
    return c;
}

static void ctx_destroy(struct vk_ctx *c)
{
    for (int i = 0; i < c->num_slots; i++) {
        struct slot *s = &c->slots[i];
        // pl_tex_destroy also releases the exported dmabuf, whose fd stays
        // owned by libplacebo (the AVDRMFrameDescriptor only borrows it).
        if (s->tex)
            pl_tex_destroy(c->gpu, &s->tex);
        if (s->dump)
            pl_tex_destroy(c->gpu, &s->dump);
        if (s->sem)
            pl_vulkan_sem_destroy(c->gpu, &s->sem);
    }
    for (int i = 0; i < c->num_yslots; i++) {
        if (c->yslots[i].linear)
            vkup_slot_linear_clear(c, &c->yslots[i]);
        for (int p = 0; p < 2; p++) {
            if (c->yslots[i].tex[p])
                pl_tex_destroy(c->gpu, &c->yslots[i].tex[p]);
            if (c->yslots[i].dump[p])
                pl_tex_destroy(c->gpu, &c->yslots[i].dump[p]);
        }
        if (c->yslots[i].sem)
            pl_vulkan_sem_destroy(c->gpu, &c->yslots[i].sem);
    }
    for (int i = 0; i < MP_ARRAY_SIZE(c->stage); i++) {
        if (c->stage[i].tex)
            pl_tex_destroy(c->gpu, &c->stage[i].tex);
    }
    av_buffer_unref(&c->frames);
    av_buffer_unref(&c->frames_yuv);
    av_buffer_unref(&c->derived);
    av_buffer_unref(&c->drm_dev);
    if (c->rr)
        pl_renderer_destroy(&c->rr);
    if (c->vk)
        pl_vulkan_destroy(&c->vk);
    if (c->plog)
        pl_log_destroy(&c->plog);
    talloc_free(c);
}

void vku_ctx_release(struct vk_ctx *c)
{
    if (!c)
        return;
    if (atomic_fetch_sub_explicit(&c->refs, 1, memory_order_acq_rel) != 1)
        return;
    ctx_destroy(c);
}

// ── Output frames ──────────────────────────────────────────────────────────

static void slot_frame_release(void *opaque, uint8_t *data)
{
    struct slot *s = opaque;
    (void)data;
    atomic_store_explicit(&s->busy, false, memory_order_release);
    vku_ctx_release(s->ctx);
}

static void image_dtor(void *ptr)
{
    struct mp_image *mpi = ptr;
    for (int p = 0; p < MP_MAX_PLANES; p++)
        av_buffer_unref(&mpi->bufs[p]);
    av_buffer_unref(&mpi->hwctx);
    av_buffer_unref(&mpi->icc_profile);
    av_buffer_unref(&mpi->a53_cc);
    av_buffer_unref(&mpi->dovi);
    av_buffer_unref(&mpi->film_grain);
    for (int n = 0; n < mpi->num_ff_side_data; n++)
        av_buffer_unref(&mpi->ff_side_data[n].buf);
    talloc_free(mpi->ff_side_data);
}

struct mp_image *vku_wrap_output(struct slot *s, struct mp_image *src, bool dovi)
{
    struct mp_image *out = talloc_zero(NULL, struct mp_image);
    if (!out)
        return NULL;
    talloc_set_destructor(out, image_dtor);

    ctx_ref(s->ctx);
    atomic_store_explicit(&s->busy, true, memory_order_release);
    out->bufs[0] = av_buffer_create((uint8_t *)&s->desc, sizeof(s->desc),
                                    slot_frame_release, s, 0);
    if (!out->bufs[0]) {
        vku_ctx_release(s->ctx);
        talloc_free(out);
        return NULL;
    }

    // hw_subfmt is what mpv's drmprime mapper turns into the mapped format;
    // the descriptor pointer lives in planes[0] like FFmpeg's DRM_PRIME frames.
    mp_image_sethwfmt(out, IMGFMT_DRMPRIME, IMGFMT_X2BGR10);
    mp_image_set_size(out, s->w, s->h);
    out->planes[0] = (uint8_t *)&s->desc;
    out->hwctx = s->ctx->frames ? av_buffer_ref(s->ctx->frames) : NULL;

    mp_image_params_guess_csp(&out->params);
    out->params.color = src->params.color;
    out->params.chroma_location = src->params.chroma_location;
    out->params.p_w = src->params.p_w;
    out->params.p_h = src->params.p_h;
    out->params.rotate = src->params.rotate;
    out->params.stereo3d = src->params.stereo3d;
    if (dovi) {
        // The pixels are PQ/BT.2020 now: tag them and make sure nothing
        // downstream applies the RPU a second time.
        params_apply_dovi_output(&out->params);
    } else {
        // Repacked as RGB in the frame's own colour space; only the layout
        // changes, so drop the DV mapping instead of re-tagging the colour.
        out->params.repr.sys = PL_COLOR_SYSTEM_RGB;
        out->params.repr.levels = PL_COLOR_LEVELS_FULL;
        out->params.repr.dovi = NULL;
    }
    out->params.w = s->w;
    out->params.h = s->h;

    out->pts = src->pts;
    out->dts = src->dts;
    out->nominal_fps = src->nominal_fps;
    return out;
}

// ── Initialisation ─────────────────────────────────────────────────────────

static void pl_log_cb(void *priv, enum pl_log_level level, const char *msg)
{
    struct vk_ctx *c = priv;
    int lev;
    switch (level) {
    case PL_LOG_FATAL:
    case PL_LOG_ERR:   lev = MSGL_ERR;  break;
    case PL_LOG_WARN:  lev = MSGL_WARN; break;
    case PL_LOG_INFO:  lev = MSGL_V;    break;
    default:           lev = MSGL_TRACE; break;
    }
    mp_msg(c->log, lev, "%s: %s\n", c->name ? c->name : "vulkan", msg);
}

// "30a67003a20e3136a9b1cef1823e88b1" / "30a67003-a20e-…" → 16 bytes
static bool parse_uuid16(const char *s, unsigned char out[16])
{
    if (!s || !*s)
        return false;
    int n = 0, hi = -1;
    for (; *s; s++) {
        int c = *s;
        if (c == '-' || c == ':')
            continue;
        int v;
        if (c >= '0' && c <= '9') v = c - '0';
        else if (c >= 'a' && c <= 'f') v = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v = c - 'A' + 10;
        else return false;
        if (hi < 0) {
            hi = v;
        } else {
            if (n >= 16)
                return false;
            out[n++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }
    return n == 16 && hi < 0;
}

// The DRM render node as an AVHWDeviceContext: used for the output frames'
// hw_frames_ctx (so hwdownload can read them) and as the device a decoder's
// frames are derived onto when we map VAAPI surfaces to dmabufs.
static AVBufferRef *drm_device(struct vk_ctx *c)
{
    if (c->drm_dev)
        return c->drm_dev;
    const char *node = getenv("VSR_DRM_NODE");
    if (!node || !*node)
        node = "/dev/dri/renderD128";
    if (av_hwdevice_ctx_create(&c->drm_dev, AV_HWDEVICE_TYPE_DRM, node, NULL, 0) < 0) {
        c->drm_dev = NULL;
        mp_verbose(c->log, "dovi_vk: no DRM device at %s, frames will not be "
                   "downloadable and vaapi frames cannot be exported\n", node);
    }
    return c->drm_dev;
}

static void ensure_frames_ref(struct vk_ctx *c, int w, int h)
{
    if (c->frames)
        return;
    AVBufferRef *dev = drm_device(c);
    if (!dev)
        return;
    AVBufferRef *ref = av_hwframe_ctx_alloc(dev);
    if (!ref)
        return;
    AVHWFramesContext *fc = (AVHWFramesContext *)ref->data;
    fc->format = AV_PIX_FMT_DRM_PRIME;
    fc->sw_format = AV_PIX_FMT_X2BGR10;
    fc->width = w;
    fc->height = h;
    if (av_hwframe_ctx_init(ref) < 0) {
        mp_verbose(c->log, "dovi_vk: DRM frames ctx init failed\n");
        av_buffer_unref(&ref);
        return;
    }
    c->frames = ref;
}

// Diagnostic mode: VSR_DOVI_VK_SELFTEST=<dir> makes the exported images
// readable and dumps every rendered frame as raw X2BGR10, which is how the
// colours are verified against vf_dovi / the lavfi path (a tiled dmabuf cannot
// be read back through FFmpeg's DRM mapping, and --vo=image needs exactly
// that).
static const char *selftest_dir(void)
{
    const char *dir = getenv("VSR_DOVI_VK_SELFTEST");
    return dir && *dir ? dir : NULL;
}

static void selftest_dump(struct vk_ctx *c, struct slot *s)
{
    const char *dir = selftest_dir();
    if (!dir)
        return;
    // The exported texture has no host access (see struct slot): blit it into
    // a host-readable copy first. This also works on RADV, where an
    // exportable+host-readable texture cannot be created at all.
    if (!s->dump) {
        s->dump = pl_tex_create(c->gpu, pl_tex_params(
            .w = s->w,
            .h = s->h,
            .format = s->tex->params.format,
            .host_readable = true,
            .blit_dst = true,
            .debug_tag = "dovi_vk dump"));
        if (!s->dump) {
            mp_warn(c->log, "dovi_vk: cannot create the selftest dump texture\n");
            return;
        }
    }
    pl_tex_blit(c->gpu, pl_tex_blit_params(
        .src = s->tex,
        .dst = s->dump,
        .src_rc = { 0, 0, 0, s->w, s->h, 1 },
        .dst_rc = { 0, 0, 0, s->w, s->h, 1 }));
    pl_gpu_finish(c->gpu);
    size_t size = (size_t)s->w * s->h * 4;
    uint32_t *buf = malloc(size);
    if (!buf)
        return;
    bool ok = pl_tex_download(c->gpu, pl_tex_transfer_params(
        .tex = s->dump,
        .ptr = buf,
        .row_pitch = (size_t)s->w * 4,
        .rc = {0, 0, 0, s->w, s->h, 1}));
    if (ok) {
        char path[512];
        snprintf(path, sizeof(path), "%s/vk_%06d.rgb", dir, c->frame_num);
        FILE *fp = fopen(path, "wb");
        if (fp) {
            fwrite(buf, 1, size, fp);
            fclose(fp);
        }
    }
    free(buf);
    c->frame_num++;
}

static bool create_slot(struct mp_filter *f, struct vk_ctx *c, struct slot *s)
{
    s->ctx = c;
    s->w = c->w;
    s->h = c->h;
    s->fd = -1;
    s->tex = pl_tex_create(c->gpu, pl_tex_params(
        .w = c->w,
        .h = c->h,
        .format = c->fmt_out,
        .renderable = true,
        .sampleable = true,
        // No host flags on the exportable image: RADV cannot satisfy
        // export+host access for a DRM-modifier image (see struct slot).
        .blit_src = true,
        .export_handle = PL_HANDLE_DMA_BUF,
        .debug_tag = "dovi_vk out"));
    if (!s->tex) {
        MP_WARN(f, "dovi_vk: cannot create an exportable %dx%d image\n", c->w, c->h);
        return false;
    }

    const struct pl_shared_mem *sm = &s->tex->shared_mem;
    if (sm->handle.fd < 0 || !sm->stride_w) {
        MP_WARN(f, "dovi_vk: exported image has no usable dmabuf "
                   "(fd=%d pitch=%zu)\n", sm->handle.fd, sm->stride_w);
        pl_tex_destroy(c->gpu, &s->tex);
        return false;
    }
    // `sm->offset` can be non-zero: libplacebo suballocates out of its own
    // dmabuf (measured on Intel ANV: offset 8355840 for 1080p). The descriptor
    // reports the whole object plus the plane offset, which is what an importer
    // expects.
    s->fd = sm->handle.fd;
    s->size = sm->size;
    s->offset = sm->offset;
    s->pitch = sm->stride_w;
    s->modifier = sm->drm_format_mod;

    uint32_t fourcc = c->fmt_out->fourcc ? c->fmt_out->fourcc : DRM_FMT_ABGR2101010;
    s->desc = (AVDRMFrameDescriptor){
        .nb_layers = 1,
        .layers = {{
            .format = fourcc,
            .nb_planes = 1,
            .planes = {{ .object_index = 0,
                         .offset = (ptrdiff_t)s->offset,
                         .pitch = (uint32_t)s->pitch }},
        }},
        .nb_objects = 1,
        .objects = {{ .fd = s->fd, .size = s->size,
                      .format_modifier = s->modifier }},
    };
    // Timeline semaphore: it may be signalled many times with increasing
    // values, and nobody has to wait on it (we finish the queue instead).
    s->sem = pl_vulkan_sem_create(c->gpu, pl_vulkan_sem_params(
        .type = VK_SEMAPHORE_TYPE_TIMELINE,
        .initial_value = 0,
        .debug_tag = "dovi_vk export"));
    if (!s->sem) {
        MP_WARN(f, "dovi_vk: cannot create the export semaphore\n");
        pl_tex_destroy(c->gpu, &s->tex);
        return false;
    }
    s->sem_value = 0;
    s->held = false;
    atomic_init(&s->busy, false);
    return true;
}

struct slot *vku_slot_get(struct mp_filter *f, struct vk_ctx *c)
{
    for (int i = 0; i < c->num_slots; i++) {
        struct slot *s = &c->slots[i];
        if (atomic_load_explicit(&s->busy, memory_order_acquire))
            continue;
        if (s->held) {
            // Take the image back. Its contents are irrelevant: the whole
            // frame is rewritten by the next render.
            pl_vulkan_release_ex(c->gpu, pl_vulkan_release_params(
                .tex = s->tex,
                .layout = VK_IMAGE_LAYOUT_UNDEFINED,
                .qf = VK_QUEUE_FAMILY_IGNORED));
            s->held = false;
        }
        return s;
    }
    if (c->num_slots < OUT_SLOTS) {
        struct slot *s = &c->slots[c->num_slots];
        if (!create_slot(f, c, s))
            return NULL;
        c->num_slots++;
        return s;
    }
    MP_WARN(f, "dovi_vk: all %d output images are still in use\n", OUT_SLOTS);
    return NULL;
}

struct vk_ctx *vku_ctx_create(struct mp_filter *f, const char *name,
                              const char *vk_uuid, int w, int h)
{
    struct vk_ctx *c = talloc_zero(NULL, struct vk_ctx);
    if (!c)
        return NULL;
    atomic_init(&c->refs, 1);
    c->name = name;
    c->log = f->log;

    enum pl_log_level plevel = getenv("VSR_DOVI_VK_DEBUG") ? PL_LOG_TRACE
                                                          : PL_LOG_INFO;
    c->plog = pl_log_create(PL_API_VER, pl_log_params(
        .log_cb = pl_log_cb, .log_priv = c, .log_level = plevel));
    if (!c->plog) {
        talloc_free(c);
        return NULL;
    }

    struct pl_vulkan_params vp = pl_vulkan_default_params;
    vp.queue_count = 1;
    unsigned char uuid[16];
    if (vk_uuid && parse_uuid16(vk_uuid, uuid))
        memcpy(vp.device_uuid, uuid, sizeof(uuid));

    c->vk = pl_vulkan_create(c->plog, &vp);
    if (!c->vk && vk_uuid && parse_uuid16(vk_uuid, uuid)) {
        MP_WARN(f, "dovi_vk: no Vulkan device with UUID %s, falling back to "
                   "libplacebo's default pick\n", vk_uuid);
        vp = pl_vulkan_default_params;
        vp.queue_count = 1;
        memset(vp.device_uuid, 0, sizeof(vp.device_uuid));
        c->vk = pl_vulkan_create(c->plog, &vp);
    }
    if (!c->vk) {
        MP_WARN(f, "dovi_vk: cannot create a Vulkan device\n");
        vku_ctx_release(c);
        return NULL;
    }
    c->gpu = c->vk->gpu;
    c->vkf_ok = vkup_load_fns(c);

    if (!(c->gpu->export_caps.tex & PL_HANDLE_DMA_BUF) ||
        !(c->gpu->import_caps.tex & PL_HANDLE_DMA_BUF)) {
        MP_WARN(f, "dovi_vk: this Vulkan driver cannot share images as "
                   "DMA-BUFs (export 0x%llx, import 0x%llx)\n",
                (unsigned long long)c->gpu->export_caps.tex,
                (unsigned long long)c->gpu->import_caps.tex);
        vku_ctx_release(c);
        return NULL;
    }

    c->fmt_out = pl_find_named_fmt(c->gpu, "rgb10a2");
    c->fmt_r8 = pl_find_named_fmt(c->gpu, "r8");
    c->fmt_rg8 = pl_find_named_fmt(c->gpu, "rg8");
    c->fmt_r16 = pl_find_named_fmt(c->gpu, "r16");
    c->fmt_rg16 = pl_find_named_fmt(c->gpu, "rg16");
    // Plane-compatible formats for importing P010/P210 dmabufs.
    c->fmt_rx10 = pl_find_named_fmt(c->gpu, "rx10");
    c->fmt_rxgx10 = pl_find_named_fmt(c->gpu, "rxgx10");
    if (!c->fmt_out || !c->fmt_r8 || !c->fmt_rg8 || !c->fmt_r16 || !c->fmt_rg16) {
        MP_WARN(f, "dovi_vk: required texture formats are missing\n");
        vku_ctx_release(c);
        return NULL;
    }
    if (!(c->fmt_out->caps & PL_FMT_CAP_RENDERABLE)) {
        MP_WARN(f, "dovi_vk: rgb10a2 is not renderable\n");
        vku_ctx_release(c);
        return NULL;
    }

    // Fallback probe: can an exported plane image also be host-writable?
    // Intel/NVIDIA allow it; RADV fails pl_tex_create when host flags are
    // added (libplacebo adds VK_IMAGE_USAGE_HOST_TRANSFER_BIT because Mesa
    // 26.2+ exposes VK_EXT_host_image_copy on RADV, and RADV clears the
    // HOST_IMAGE_TRANSFER feature for DRM modifiers). The LINEAR host-visible
    // path above is tried first; this probe only decides the fallback.
    {
        pl_tex probe = pl_tex_create(c->gpu, pl_tex_params(
            .w = 64, .h = 64, .format = c->fmt_r8,
            .sampleable = true,
            .host_writable = true,
            .export_handle = PL_HANDLE_DMA_BUF,
            .debug_tag = "vkup host-export probe"));
        c->yuv_direct = probe != NULL;
        if (probe)
            pl_tex_destroy(c->gpu, &probe);
    }

    c->rr = pl_renderer_create(c->plog, c->gpu);
    if (!c->rr) {
        MP_WARN(f, "dovi_vk: cannot create a libplacebo renderer\n");
        vku_ctx_release(c);
        return NULL;
    }

    c->w = w;
    c->h = h;
    ensure_frames_ref(c, w, h);
    if (!create_slot(f, c, &c->slots[0])) {
        vku_ctx_release(c);
        return NULL;
    }
    c->num_slots = 1;

    MP_VERBOSE(f, "dovi_vk: %dx%d, DMA-BUF export/import\n", w, h);
    return c;
}

// ── Input mapping ──────────────────────────────────────────────────────────

void vku_src_frame_unmap(struct vk_ctx *c, struct src_frame *sf)
{
    for (int i = 0; i < sf->num_imported; i++) {
        if (sf->imported[i])
            pl_tex_destroy(c->gpu, &sf->imported[i]);
    }
    sf->num_imported = 0;
    av_frame_free(&sf->drm);
    talloc_free(sf->sw);
    sf->sw = NULL;
}

static bool layout_supported(struct mp_image *mpi)
{
    if (mpi->imgfmt == IMGFMT_NV12 || mpi->imgfmt == IMGFMT_P010 ||
        mpi->imgfmt == IMGFMT_420P)
        return true;
    return imgfmt2pixfmt(mpi->imgfmt) == AV_PIX_FMT_YUV420P10LE;
}

// Texture format for one plane. `msb_aligned` selects the plane-compatible
// formats used for dmabuf imports (P010 samples as 10-bit codes directly);
// otherwise plain unorm formats are used and mpv's `repr.bits` does the
// scaling (it knows whether the 10 bits sit in the low or high half).
static pl_fmt plane_fmt(struct vk_ctx *c, bool msb_aligned, int storage_bits,
                        int comps)
{
    if (msb_aligned)
        return comps == 2 ? c->fmt_rxgx10 : c->fmt_rx10;
    if (storage_bits > 8)
        return comps == 2 ? c->fmt_rg16 : c->fmt_r16;
    return comps == 2 ? c->fmt_rg8 : c->fmt_r8;
}

// Texture formats only have 8- and 16-bit unorm containers, and the code
// values inside them can be narrower (10-bit in 16-bit words) and either left-
// or right-aligned. `repr.bits` tells libplacebo how to scale them, so it has
// to describe the container we actually upload into:
//   P010/P210 (MSB-aligned)  codes 0..1023 shifted left by 6  -> {16,10,6}
//   planar 10-bit            codes 0..1023 right-aligned      -> {16,10,0}
//   8-bit                    sampler already gives code/255   -> {0}
// The alignment has to be derived from the pixel format, not from whatever
// `mpi->params.repr.bits` happens to say: after a swscale conversion (e.g.
// p016 -> p010) the params still describe the *source*, and trusting them made
// the picture 64x too bright (uniform magenta on screen).
static struct pl_bit_encoding bits_for_imgfmt(struct mp_image *mpi)
{
    enum AVPixelFormat pf = imgfmt2pixfmt(mpi->imgfmt);
    if (mpi->imgfmt == IMGFMT_NV12 || mpi->imgfmt == IMGFMT_420P)
        return (struct pl_bit_encoding){0};
    if (mpi->imgfmt == IMGFMT_P010 || pf == AV_PIX_FMT_P010 ||
        pf == AV_PIX_FMT_P210 || pf == AV_PIX_FMT_NV16)
        return (struct pl_bit_encoding){ .sample_depth = 16, .color_depth = 10,
                                        .bit_shift = 6 };
    if (pf == AV_PIX_FMT_YUV420P10LE || pf == AV_PIX_FMT_YUV444P10LE ||
        pf == AV_PIX_FMT_YUV422P10LE)
        return (struct pl_bit_encoding){ .sample_depth = 16, .color_depth = 10,
                                        .bit_shift = 0 };
    return mpi->params.repr.bits;
}

static bool upload_plane(struct mp_filter *f, struct vk_ctx *c, int idx,
                         pl_fmt fmt, int w, int h, const uint8_t *ptr, int stride)
{
    struct stage_tex *st = &c->stage[idx];
    if (st->tex && (st->fmt != fmt || st->w != w || st->h != h))
        pl_tex_destroy(c->gpu, &st->tex);
    if (!st->tex) {
        st->tex = pl_tex_create(c->gpu, pl_tex_params(
            .w = w,
            .h = h,
            .format = fmt,
            .sampleable = true,
            .host_writable = true,
            // Needed to blit the uploaded plane into an exportable image.
            .blit_src = !!(fmt->caps & PL_FMT_CAP_BLITTABLE),
            .debug_tag = "dovi_vk stage"));
        if (!st->tex) {
            MP_WARN(f, "dovi_vk: cannot create a %dx%d staging texture (%s)\n",
                    w, h, fmt->name);
            st->fmt = NULL;
            return false;
        }
        st->fmt = fmt;
        st->w = w;
        st->h = h;
    }
    if (!pl_tex_upload(c->gpu, pl_tex_transfer_params(
            .tex = st->tex,
            .ptr = (void *)ptr,
            .row_pitch = (size_t)stride,
            .rc = {0, 0, 0, w, h, 1}))) {
        MP_WARN(f, "dovi_vk: texture upload failed\n");
        return false;
    }
    return true;
}

static void set_plane(struct pl_frame *pf, int n, pl_tex tex, int comps, int num_planes)
{
    struct pl_plane *pl = &pf->planes[n];
    pl->texture = tex;
    pl->components = comps;
    pl->component_mapping[0] = n == 0 ? 0 : (comps == 2 ? 1 : n);
    if (comps == 2)
        pl->component_mapping[1] = 2;
    (void)num_planes;
}

static bool map_sw(struct mp_filter *f, struct vk_ctx *c, struct mp_image *mpi,
                   struct src_frame *sf)
{
    // Storage depth of the container, not the code depth: yuv420p10 stores
    // 10-bit codes in 16-bit words.
    struct mp_imgfmt_desc desc = mp_imgfmt_get_desc(mpi->imgfmt);
    int storage_bits = desc.comps[0].size;
    sf->frame.repr.bits = bits_for_imgfmt(mpi);
    for (int n = 0; n < mpi->num_planes; n++) {
        int comps = n == 0 ? 1 : (mpi->num_planes == 2 ? 2 : 1);
        pl_fmt fmt = plane_fmt(c, false, storage_bits, comps);
        int pw = mp_image_plane_w(mpi, n);
        int ph = mp_image_plane_h(mpi, n);
        if (!fmt || pw <= 0 || ph <= 0 || mpi->stride[n] <= 0)
            return false;
        MP_DBG(f, "dovi_vk: plane %d %s %dx%d stride=%d fmt=%s comps=%d "
                   "bits=%d/%d/%d first=%u\n", n, mp_imgfmt_to_name(mpi->imgfmt), pw, ph,
                   mpi->stride[n], fmt->name, comps,
                   sf->frame.repr.bits.sample_depth,
                   sf->frame.repr.bits.color_depth,
                   sf->frame.repr.bits.bit_shift,
                   (unsigned)(storage_bits > 8 ? ((const uint16_t *)mpi->planes[n])[0]
                                               : mpi->planes[n][0]));
        if (!upload_plane(f, c, n, fmt, pw, ph, mpi->planes[n], mpi->stride[n]))
            return false;
        set_plane(&sf->frame, n, c->stage[n].tex, comps, mpi->num_planes);
    }
    sf->frame.num_planes = mpi->num_planes;
    return true;
}

// Maps a hardware frame (VAAPI etc.) to a DRM_PRIME AVFrame so its dmabufs can
// be imported. The DRM frames context has to be *derived* from the decoder's
// frames pool via av_hwframe_ctx_create_derived(): creating a plain
// AVHWFramesContext with format=DRM_PRIME on a VAAPI device fails with
// "The hardware pixel format 'drm_prime' is not supported by the device type
// 'VAAPI'" (measured on RADV/VAAPI).
static AVFrame *hw_map_to_drm(struct vk_ctx *c, AVFrame *avf)
{
    if (!avf->hw_frames_ctx)
        return NULL;
    AVBufferRef *dev = drm_device(c);
    if (!dev)
        return NULL;
    AVHWFramesContext *src_fc = (AVHWFramesContext *)avf->hw_frames_ctx->data;
    if (!c->derived || c->derived_src != src_fc) {
        av_buffer_unref(&c->derived);
        c->derived_src = NULL;
        if (av_hwframe_ctx_create_derived(&c->derived, AV_PIX_FMT_DRM_PRIME, dev,
                                          avf->hw_frames_ctx, 0) < 0) {
            c->derived = NULL;
            mp_verbose(c->log, "dovi_vk: cannot derive a DRM frames context\n");
            return NULL;
        }
        c->derived_src = src_fc;
    }
    AVFrame *map = av_frame_alloc();
    if (!map)
        return NULL;
    map->format = AV_PIX_FMT_DRM_PRIME;
    map->hw_frames_ctx = av_buffer_ref(c->derived);
    if (!map->hw_frames_ctx || av_hwframe_map(map, avf, AV_HWFRAME_MAP_READ) < 0) {
        av_frame_free(&map);
        return NULL;
    }
    return map;
}

// Imports the dmabufs of a DRM_PRIME AVFrame; `subfmt` is the mpv format of the
// mapped planes (P010, P210, NV12, NV16).
static bool map_drm(struct mp_filter *f, struct vk_ctx *c, AVFrame *drm,
                    enum mp_imgfmt subfmt, int w, int h, struct src_frame *sf)
{
    const AVDRMFrameDescriptor *d = (const AVDRMFrameDescriptor *)drm->data[0];
    if (!d || d->nb_layers < 1 || d->nb_objects < 1)
        return false;

    // 4:2:0 (NV12/P010) vs 4:2:2 (NV16/P210) differ only in the chroma
    // plane height; both share the "2 components in one plane" layout.
    enum AVPixelFormat pf = imgfmt2pixfmt(subfmt);
    const bool ten_bit  = pf == AV_PIX_FMT_P010 || pf == AV_PIX_FMT_P210;
    const bool half_h   = pf == AV_PIX_FMT_P010 || pf == AV_PIX_FMT_NV12;
    if (!ten_bit && pf != AV_PIX_FMT_NV12 && pf != AV_PIX_FMT_NV16) {
        MP_VERBOSE(f, "dovi_vk: cannot import %s\n", mp_imgfmt_to_name(subfmt));
        return false;
    }
    if (ten_bit && (!c->fmt_rx10 || !c->fmt_rxgx10)) {
        MP_VERBOSE(f, "dovi_vk: 10-bit import formats unavailable\n");
        return false;
    }

    int plane = 0;
    for (int l = 0; l < d->nb_layers && plane < MP_MAX_PLANES; l++) {
        const AVDRMLayerDescriptor *layer = &d->layers[l];
        for (int i = 0; i < layer->nb_planes && plane < MP_MAX_PLANES; i++, plane++) {
            const AVDRMPlaneDescriptor *pd = &layer->planes[i];
            const AVDRMObjectDescriptor *od = &d->objects[pd->object_index];
            int comps = plane == 0 ? 1 : 2;
            pl_fmt fmt = plane_fmt(c, ten_bit, ten_bit ? 16 : 8, comps);
            if (!fmt)
                return false;
            int pw = plane == 0 ? w : (w + 1) >> 1;
            int ph = plane == 0 ? h : (half_h ? (h + 1) >> 1 : h);
            pl_tex tex = pl_tex_create(c->gpu, pl_tex_params(
                .w = pw,
                .h = ph,
                .format = fmt,
                .sampleable = true,
                .import_handle = PL_HANDLE_DMA_BUF,
                .shared_mem = {
                    .handle = { .fd = od->fd },
                    .size = od->size,
                    .offset = (size_t)pd->offset,
                    .drm_format_mod = od->format_modifier,
                    .stride_w = pd->pitch,
                },
                .debug_tag = "dovi_vk import"));
            if (!tex) {
                MP_VERBOSE(f, "dovi_vk: dmabuf import failed (plane %d, "
                           "modifier 0x%llx)\n", plane,
                           (unsigned long long)od->format_modifier);
                return false;
            }
            sf->imported[sf->num_imported++] = tex;
            set_plane(&sf->frame, plane, tex, comps, 0);
        }
    }
    sf->frame.num_planes = plane;
    return plane > 0;
}

static void src_frame_reset(struct src_frame *sf, struct mp_image *mpi,
                            const struct pl_dovi_metadata *meta, bool dovi)
{
    sf->frame = (struct pl_frame){0};
    sf->frame.repr = mpi->params.repr;
    sf->frame.color = mpi->params.color;
    sf->frame.crop = (pl_rect2df){ 0, 0, mpi->w, mpi->h };
    if (dovi) {
        // The RPU is what makes libplacebo run pl_shader_dovi_reshape.
        sf->frame.repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
        sf->frame.repr.dovi = meta;
    }
}

bool vku_map_input(struct mp_filter *f, struct vk_ctx *c, struct mp_image *mpi,
                   struct src_frame *sf, bool dovi)
{
    const struct pl_dovi_metadata *meta = dovi ? dovi_from_image(mpi) : NULL;
    src_frame_reset(sf, mpi, meta, dovi);

    if (mpi->hwctx || mpi->imgfmt == IMGFMT_DRMPRIME || mpi->imgfmt == IMGFMT_VAAPI) {
        bool imported = false;
        AVFrame *avf = mp_image_to_av_frame(mpi);
        if (avf) {
            if (mpi->imgfmt == IMGFMT_DRMPRIME) {
                // Already a dmabuf: import the descriptor directly.
                imported = map_drm(f, c, avf, mpi->params.hw_subfmt,
                                   mpi->w, mpi->h, sf);
            } else {
                // vaapi & co: let FFmpeg export the surface as a dmabuf (it
                // syncs the surface first), then import the planes.
                sf->drm = hw_map_to_drm(c, avf);
                if (sf->drm)
                    imported = map_drm(f, c, sf->drm, mpi->params.hw_subfmt,
                                       mpi->w, mpi->h, sf);
            }
            av_frame_free(&avf);
        }
        if (imported) {
            // Imported planes are already 10-bit normalized by the sampler.
            sf->frame.repr.bits = (struct pl_bit_encoding){0};
            if (!c->path_logged) {
                c->path_logged = true;
                MP_INFO(f, "dovi_vk: importing %s frames as dmabufs (no copy)\n",
                           mp_imgfmt_to_name(mpi->imgfmt));
            }
        } else {
            vku_src_frame_unmap(c, sf);
            struct mp_image *sw = mp_image_hw_download(mpi, NULL);
            if (!sw) {
                MP_WARN(f, "dovi_vk: cannot download a %s frame\n",
                        mp_imgfmt_to_name(mpi->imgfmt));
                return false;
            }
            sf->sw = sw;
            src_frame_reset(sf, sw, meta, dovi);
            mpi = sw;
            if (!c->path_logged) {
                c->path_logged = true;
                MP_INFO(f, "dovi_vk: could not import the frame as a dmabuf, "
                           "downloaded it instead\n");
            }
        }
    }

    if (sf->num_imported == 0) {
        // Layouts we can upload 1:1: semi-planar (NV12/P010) and planar
        // 8/10-bit. Anything else goes through swscale to P010 first, like
        // vf_dovi does.
        if (!layout_supported(mpi)) {
            struct mp_image *p010 = mp_image_alloc(IMGFMT_P010, mpi->w, mpi->h);
            struct mp_sws_context *sws = mp_sws_alloc(f);
            if (p010) {
                mp_image_copy_attributes(p010, mpi);
                p010->params.repr.levels = mpi->params.repr.levels;
            }
            if (!p010 || !sws || mp_sws_scale(sws, p010, mpi) < 0) {
                MP_WARN(f, "dovi_vk: unsupported input format %s\n",
                        mp_imgfmt_to_name(mpi->imgfmt));
                talloc_free(p010);
                talloc_free(sws);
                vku_src_frame_unmap(c, sf);
                return false;
            }
            talloc_free(sws);
            talloc_free(sf->sw);
            sf->sw = p010;
            mpi = p010;
            src_frame_reset(sf, mpi, meta, dovi);
        }
        if (!map_sw(f, c, mpi, sf)) {
            vku_src_frame_unmap(c, sf);
            return false;
        }
    }

    // Chroma siting for the subsampled planes.
    float ox, oy;
    pl_chroma_location_offset(mpi->params.chroma_location, &ox, &oy);
    for (int n = 1; n < sf->frame.num_planes; n++) {
        sf->frame.planes[n].shift_x = ox;
        sf->frame.planes[n].shift_y = oy;
    }
    return true;
}

// ── Rendering ──────────────────────────────────────────────────────────────

bool vku_render(struct mp_filter *f, struct vk_ctx *c, struct src_frame *sf,
                struct slot *s, bool dovi)
{

    struct pl_frame target = {
        .num_planes = 1,
        .planes = {{ .texture = s->tex, .components = 3,
                     .component_mapping = {0, 1, 2} }},
        .repr = {
            .sys = PL_COLOR_SYSTEM_RGB,
            .levels = PL_COLOR_LEVELS_FULL,
            .alpha = PL_ALPHA_NONE,
        },
    };
    // libplacebo's Dolby Vision decode always produces PQ/BT.2020, so the
    // target is that as well and no tone mapping takes place.
    target.color = sf->frame.color;
    if (dovi) {
        target.color.primaries = PL_COLOR_PRIM_BT_2020;
        target.color.transfer = PL_COLOR_TRC_PQ;
    }
    target.crop = (pl_rect2df){ 0, 0, s->w, s->h };

    MP_DBG(f, "dovi_vk: src color prim=%d trc=%d lvl=%d hdr={%f %f %f %f} "
               "target prim=%d trc=%d\n",
               sf->frame.color.primaries, sf->frame.color.transfer,
               sf->frame.repr.levels,
               sf->frame.color.hdr.min_luma, sf->frame.color.hdr.max_luma,
               sf->frame.color.hdr.max_cll, sf->frame.color.hdr.max_fall,
               target.color.primaries, target.color.transfer);

    // This filter only decodes: the VO does the display mapping. libplacebo's
    // defaults would tone map here (dynamic peak detection compared the
    // content's peak with the target's and compressed ~9800 -> ~4100 nits,
    // which made the picture ~25% darker than the CUDA/CPU paths). Source and
    // target are the same colour space, so nothing needs mapping at all.
    static const struct pl_color_map_params decode_only = {
        .gamut_mapping         = NULL,
        .tone_mapping_function = NULL,
    };
    struct pl_render_params rp = pl_render_default_params;
    rp.dither_params = NULL;    // 10-bit output of 10-bit content: no noise
    rp.peak_detect_params = NULL;
    rp.color_map_params = &decode_only;

    if (!pl_render_image(c->rr, &sf->frame, &target, &rp)) {
        MP_WARN(f, "dovi_vk: pl_render_image failed\n");
        return false;
    }
    if (selftest_dir())
        selftest_dump(c, s);

    // Hand the image over to the VO's Vulkan device. Without the explicit
    // hold, the image stays in the render-pass layout that only our queue
    // knows about, and the other device reads garbage (measured: solid
    // magenta). `pl_gpu_finish` then guarantees the transition and the
    // semaphore signal have executed before mpv imports the dmabuf.
    if (!pl_vulkan_hold_ex(c->gpu, pl_vulkan_hold_params(
            .tex = s->tex,
            .layout = VK_IMAGE_LAYOUT_GENERAL,
            .qf = VK_QUEUE_FAMILY_IGNORED,
            .semaphore = { .sem = s->sem, .value = ++s->sem_value }))) {
        MP_WARN(f, "dovi_vk: cannot export the rendered image\n");
        return false;
    }
    s->held = true;
    pl_gpu_finish(c->gpu);
    return true;
}

// ── Accessors ──────────────────────────────────────────────────────────────

int vku_ctx_w(const struct vk_ctx *c)
{
    return c->w;
}

int vku_ctx_h(const struct vk_ctx *c)
{
    return c->h;
}

bool vku_selftest_enabled(void)
{
    return selftest_dir() != NULL;
}

// ── Exportable software upload (vf_vkup) ───────────────────────────────────
//
// vf_vkup has exactly one job: move a software-decoded frame onto the GPU
// without changing what the pixels mean. Everything below normalises to the
// two layouts the downstream consumers understand (NV12 for 8-bit, P010 for
// 10-bit — the same pair vf_hwup produces on the CUDA side), uploads each
// plane into its own exportable image, and describes the result as one DRM
// layer with one object per plane. Colour metadata and Dolby Vision side data
// are copied through untouched: interpreting them is the next node's business.

static void yuv_frame_release(void *opaque, uint8_t *data)
{
    struct yuv_slot *s = opaque;
    (void)data;
    atomic_store_explicit(&s->busy, false, memory_order_release);
    vku_ctx_release(s->ctx);
}

static void ensure_yuv_frames_ref(struct vk_ctx *c, int w, int h,
                                  enum AVPixelFormat sw)
{
    if (c->frames_yuv && c->frames_yuv_fmt == (int)sw)
        return;
    av_buffer_unref(&c->frames_yuv);
    AVBufferRef *dev = drm_device(c);
    if (!dev)
        return;
    AVBufferRef *ref = av_hwframe_ctx_alloc(dev);
    if (!ref)
        return;
    AVHWFramesContext *fc = (AVHWFramesContext *)ref->data;
    fc->format = AV_PIX_FMT_DRM_PRIME;
    fc->sw_format = sw;
    fc->width = w;
    fc->height = h;
    if (av_hwframe_ctx_init(ref) < 0) {
        mp_verbose(c->log, "%s: DRM frames ctx init failed for %s\n",
                   c->name ? c->name : "vkup", av_get_pix_fmt_name(sw));
        av_buffer_unref(&ref);
        return;
    }
    c->frames_yuv = ref;
    c->frames_yuv_fmt = (int)sw;
}

static bool create_yuv_slot(struct mp_filter *f, struct vk_ctx *c,
                            struct yuv_slot *s, int imgfmt, int w, int h)
{
    const bool ten = imgfmt == IMGFMT_P010;
    pl_fmt fy = ten ? c->fmt_r16 : c->fmt_r8;
    pl_fmt fc = ten ? c->fmt_rg16 : c->fmt_rg8;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;

    s->ctx = c;
    s->imgfmt = imgfmt;
    s->w = w;
    s->h = h;
    s->dump[0] = s->dump[1] = NULL;
    // DRM fourcc of the whole frame: 'NV12' / 'P010'.
    s->fourcc = ten ? 0x30313050u : 0x3231564eu;
    atomic_init(&s->busy, false);

    const int pw[2] = { w, cw };
    const int ph[2] = { h, ch };
    const pl_fmt pf[2] = { fy, fc };
    for (int i = 0; i < 2; i++) {
        s->tex[i] = NULL;
        s->fd[i] = -1;
        s->image[i] = VK_NULL_HANDLE;
        s->vkmem[i] = VK_NULL_HANDLE;
        s->map[i] = s->host[i] = NULL;
    }
    s->linear = false;
    s->sem = NULL;
    s->sem_value = 0;
    s->held = false;

    // Prefer the zero-copy export: exportable LINEAR-modifier images backed
    // by host-visible memory, written on the CPU. Probe once per device.
    if (!c->yuv_linear_probed) {
        c->yuv_linear_probed = true;
        c->yuv_linear = vkup_linear_probe(c);
        if (c->yuv_linear && !c->yuv_linear_logged) {
            c->yuv_linear_logged = true;
            mp_info(c->log, "%s: exporting DMA-BUFs through LINEAR "
                            "host-visible images (CPU writes them directly)\n",
                    c->name ? c->name : "vkup");
        }
    }
    if (c->yuv_linear) {
        bool ok = true;
        for (int i = 0; i < 2 && ok; i++) {
            struct vkup_linear l;
            if (!vkup_linear_create(c, pf[i], pw[i], ph[i], &l)) {
                ok = false;
                break;
            }
            s->image[i] = l.image;
            s->vkmem[i] = l.mem;
            s->map[i] = l.map;
            s->host[i] = (uint8_t *)l.map + l.offset;
            s->coherent[i] = l.coherent;
            s->fd[i] = l.fd;
            s->size[i] = l.size;
            s->offset[i] = l.offset;
            s->pitch[i] = l.pitch;
            s->modifier[i] = 0;
        }
        if (ok) {
            s->linear = true;
        } else {
            vkup_slot_linear_clear(c, s);
            MP_WARN(f, "vkup: LINEAR export failed, using the texture "
                        "upload path\n");
        }
    }
    if (!s->linear) {
        for (int i = 0; i < 2; i++) {
            s->tex[i] = pl_tex_create(c->gpu, pl_tex_params(
                .w = pw[i],
                .h = ph[i],
                .format = pf[i],
                .sampleable = true,
                // Direct upload only where the driver allows host access on an
                // exported image (Intel/NVIDIA when the LINEAR path is not
                // available). On RADV an exportable texture with host_writable
                // fails to create, so the frame goes through a staging texture
                // + blit instead (see vku_upload_export).
                .host_writable = c->yuv_direct,
                .blit_src = !!(pf[i]->caps & PL_FMT_CAP_BLITTABLE),
                .blit_dst = !!(pf[i]->caps & PL_FMT_CAP_BLITTABLE),
                .export_handle = PL_HANDLE_DMA_BUF,
                .debug_tag = "vkup plane"));
            if (!s->tex[i]) {
                MP_WARN(f, "vkup: cannot create an exportable %dx%d %s plane\n",
                        pw[i], ph[i], pf[i] ? pf[i]->name : "?");
                // This whole bit depth cannot be exported here (driver/format
                // combination). Stop trying: every frame hits the same wall.
                c->yuv_export_failed[ten] = true;
                for (int j = 0; j < i; j++)
                    pl_tex_destroy(c->gpu, &s->tex[j]);
                return false;
            }
            const struct pl_shared_mem *sm = &s->tex[i]->shared_mem;
            if (sm->handle.fd < 0 || !sm->stride_w) {
                MP_WARN(f, "vkup: plane %d has no usable dmabuf (fd=%d pitch=%zu)\n",
                        i, sm->handle.fd, sm->stride_w);
                for (int j = 0; j <= i; j++)
                    pl_tex_destroy(c->gpu, &s->tex[j]);
                return false;
            }
            s->fd[i] = sm->handle.fd;
            s->size[i] = sm->size;
            s->offset[i] = sm->offset;
            s->pitch[i] = sm->stride_w;
            s->modifier[i] = sm->drm_format_mod;
        }

        // Timeline semaphore: pl_vulkan_hold requires one, and it is what
        // marks the upload as complete for an external reader. Its values are
        // only informational here, because the hand-off below also finishes
        // the queue.
        s->sem = pl_vulkan_sem_create(c->gpu, pl_vulkan_sem_params(
            .type = VK_SEMAPHORE_TYPE_TIMELINE,
            .initial_value = 0,
            .debug_tag = "vkup export"));
        if (!s->sem) {
            MP_WARN(f, "vkup: cannot create the export semaphore\n");
            for (int i = 0; i < 2; i++)
                pl_tex_destroy(c->gpu, &s->tex[i]);
            return false;
        }
    }

    s->desc = (AVDRMFrameDescriptor){
        .nb_layers = 1,
        .layers = {{
            .format = s->fourcc,
            .nb_planes = 2,
            .planes = {
                { .object_index = 0, .offset = (ptrdiff_t)s->offset[0],
                  .pitch = (uint32_t)s->pitch[0] },
                { .object_index = 1, .offset = (ptrdiff_t)s->offset[1],
                  .pitch = (uint32_t)s->pitch[1] },
            },
        }},
        .nb_objects = 2,
        .objects = {
            { .fd = s->fd[0], .size = s->size[0],
              .format_modifier = s->modifier[0] },
            { .fd = s->fd[1], .size = s->size[1],
              .format_modifier = s->modifier[1] },
        },
    };
    return true;
}

static struct yuv_slot *yuv_slot_get(struct mp_filter *f, struct vk_ctx *c,
                                     int imgfmt, int w, int h)
{
    for (int i = 0; i < c->num_yslots; i++) {
        struct yuv_slot *s = &c->yslots[i];
        if (s->imgfmt == imgfmt && s->w == w && s->h == h &&
            !atomic_load_explicit(&s->busy, memory_order_acquire))
            return s;
    }
    if (c->num_yslots >= OUT_SLOTS) {
        MP_WARN(f, "vkup: all %d output slots are still in flight\n", OUT_SLOTS);
        return NULL;
    }
    struct yuv_slot *s = &c->yslots[c->num_yslots];
    if (!create_yuv_slot(f, c, s, imgfmt, w, h))
        return NULL;
    c->num_yslots++;
    return s;
}

// Normalise anything we cannot export 1:1 to NV12 (8-bit) or P010 (10-bit).
static struct mp_image *normalise_to_nv12_p010(struct mp_filter *f,
                                               struct mp_image *mpi)
{
    const int dst_fmt = mpi->fmt.bpp[0] > 8 ? IMGFMT_P010 : IMGFMT_NV12;
    struct mp_image *dst = mp_image_alloc(dst_fmt, mpi->w, mpi->h);
    struct mp_sws_context *sws = mp_sws_alloc(f);
    if (!dst || !sws) {
        talloc_free(dst);
        talloc_free(sws);
        return NULL;
    }
    mp_image_copy_attributes(dst, mpi);
    dst->params.repr.levels = mpi->params.repr.levels;
    if (mp_sws_scale(sws, dst, mpi) < 0) {
        talloc_free(dst);
        talloc_free(sws);
        return NULL;
    }
    talloc_free(sws);
    return dst;
}

// Diagnostic (VSR_VKUP_DUMP=<dir>): per plane, dump the source bytes, the
// bytes read back through libplacebo, and the bytes an importer sees through
// the descriptor's (fd, offset, pitch). Comparing the three says whether the
// upload or the descriptor is wrong.
static void vkup_dump_plane(struct vk_ctx *c, struct yuv_slot *s, int plane,
                            struct mp_image *mpi)
{
    const char *dir = getenv("VSR_VKUP_DUMP");
    if (!dir || !dir[0])
        return;
    const int n = c->frame_num++;
    const int pw = mp_image_plane_w(mpi, plane);
    const int ph = mp_image_plane_h(mpi, plane);
    const size_t bpp = mpi->imgfmt == IMGFMT_P010 ? (plane == 0 ? 2 : 4)
                                                  : (plane == 0 ? 1 : 2);
    const size_t row = (size_t)s->pitch[plane];
    char path[512];
    FILE *fp;

    snprintf(path, sizeof(path), "%s/n%04d_p%d_src.raw", dir, n, plane);
    if ((fp = fopen(path, "wb"))) {
        for (int y = 0; y < ph; y++)
            fwrite(mpi->planes[plane] + (size_t)y * mpi->stride[plane], 1,
                   (size_t)pw * bpp, fp);
        fclose(fp);
    }

    if (s->linear) {
        // Zero-copy planes are already in host memory: dump them directly.
        snprintf(path, sizeof(path), "%s/n%04d_p%d_tex.raw", dir, n, plane);
        if ((fp = fopen(path, "wb"))) {
            fwrite(s->host[plane], 1, row * ph, fp);
            fclose(fp);
        }
    } else {
        uint8_t *buf = malloc(row * ph);
        if (!s->dump[plane]) {
            s->dump[plane] = pl_tex_create(c->gpu, pl_tex_params(
                .w = pw,
                .h = ph,
                .format = s->tex[plane]->params.format,
                .host_readable = true,
                .blit_dst = true,
                .debug_tag = "vkup dump"));
        }
        if (buf && s->dump[plane]) {
            pl_tex_blit(c->gpu, pl_tex_blit_params(
                .src = s->tex[plane],
                .dst = s->dump[plane],
                .src_rc = { 0, 0, 0, pw, ph, 1 },
                .dst_rc = { 0, 0, 0, pw, ph, 1 }));
            pl_gpu_finish(c->gpu);
        }
        if (buf && s->dump[plane] && pl_tex_download(c->gpu, pl_tex_transfer_params(
                .tex = s->dump[plane], .ptr = buf, .row_pitch = row,
                .rc = {0, 0, 0, pw, ph, 1}))) {
            snprintf(path, sizeof(path), "%s/n%04d_p%d_tex.raw", dir, n, plane);
            if ((fp = fopen(path, "wb"))) {
                fwrite(buf, 1, row * ph, fp);
                fclose(fp);
            }
        }
        free(buf);
    }

    snprintf(path, sizeof(path), "%s/n%04d_p%d_desc.raw", dir, n, plane);
    if ((fp = fopen(path, "wb"))) {
        void *map = mmap(NULL, s->size[plane], PROT_READ, MAP_SHARED,
                         s->fd[plane], 0);
        if (map != MAP_FAILED) {
            fwrite((const uint8_t *)map + s->offset[plane], 1, row * ph, fp);
            munmap(map, s->size[plane]);
        }
        fclose(fp);
    }

    snprintf(path, sizeof(path), "%s/n%04d_p%d_info.txt", dir, n, plane);
    if ((fp = fopen(path, "w"))) {
        fprintf(fp, "plane=%d w=%d h=%d pitch=%zu fd=%d size=%zu offset=%zu "
                    "modifier=0x%llx src_stride=%d\n",
                plane, pw, ph, s->pitch[plane], s->fd[plane], s->size[plane],
                s->offset[plane], (unsigned long long)s->modifier[plane],
                mpi->stride[plane]);
        fclose(fp);
    }
}

struct mp_image *vku_upload_export(struct mp_filter *f, struct vk_ctx *c,
                                   struct mp_image *mpi)
{
    struct mp_image *own = NULL;
    if (mpi->imgfmt != IMGFMT_NV12 && mpi->imgfmt != IMGFMT_P010) {
        own = normalise_to_nv12_p010(f, mpi);
        if (!own) {
            MP_WARN(f, "vkup: cannot convert %s to NV12/P010\n",
                    mp_imgfmt_to_name(mpi->imgfmt));
            return NULL;
        }
        mpi = own;
    }

    // This bit depth already failed to export once: hand the software frame
    // downstream unchanged (that is the "upload branch" there).
    if (c->yuv_export_failed[mpi->imgfmt == IMGFMT_P010]) {
        if (!c->yuv_fallback_logged) {
            c->yuv_fallback_logged = true;
            MP_INFO(f, "vkup: this device cannot export %s DMA-BUFs, "
                       "frames stay in system memory\n",
                    mp_imgfmt_to_name(mpi->imgfmt));
        }
        talloc_free(own);
        return NULL;
    }

    struct yuv_slot *s = yuv_slot_get(f, c, mpi->imgfmt, mpi->w, mpi->h);
    if (!s) {
        talloc_free(own);
        return NULL;
    }

    if (!s->linear && s->held) {
        // Take the images back from the external reader. Their contents are
        // irrelevant (both planes are rewritten below), so the layout is
        // discarded instead of being preserved.
        for (int i = 0; i < 2; i++) {
            pl_vulkan_release_ex(c->gpu, pl_vulkan_release_params(
                .tex = s->tex[i],
                .layout = VK_IMAGE_LAYOUT_UNDEFINED,
                .qf = VK_QUEUE_FAMILY_IGNORED));
        }
        s->held = false;
    }

    for (int i = 0; i < 2; i++) {
        const int pw = mp_image_plane_w(mpi, i), ph = mp_image_plane_h(mpi, i);
        const bool ten = mpi->imgfmt == IMGFMT_P010;
        pl_fmt fmt = plane_fmt(c, false, ten ? 16 : 8, i == 0 ? 1 : 2);
        if (s->linear) {
            // Zero-copy: the plane lives in host-visible memory, so the
            // frame is copied straight into the exported dmabuf.
            const size_t bpp = i == 0 ? (ten ? 2 : 1) : (ten ? 4 : 2);
            const size_t row = (size_t)pw * bpp;
            if ((size_t)mpi->stride[i] < row) {
                MP_WARN(f, "vkup: plane %d stride %d is too small for %zu bytes\n",
                        i, mpi->stride[i], row);
                talloc_free(own);
                return NULL;
            }
            for (int y = 0; y < ph; y++)
                memcpy(s->host[i] + (size_t)y * s->pitch[i],
                       mpi->planes[i] + (size_t)y * mpi->stride[i], row);
            if (!s->coherent[i]) {
                VkMappedMemoryRange mr = {
                    .sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
                    .memory = s->vkmem[i],
                    .offset = 0,
                    .size = VK_WHOLE_SIZE,
                };
                c->vkf.FlushMappedMemoryRanges(c->vk->device, 1, &mr);
            }
        } else if (c->yuv_direct) {
            if (!pl_tex_upload(c->gpu, pl_tex_transfer_params(
                    .tex = s->tex[i],
                    .ptr = mpi->planes[i],
                    .row_pitch = (size_t)mpi->stride[i],
                    .rc = { 0, 0, 0, pw, ph, 1 }))) {
                MP_WARN(f, "vkup: plane %d upload failed\n", i);
                talloc_free(own);
                return NULL;
            }
        } else {
            if (!fmt || !upload_plane(f, c, i, fmt, pw, ph, mpi->planes[i],
                                      mpi->stride[i])) {
                MP_WARN(f, "vkup: plane %d upload failed\n", i);
                talloc_free(own);
                return NULL;
            }
            // The exportable image has no host access (see create_yuv_slot):
            // copy the uploaded staging plane into it.
            pl_tex_blit(c->gpu, pl_tex_blit_params(
                .src = c->stage[i].tex,
                .dst = s->tex[i],
                .src_rc = { 0, 0, 0, pw, ph, 1 },
                .dst_rc = { 0, 0, 0, pw, ph, 1 }));
        }
    }
    for (int i = 0; i < 2; i++)
        vkup_dump_plane(c, s, i, mpi);

    if (!s->linear) {
        // Publish both images to whoever imports the dmabuf. Two things are
        // mandatory here and were both missing at first (the picture was noise):
        //
        //  - `pl_vulkan_hold`: libplacebo documents an exported texture's memory
        //    as undefined until the texture is exported; the hold is what runs
        //    the layout transition into a layout a foreign device may read.
        //  - `pl_gpu_finish`: a DRM_PRIME descriptor carries no fence, so mpv's
        //    drmprime mapper (the VO, or vf_dovi_vk importing these planes)
        //    reads the memory as soon as it gets the frame. The upload must
        //    therefore be complete before the frame leaves this filter.
        for (int i = 0; i < 2; i++) {
            if (!pl_vulkan_hold_ex(c->gpu, pl_vulkan_hold_params(
                    .tex = s->tex[i],
                    .layout = VK_IMAGE_LAYOUT_GENERAL,
                    .qf = VK_QUEUE_FAMILY_IGNORED,
                    .semaphore = { .sem = s->sem, .value = ++s->sem_value }))) {
                MP_WARN(f, "vkup: cannot export plane %d\n", i);
                talloc_free(own);
                return NULL;
            }
            s->held = true;
        }
        pl_gpu_finish(c->gpu);
    }

    ensure_yuv_frames_ref(c, mpi->w, mpi->h, imgfmt2pixfmt(mpi->imgfmt));

    struct mp_image *out = talloc_zero(NULL, struct mp_image);
    if (!out) {
        talloc_free(own);
        return NULL;
    }
    talloc_set_destructor(out, image_dtor);
    ctx_ref(s->ctx);
    atomic_store_explicit(&s->busy, true, memory_order_release);
    out->bufs[0] = av_buffer_create((uint8_t *)&s->desc, sizeof(s->desc),
                                    yuv_frame_release, s, 0);
    if (!out->bufs[0]) {
        atomic_store_explicit(&s->busy, false, memory_order_release);
        vku_ctx_release(s->ctx);
        talloc_free(out);
        talloc_free(own);
        return NULL;
    }
    mp_image_sethwfmt(out, IMGFMT_DRMPRIME, mpi->imgfmt);
    mp_image_set_size(out, mpi->w, mpi->h);
    out->planes[0] = (uint8_t *)&s->desc;
    out->hwctx = c->frames_yuv ? av_buffer_ref(c->frames_yuv) : NULL;
    mp_image_params_guess_csp(&out->params);
    out->params = mpi->params;
    out->params.imgfmt = IMGFMT_DRMPRIME;
    out->params.hw_subfmt = mpi->imgfmt;
    out->params.w = mpi->w;
    out->params.h = mpi->h;
    // Dolby Vision signalling must survive the upload: the next node decides
    // whether to apply the RPU.
    if (mpi->dovi)
        out->dovi = av_buffer_ref(mpi->dovi);
    out->pts = mpi->pts;
    out->dts = mpi->dts;
    out->nominal_fps = mpi->nominal_fps;
    talloc_free(own);
    return out;
}
