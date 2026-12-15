// vk_upload.h — shared Vulkan "get the frame onto the GPU" machinery.
//
// Two filters use this:
//
//   vf_vkup      (src/mpv/video/filter/vf_vkup.c)
//       Software-decoded YUV in, GPU-resident dmabuf out, pixel format
//       preserved. The Vulkan-side counterpart of vf_hwup's CUDA upload: it
//       only moves pixels, it never touches colour or Dolby Vision.
//
//   vf_dovi_vk   (src/mpv/video/filter/vf_dovi_vk.c)
//       Dolby Vision reshape. Uses the same device/slot/export plumbing so the
//       two filters never grow two divergent copies of it.
//
// What lives here: the `pl_vulkan` device, the lazily grown slot pool of
// exportable output images, importing a decoded frame as per-plane textures
// (dmabuf import or upload), and turning a rendered slot back into an
// IMGFMT_DRMPRIME frame that mpv's drmprime hwdec can sample zero-copy.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <libavutil/frame.h>

#include <libplacebo/renderer.h>
#include <libplacebo/vulkan.h>

#include "filters/filter.h"
#include "video/mp_image.h"

// Opaque: defined in vk_upload.c.
struct vk_ctx;
struct slot;

// A decoded input frame mapped onto the Vulkan device: either imported (hw
// frames / dmabufs) or uploaded from system memory. Lifetime is bounded by one
// vku_map_input() .. vku_src_frame_unmap() pair.
struct src_frame {
    struct pl_frame frame;
    pl_tex imported[MP_MAX_PLANES];
    int num_imported;
    AVFrame *drm;
    struct mp_image *sw;
};

// Create the device and the first output slot. `name` is the log prefix (the
// filter name); `vk_uuid` is the hex UUID of the GPU the VO renders on, or NULL
// to let libplacebo pick. Returns NULL on failure (the caller passes frames
// through unchanged).
struct vk_ctx *vku_ctx_create(struct mp_filter *f, const char *name,
                              const char *vk_uuid, int w, int h);

void vku_ctx_release(struct vk_ctx *c);

int vku_ctx_w(const struct vk_ctx *c);
int vku_ctx_h(const struct vk_ctx *c);

// Borrow an output slot (an exportable image that no frame references any
// more). Returns NULL when all slots are still in flight.
struct slot *vku_slot_get(struct mp_filter *f, struct vk_ctx *c);

// Map `mpi` onto the device. With `dovi` set the frame keeps its Dolby Vision
// signalling (repr.sys = DOLBYVISION + the RPU), so a render through
// libplacebo performs the reshape; without it the frame is mapped as ordinary
// YUV and nothing but a conversion happens.
bool vku_map_input(struct mp_filter *f, struct vk_ctx *c, struct mp_image *mpi,
                   struct src_frame *sf, bool dovi);

void vku_src_frame_unmap(struct vk_ctx *c, struct src_frame *sf);

// Render `sf` into the slot's image and hand it over to the VO's device.
bool vku_render(struct mp_filter *f, struct vk_ctx *c, struct src_frame *sf,
                struct slot *s, bool dovi);

// Wrap the rendered slot as an IMGFMT_DRMPRIME frame. `dovi` marks the result
// as PQ/BT.2020 and clears the DV mapping (the reshape already happened).
struct mp_image *vku_wrap_output(struct slot *s, struct mp_image *src, bool dovi);

// Upload a software frame and hand it back as an IMGFMT_DRMPRIME frame whose
// dmabufs hold NV12 (8-bit input) or P010 (10-bit input). Pixel format, colour
// metadata and Dolby Vision side data are preserved; nothing is reinterpreted.
// Returns NULL on failure (the caller passes the original frame through).
struct mp_image *vku_upload_export(struct mp_filter *f, struct vk_ctx *c,
                                   struct mp_image *mpi);

// Whether the per-frame dump (VSR_DOVI_VK_SELFTEST) is enabled.
bool vku_selftest_enabled(void);
