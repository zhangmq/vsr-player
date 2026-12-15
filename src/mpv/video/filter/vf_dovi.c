// vf_dovi.c — Dolby Vision → PQ/BT.2020 RGB, software path
//
// Used where the CUDA VFX chain is not available (AMD/Intel machines, no-rtx
// builds) and by the seek-preview worker (its libmpv instance renders with
// MPV_RENDER_API_TYPE_SW). The CUDA path does the same math inside
// yuv_to_rgba.c; both are ports of libplacebo's Dolby Vision decode
// (src/shaders/colorspace.c: pl_shader_dovi_reshape + the
// PL_COLOR_SYSTEM_DOLBYVISION branch), which exists only as a GPU shader.
//
// The filter is a no-op for every non-DV frame, so it can sit in a chain
// unconditionally. For DV it needs the frame in system memory: mpv's
// autoconvert downloads hardware frames when the chain cannot take them
// (verified: a sw-only user filter after `--hwdec=nvdec` receives yuv420p10),
// so hardware decoding is preserved; only the pixels make a round trip.
//
// Per-pixel work: the RPU's piecewise polynomial/MMR reshape (3 components),
// the YCC→RGB matrix with its offset, PQ EOTF, the LMS→RGB matrix, PQ inverse
// EOTF. The two transfer functions go through 4096-entry LUTs (they are the
// only expensive part); everything else is a handful of multiply-adds. Rows
// are split across CPU cores.

#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "video/img_format.h"
#include "video/mp_image.h"
#include "video/mp_image_pool.h"
#include "video/sws_utils.h"
#include "common/msg.h"
#include "video/fmt-conversion.h"

#include <libavutil/pixfmt.h>

#include <libplacebo/colorspace.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dovi_meta.h"

#define LUT_SIZE 4096

// Host-side copy of the RPU data (same fields the CUDA kernel takes).
struct dovi_comp {
    int num_pivots;
    float pivots[9];
    int method[8];
    float poly[8][3];
    int mmr_order[8];
    float mmr_const[8];
    float mmr[8][3][7];
};

struct dovi_cpu {
    float nonlinear[3][3];
    float coff[3];
    float lms2rgb[3][3];
    struct dovi_comp comp[3];
};

// Fixed BT.2020-referred HPE LMS -> RGB inverse, hard-coded in libplacebo's
// Dolby Vision decode branch.
static const float kLms2rgbFixed[3][3] = {
    { 3.064396767855625f,  -2.165961226711146f,    0.1015574148869036f  },
    { -0.65613130540261551f, 1.7855694129834121f, -0.12943951030147041f },
    { 0.017360633500538487f, -0.047244531564539943f, 1.0298894699757705f },
};

struct priv {
    float eotf_lut[LUT_SIZE];   // PQ code -> linear
    float inv_lut[LUT_SIZE];    // sqrt(linear) index -> PQ code
    bool luts_ready;
    int threads;
    bool logged;
};

static void build_luts(struct priv *p)
{
    if (p->luts_ready)
        return;
    for (int i = 0; i < LUT_SIZE; i++) {
        float x = (float)i / (LUT_SIZE - 1);
        // PQ EOTF (ST2084), normalized to 0..1
        float y = powf(fminf(fmaxf(x, 0.0f), 1.0f), 1.0f / 78.84375f);
        y = fmaxf(y - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * y);
        p->eotf_lut[i] = powf(y, 1.0f / 0.1593017578125f);
        // PQ inverse EOTF, indexed by sqrt(linear) so dark detail keeps
        // resolution (a linear index would lose it): entry i holds the PQ code
        // for linear = x*x.
        float lin = x * x;
        float t = powf(fmaxf(lin, 0.0f), 0.1593017578125f);
        t = (0.8359375f + 18.8515625f * t) / (1.0f + 18.6875f * t);
        p->inv_lut[i] = powf(t, 78.84375f);
    }
    p->luts_ready = true;
}

static inline float lut_eotf(const struct priv *p, float x)
{
    int i = (int)(fminf(fmaxf(x, 0.0f), 1.0f) * (LUT_SIZE - 1) + 0.5f);
    return p->eotf_lut[i];
}

static inline float lut_inv(const struct priv *p, float x)
{
    float t = sqrtf(fmaxf(x, 0.0f));
    int i = (int)(fminf(t, 1.0f) * (LUT_SIZE - 1) + 0.5f);
    return p->inv_lut[i];
}

static void build_dovi_cpu(struct dovi_cpu *d, const struct pl_dovi_metadata *m)
{
    memset(d, 0, sizeof(*d));
    const struct pl_matrix3x3 *nl = &m->nonlinear;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
            d->nonlinear[i][j] = nl->m[i][j];
    for (int i = 0; i < 3; i++) {
        float c = 0.0f;
        for (int j = 0; j < 3; j++)
            c -= nl->m[i][j] * m->nonlinear_offset[j];
        d->coff[i] = c;
    }
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float v = 0.0f;
            for (int k = 0; k < 3; k++)
                v += kLms2rgbFixed[i][k] * m->linear.m[k][j];
            d->lms2rgb[i][j] = v;
        }
    for (int c = 0; c < 3; c++) {
        const struct pl_reshape_data *s = &m->comp[c];
        struct dovi_comp *o = &d->comp[c];
        o->num_pivots = s->num_pivots;
        for (int i = 0; i < 9; i++)
            o->pivots[i] = s->pivots[i];
        for (int i = 0; i < 8; i++) {
            o->method[i] = s->method[i];
            o->mmr_order[i] = s->mmr_order[i];
            o->mmr_const[i] = s->mmr_constant[i];
            for (int k = 0; k < 3; k++)
                o->poly[i][k] = s->poly_coeffs[i][k];
            for (int j = 0; j < 3; j++)
                for (int k = 0; k < 7; k++)
                    o->mmr[i][j][k] = s->mmr_coeffs[i][j][k];
        }
    }
}

// One pixel. `y`, `u`, `v` are full-range code values normalized to 0..1 with
// chroma centred at 0.5 (the RPU matrix and its offset do the centring).
static inline void dovi_pixel(const struct priv *p, const struct dovi_cpu *d,
                              float y, float u, float v, float out[3])
{
    float s[3] = { y, u, v };
    float cs[3];
    for (int c = 0; c < 3; c++) {
        int np = d->comp[c].num_pivots;
        float lo = np ? d->comp[c].pivots[0] : 0.0f;
        float hi = np ? d->comp[c].pivots[np - 1] : 1.0f;
        cs[c] = fminf(fmaxf(s[c], lo), hi);
    }
    float o[3];
    for (int c = 0; c < 3; c++) {
        int np = d->comp[c].num_pivots;
        if (np < 2) {
            o[c] = fminf(fmaxf(cs[c], 0.0f), 1.0f);
            continue;
        }
        int seg = 0;
        for (int i = 1; i < np - 1; i++)
            if (cs[c] >= d->comp[c].pivots[i])
                seg = i;
        float r;
        if (d->comp[c].method[seg] == 0) {
            const float *pc = d->comp[c].poly[seg];
            r = (pc[2] * cs[c] + pc[1]) * cs[c] + pc[0];
        } else {
            const float *m0 = d->comp[c].mmr[seg][0];
            float sx = cs[0], sy = cs[1], sz = cs[2];
            // MMR basis order (Dolby spec / libplacebo):
            // (xy, xz, yz, xyz), not (xy, yz, xz).
            float X0 = sx * sy, X1 = sx * sz, X2 = sy * sz, X3 = sx * sy * sz;
            r = d->comp[c].mmr_const[seg];
            r += m0[0] * sx + m0[1] * sy + m0[2] * sz;
            r += m0[3] * X0 + m0[4] * X1 + m0[5] * X2 + m0[6] * X3;
            if (d->comp[c].mmr_order[seg] >= 2) {
                const float *m1 = d->comp[c].mmr[seg][1];
                float sx2 = sx * sx, sy2 = sy * sy, sz2 = sz * sz;
                float Y0 = X0 * X0, Y1 = X1 * X1, Y2 = X2 * X2, Y3 = X3 * X3;
                r += m1[0] * sx2 + m1[1] * sy2 + m1[2] * sz2;
                r += m1[3] * Y0 + m1[4] * Y1 + m1[5] * Y2 + m1[6] * Y3;
                if (d->comp[c].mmr_order[seg] >= 3) {
                    const float *m2 = d->comp[c].mmr[seg][2];
                    r += m2[0] * sx2 * sx + m2[1] * sy2 * sy + m2[2] * sz2 * sz;
                    r += m2[3] * Y0 * X0 + m2[4] * Y1 * X1
                       + m2[5] * Y2 * X2 + m2[6] * Y3 * X3;
                }
            }
        }
        o[c] = fminf(fmaxf(r, 0.0f), 1.0f);
    }

    float rgb[3], lin[3], lms[3];
    for (int i = 0; i < 3; i++)
        rgb[i] = d->nonlinear[i][0] * o[0] + d->nonlinear[i][1] * o[1]
               + d->nonlinear[i][2] * o[2] + d->coff[i];
    for (int i = 0; i < 3; i++)
        lin[i] = lut_eotf(p, rgb[i]);
    for (int i = 0; i < 3; i++)
        lms[i] = d->lms2rgb[i][0] * lin[0] + d->lms2rgb[i][1] * lin[1]
               + d->lms2rgb[i][2] * lin[2];
    for (int i = 0; i < 3; i++)
        out[i] = lut_inv(p, lms[i]);
}

struct row_job {
    struct priv *p;
    const struct dovi_cpu *d;
    const uint8_t *y_plane, *uv_plane;   // semi-planar (NV12/P010)
    const uint8_t *u_plane, *v_plane;    // planar (YUV420P10)
    int y_stride, uv_stride, u_stride, v_stride;
    uint8_t *out;
    int out_stride;
    int w, y0, y1;
    bool ten_bit;
    bool planar;
    float vmax;   // 65535 for P010 (MSB-aligned), 1023 for planar 10-bit, 255 for 8-bit
};

static void *reshape_rows(void *arg)
{
    struct row_job *j = arg;
    for (int y = j->y0; y < j->y1; y++) {
        const uint8_t *yrow = j->y_plane + (size_t)y * j->y_stride;
        const uint8_t *uvrow = j->uv_plane
            ? j->uv_plane + (size_t)(y / 2) * j->uv_stride : NULL;
        const uint8_t *urow = j->u_plane
            ? j->u_plane + (size_t)(y / 2) * j->u_stride : NULL;
        const uint8_t *vrow = j->v_plane
            ? j->v_plane + (size_t)(y / 2) * j->v_stride : NULL;
        uint32_t *orow = (uint32_t *)(j->out + (size_t)y * j->out_stride);
        for (int x = 0; x < j->w; x++) {
            float Y, U, V;
            if (j->ten_bit) {
                Y = ((const uint16_t *)yrow)[x] / j->vmax;
                if (j->planar) {
                    U = ((const uint16_t *)urow)[x / 2] / j->vmax;
                    V = ((const uint16_t *)vrow)[x / 2] / j->vmax;
                } else {
                    U = ((const uint16_t *)uvrow)[(x & ~1) + 0] / j->vmax;
                    V = ((const uint16_t *)uvrow)[(x & ~1) + 1] / j->vmax;
                }
            } else {
                Y = yrow[x] / j->vmax;
                U = uvrow[(x & ~1) + 0] / j->vmax;
                V = uvrow[(x & ~1) + 1] / j->vmax;
            }
            float rgb[3];
            dovi_pixel(j->p, j->d, Y, U, V, rgb);
            uint32_t r10 = (uint32_t)(rgb[0] * 1023.0f + 0.5f);
            uint32_t g10 = (uint32_t)(rgb[1] * 1023.0f + 0.5f);
            uint32_t b10 = (uint32_t)(rgb[2] * 1023.0f + 0.5f);
            orow[x] = r10 | (g10 << 10) | (b10 << 20) | (3u << 30);
        }
    }
    return NULL;
}

// Layouts the row loop understands: semi-planar NV12/P010 and planar 8/10-bit
// (FFmpeg's yuv420p10le arrives as a generic AVPIXFMT id, not an IMGFMT_*).
static bool is_supported_layout(const struct mp_image *mpi)
{
    if (mpi->imgfmt == IMGFMT_NV12 || mpi->imgfmt == IMGFMT_P010 ||
        mpi->imgfmt == IMGFMT_420P)
        return true;
    return imgfmt2pixfmt(mpi->imgfmt) == AV_PIX_FMT_YUV420P10LE;
}

// Convert the decoded frame into PQ/BT.2020 RGB10 in system memory.
static struct mp_image *reshape_frame(struct mp_filter *f, struct priv *p,
                                      struct mp_image *mpi,
                                      const struct pl_dovi_metadata *meta)
{
    struct mp_image *src = mpi;
    struct mp_image *dl = NULL;

    // Bring the frame into a layout we can read. mpv's autoconvert already
    // downloads hardware frames for a sw-only filter; this also covers direct
    // `--vf=dovi` use and the planar 10-bit format nvdec/vaapi downloads give.
    if (!is_supported_layout(mpi)) {
        if (mpi->imgfmt == IMGFMT_CUDA || mpi->hwctx) {
            dl = mp_image_hw_download(mpi, NULL);
            if (!dl) {
                MP_WARN(f, "dovi: hardware download failed\n");
                return NULL;
            }
            src = dl;
        }
        if (!is_supported_layout(src)) {
            // Last resort: let swscale produce P010.
            struct mp_image *p010 = mp_image_alloc(IMGFMT_P010, src->w, src->h);
            struct mp_sws_context *sws = mp_sws_alloc(f);
            if (p010) {
                // Keep the source's range/primaries so swscale does not
                // squeeze full-range content into limited range (that would
                // darken the whole picture before the reshape).
                mp_image_copy_attributes(p010, src);
                p010->params.repr.levels = src->params.repr.levels;
            }
            if (!p010 || !sws || mp_sws_scale(sws, p010, src) < 0) {
                MP_WARN(f, "dovi: unsupported input format %s\n",
                        mp_imgfmt_to_name(src->imgfmt));
                talloc_free(p010);
                talloc_free(sws);
                talloc_free(dl);
                return NULL;
            }
            talloc_free(sws);
            talloc_free(dl);
            dl = p010;
            src = dl;
        }
    }

    const bool planar = src->imgfmt == IMGFMT_420P ||
                        imgfmt2pixfmt(src->imgfmt) == AV_PIX_FMT_YUV420P10LE;
    const bool ten_bit = src->imgfmt != IMGFMT_NV12 && src->imgfmt != IMGFMT_420P;
    struct mp_image *out = mp_image_alloc(IMGFMT_X2BGR10, src->w, src->h);
    if (!out) {
        talloc_free(dl);
        return NULL;
    }
    mp_image_copy_attributes(out, mpi);
    params_apply_dovi_output(&out->params);

    struct dovi_cpu *d = talloc_zero(f, struct dovi_cpu);
    build_dovi_cpu(d, meta);

    int nthreads = p->threads > 1 ? p->threads : 1;
    if (nthreads > src->h)
        nthreads = src->h;
    pthread_t tids[16];
    struct row_job jobs[16];
    int started = 0;
    int rows_per = (src->h + nthreads - 1) / nthreads;
    for (int i = 0; i < nthreads; i++) {
        int y0 = i * rows_per;
        int y1 = y0 + rows_per;
        if (y1 > src->h)
            y1 = src->h;
        if (y0 >= y1)
            break;
        jobs[started] = (struct row_job) {
            .p = p, .d = d,
            .y_plane = src->planes[0],
            .uv_plane = planar ? NULL : src->planes[1],
            .u_plane = planar ? src->planes[1] : NULL,
            .v_plane = planar ? src->planes[2] : NULL,
            .y_stride = src->stride[0],
            .uv_stride = planar ? 0 : src->stride[1],
            .u_stride = planar ? src->stride[1] : 0,
            .v_stride = planar ? src->stride[2] : 0,
            .out = out->planes[0], .out_stride = out->stride[0],
            .w = src->w, .y0 = y0, .y1 = y1, .ten_bit = ten_bit,
            .planar = planar,
            // P010 stores 10-bit codes in the MSB of 16 bits; planar 10-bit
            // (yuv420p10le) stores them right-aligned.
            .vmax = !ten_bit ? 255.0f
                  : (src->imgfmt == IMGFMT_P010 ? 65535.0f : 1023.0f),
        };
        if (i == 0) {
            reshape_rows(&jobs[0]);   // main thread takes the first chunk
        } else if (pthread_create(&tids[started], NULL, reshape_rows,
                                  &jobs[started]) != 0) {
            reshape_rows(&jobs[started]);   // fall back to inline
        } else {
            started++;
        }
    }
    for (int i = 0; i < started; i++)
        pthread_join(tids[i], NULL);

    talloc_free(d);
    talloc_free(dl);
    return out;
}

static void dump_frame(struct mp_filter *f, struct mp_image *out);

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
        MP_ERR(f, "dovi: non-video frame received\n");
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        return;
    }

    struct mp_image *mpi = frame.data;
    const struct pl_dovi_metadata *meta = dovi_from_image(mpi);
    if (!meta) {
        mp_pin_in_write(f->ppins[1], frame);   // not Dolby Vision: pass through
        return;
    }

    build_luts(p);
    struct mp_image *out = reshape_frame(f, p, mpi, meta);
    if (!out) {
        MP_WARN(f, "dovi: reshape failed, passing the frame through\n");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (!p->logged) {
        p->logged = true;
        MP_INFO(f, "dovi: reshaped %dx%d to PQ/BT.2020 (%d threads, %s)\n",
                out->w, out->h, p->threads,
                meta->nlq_active ? "FEL ignored, base layer only" : "base layer");
    }
    dump_frame(f, out);
    mp_frame_unref(&frame);
    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, out));
}

// Diagnostic: VSR_DOVI_DUMP=<dir> writes every reshaped frame as raw X2BGR10
// (row pitch = w * 4), the same format `VSR_DOVI_VK_SELFTEST` dumps, so the two
// reshape implementations can be compared before any tone mapping.
static void dump_frame(struct mp_filter *f, struct mp_image *out)
{
    const char *dir = getenv("VSR_DOVI_DUMP");
    if (!dir || !dir[0])
        return;
    static int num;
    char path[512];
    snprintf(path, sizeof(path), "%s/dovi_%06d.rgb", dir, num++);
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return;
    const size_t row = (size_t)out->w * 4;
    for (int y = 0; y < out->h; y++)
        fwrite(out->planes[0] + (size_t)y * out->stride[0], 1, row, fp);
    fclose(fp);
}

static void f_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;
    (void)p;
}

static const struct mp_filter_info vf_dovi_filter = {
    .name      = "dovi",
    .priv_size = sizeof(struct priv),
    .process   = f_process,
    .destroy   = f_destroy,
};

static struct mp_filter *vf_dovi_create(struct mp_filter *parent, void *options)
{
    struct mp_filter *f = mp_filter_create(parent, &vf_dovi_filter);
    if (!f) {
        talloc_free(options);
        return NULL;
    }
    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");

    struct priv *p = f->priv;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    p->threads = n > 1 ? (int)(n > 16 ? 16 : n) : 1;
    return f;
}

const struct mp_user_filter_entry vf_dovi = {
    .desc = {
        .name = "dovi",
        .description = "Dolby Vision to PQ/BT.2020 (software)",
    },
    .create = vf_dovi_create,
};
