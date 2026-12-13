// vf_dovi_vk.c — Dolby Vision → PQ/BT.2020 RGB on the GPU, zero copy into the VO
//
// Why this filter exists
// ----------------------
// Dolby Vision must be decoded where the first YUV→RGB conversion happens
// (see AGENTS.md §Dolby Vision). On NVIDIA that is the CUDA kernel in
// yuv_to_rgba.c, which runs inside the VFX chain and hands the VO a CUDA frame
// that interops with the Vulkan renderer for free. Everywhere else (AMD/Intel,
// no-rtx builds) the two other paths both waste memory bandwidth:
//
//   lavfi=[libplacebo=...]   upload the sw frame, render, DOWNLOAD the RGB
//                            frame to system memory; the VO uploads it again
//   vf_dovi (CPU)            download/read on the CPU and reshape there
//
// This filter performs the reshape on a `pl_vulkan` device that is explicitly
// the VO's GPU, and *exports* the result as a DMA-BUF that mpv's `drmprime`
// hwdec imports and samples directly, so nothing is downloaded and the VO does
// not upload again.
//
// Scope: this file is only the Dolby Vision reshape. Getting a decoded frame
// onto the GPU (dmabuf import, software upload, the slot pool, the export
// handshake) lives in vk_upload.c and is shared with vf_vkup, which is the
// Vulkan-side counterpart of vf_hwup's upload.
//
// The output is 10-bit RGB (DRM_FORMAT_ABGR2101010 == IMGFMT_X2BGR10), i.e.
// the same pixel format the lavfi path produces, so the VO does not subsample
// chroma again.
//
// Fallbacks: if the Vulkan device, the export handle or a frame's import
// fails, the frame is passed through unchanged and one WARN is logged; the
// client falls back to the lavfi chain for the next file and vf_dovi stays the
// last resort. VSR_DOVI_VK=0 disables this filter entirely.

#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "video/mp_image.h"
#include "common/msg.h"
#include "options/m_option.h"

#include "dovi_meta.h"
#include "vk_upload.h"

// ── Options ────────────────────────────────────────────────────────────────

struct vf_dovi_vk_opts {
    // Vulkan physical device UUID (32 hex digits, '-' allowed) of the GPU the
    // VO renders on: the dmabuf has to be allocated on the GPU that samples
    // it. The client passes the UUID it gave Qt/libmpv.
    char *vk_uuid;
    // Dolby Vision profile of the file (0 = unknown). Informational only: the
    // RPU is applied to every DV frame, so this no longer selects a path.
    int profile;
};

struct priv {
    struct vf_dovi_vk_opts *opts;
    struct vk_ctx *ctx;
    bool failed;
    bool logged;
};

// The RPU is always applied. This is what the reference implementation does:
// libplacebo runs `pl_shader_dovi_reshape` for every frame whose
// `repr.sys == PL_COLOR_SYSTEM_DOLBYVISION` (see shaders/colorspace.c), and
// ffmpeg's libplacebo filter documents that "Dolby Vision will always output
// BT.2020+PQ, overriding the usual input frame metadata".
//
// Do not try to skip the reshape based on the base layer: mpv reports every
// DV frame as `dolbyvision/bt.2020/pq` regardless of the bitstream VUI
// (measured: profile 5 with `unknown`, 8.1 with smpte2084, 8.4 with
// arib-std-b67 all arrive as PQ), so the frame itself cannot distinguish
// 8.1 from 8.2/8.4. `dv_bl_signal_compatibility_id` in the container is the
// only field that could, and mpv does not expose it (demux_lavf keeps only
// dv_profile/dv_level). An unconditional reshape is also correct for 8.1:
// its RPU carries the identity mapping, so skipping it only loses the DV
// presentation, not accuracy.

// ── Filter ─────────────────────────────────────────────────────────────────

static void f_process(struct mp_filter *f)
{
    struct priv *p = f->priv;

    if (!mp_pin_can_transfer_data(f->ppins[1], f->ppins[0]))
        return;

    struct mp_frame frame = mp_pin_out_read(f->ppins[0]);
    if (mp_frame_is_signaling(frame)) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (frame.type != MP_FRAME_VIDEO) {
        MP_ERR(f, "dovi_vk: non-video frame received\n");
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        return;
    }

    struct mp_image *mpi = frame.data;
    if (p->failed || !dovi_from_image(mpi)) {
        mp_pin_in_write(f->ppins[1], frame);   // not Dolby Vision: pass through
        return;
    }
    // Geometry changes need a new pool; the device stays.
    if (!p->ctx || vku_ctx_w(p->ctx) != mpi->w || vku_ctx_h(p->ctx) != mpi->h) {
        if (p->ctx) {
            vku_ctx_release(p->ctx);
            p->ctx = NULL;
        }
        p->ctx = vku_ctx_create(f, "dovi_vk",
                                p->opts ? p->opts->vk_uuid : NULL,
                                mpi->w, mpi->h);
        if (!p->ctx) {
            p->failed = true;
            MP_WARN(f, "dovi_vk: disabled, frames are passed through\n");
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
    }

    struct slot *s = vku_slot_get(f, p->ctx);
    if (!s) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }

    struct src_frame sf = {0};
    if (!vku_map_input(f, p->ctx, mpi, &sf, true)) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    bool ok = vku_render(f, p->ctx, &sf, s, true);
    vku_src_frame_unmap(p->ctx, &sf);
    if (!ok) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    struct mp_image *out = vku_wrap_output(s, mpi, true);
    if (!out) {
        MP_WARN(f, "dovi_vk: cannot wrap the output frame\n");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (!p->logged) {
        p->logged = true;
        MP_INFO(f, "dovi_vk: profile %d: %dx%d %s -> PQ/BT.2020 RGB10 dmabuf "
                   "(no copies)\n",
                p->opts ? p->opts->profile : 0, mpi->w, mpi->h,
                mp_imgfmt_to_name(mpi->imgfmt));
    }
    mp_frame_unref(&frame);
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, out));
}

static void f_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    if (p->ctx) {
        vku_ctx_release(p->ctx);
        p->ctx = NULL;
    }
}

static const struct mp_filter_info vf_dovi_vk_filter = {
    .name      = "dovi_vk",
    .priv_size = sizeof(struct priv),
    .process   = f_process,
    .destroy   = f_destroy,
};

static struct mp_filter *vf_dovi_vk_create(struct mp_filter *parent, void *options)
{
    struct mp_filter *f = mp_filter_create(parent, &vf_dovi_vk_filter);
    if (!f) {
        talloc_free(options);
        return NULL;
    }
    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");

    struct priv *p = f->priv;
    p->opts = talloc_steal(p, options);
    const char *env = getenv("VSR_DOVI_VK");
    if (env && env[0] == '0')
        p->failed = true;
    return f;
}

#undef OPT_BASE_STRUCT
#define OPT_BASE_STRUCT struct vf_dovi_vk_opts

static const struct m_option vf_dovi_vk_fields[] = {
    {"vk-uuid", OPT_STRING(vk_uuid)},
    {"profile", OPT_INT(profile)},
    {0}
};

const struct mp_user_filter_entry vf_dovi_vk = {
    .desc = {
        .name        = "dovi_vk",
        .description = "Dolby Vision to PQ/BT.2020 on the GPU (DMA-BUF output)",
        .priv_size     = sizeof(OPT_BASE_STRUCT),
        .priv_defaults = &(const struct vf_dovi_vk_opts){0},
        .options     = vf_dovi_vk_fields,
    },
    .create = vf_dovi_vk_create,
};
