// vf_vkup.c — upload software-decoded frames onto the GPU (Vulkan backend)
//
// The Vulkan-side counterpart of vf_hwup: vf_hwup turns a software frame into a
// CUDA frame so the VFX chain can stay on the GPU; this filter turns a software
// frame into a GPU-resident dmabuf so the VO (or a later GPU filter) can sample
// it zero-copy.
//
// Scope is deliberately narrow — this filter only moves pixels:
//   - it does not decode, convert colour or reinterpret the signal;
//   - it does not know what Dolby Vision is, and does not decide anything about
//     it (that is vf_dovi_vk's job, downstream);
//   - the output keeps the input's colour metadata and its DV side data, so a
//     later node still sees exactly what the decoder produced.
//
// Layout: NV12 for 8-bit input, P010 for 10-bit input (the same pair vf_hwup
// produces), anything else normalised through swscale. Frames that already live
// on the GPU (vaapi / drmprime) are passed through untouched: there is nothing
// to upload.
//
// The exported planes are published as DMA-BUFs. Where the driver allows host
// access on an exportable image (Intel/NVIDIA) the upload goes straight into
// it; RADV refuses that for DRM-modifier images, so there the frame is
// uploaded into a staging texture and blitted into the exported one.

#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "video/img_format.h"
#include "video/mp_image.h"
#include "common/msg.h"
#include "options/m_option.h"

#include "vk_upload.h"

// ── Options ────────────────────────────────────────────────────────────────

struct vf_vkup_opts {
    // Vulkan physical device UUID (32 hex digits, '-' allowed) of the GPU the
    // VO renders on; the dmabuf must be allocated on the GPU that samples it.
    char *vk_uuid;
};

struct priv {
    struct vf_vkup_opts *opts;
    struct vk_ctx *ctx;
    bool failed;
    bool logged;
};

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
        MP_ERR(f, "vkup: non-video frame received\n");
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        return;
    }

    struct mp_image *mpi = frame.data;
    // Already on the GPU (hardware decoder, or a previous filter exported it):
    // there is nothing to upload, so stay out of the way.
    if (p->failed || mpi->hwctx || mpi->imgfmt == IMGFMT_DRMPRIME ||
        mpi->imgfmt == IMGFMT_VAAPI) {
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }

    if (!p->ctx || vku_ctx_w(p->ctx) != mpi->w || vku_ctx_h(p->ctx) != mpi->h) {
        if (p->ctx) {
            vku_ctx_release(p->ctx);
            p->ctx = NULL;
        }
        p->ctx = vku_ctx_create(f, "vkup",
                                p->opts ? p->opts->vk_uuid : NULL,
                                mpi->w, mpi->h);
        if (!p->ctx) {
            p->failed = true;
            MP_WARN(f, "vkup: disabled, frames are passed through\n");
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
    }

    struct mp_image *out = vku_upload_export(f, p->ctx, mpi);
    if (!out) {
        mp_pin_in_write(f->ppins[1], frame);   // keep the software frame
        return;
    }
    if (!p->logged) {
        p->logged = true;
        MP_INFO(f, "vkup: %dx%d %s -> exported %s dmabuf\n",
                mpi->w, mpi->h, mp_imgfmt_to_name(mpi->imgfmt),
                out->params.hw_subfmt == IMGFMT_P010 ? "P010" : "NV12");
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

static const struct mp_filter_info vf_vkup_filter = {
    .name      = "vkup",
    .priv_size = sizeof(struct priv),
    .process   = f_process,
    .destroy   = f_destroy,
};

static struct mp_filter *vf_vkup_create(struct mp_filter *parent, void *options)
{
    struct mp_filter *f = mp_filter_create(parent, &vf_vkup_filter);
    if (!f) {
        talloc_free(options);
        return NULL;
    }
    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");

    struct priv *p = f->priv;
    p->opts = talloc_steal(p, options);
    return f;
}

#undef OPT_BASE_STRUCT
#define OPT_BASE_STRUCT struct vf_vkup_opts

static const struct m_option vf_vkup_fields[] = {
    {"vk-uuid", OPT_STRING(vk_uuid)},
    {0}
};

const struct mp_user_filter_entry vf_vkup = {
    .desc = {
        .name        = "vkup",
        .description = "Upload software frames to GPU dmabufs (Vulkan)",
        .priv_size     = sizeof(OPT_BASE_STRUCT),
        .priv_defaults = &(const struct vf_vkup_opts){0},
        .options     = vf_vkup_fields,
    },
    .create = vf_vkup_create,
};
