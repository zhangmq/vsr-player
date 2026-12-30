// src/mpv/video/filter/vf_truehdr.c
// VFX TrueHDR（SDR → HDR10 上变换）——VFX SDK 的 AI 上变换 effect，
// 接在 `vf_vsr` **之后**（方案见 docs/vfx-truehdr-investigation.md §8）。
//
// 契约（全部有实测依据，卷号指该文档）：
//  Input: CUDA chunky RGBA8 (8-bit path) or X2BGR10 (10-bit SDR containers);
//    YUV (NV12/P010 when VSR passes raw decoded frames through) is converted
//    with the shared yuv_to_rgba kernel. TrueHDR requires SDR
//    (Rec.709/D65/gamma-2.2, full range).
//    With VFX SDK >= 1.3.1, 10-bit SDR feeds RGB10A2/P32 directly. Older SDKs
//    keep the legacy RGB10A2 -> RGBA8 staging fallback.
//  输出：CUDA 帧 + hw_subfmt=X2BGR10（VFX RGB10A2 = mpv IMGFMT_X2BGR10），
//    色彩参数置 **BT.2020 / PQ**——下游全是既有 10-bit 通路（vfx_bits_from_imgfmt
//    =10、VFG 走 D2D、VO 按 HDR 处理）。
//  HDR 内容直通：按**帧的 transfer**（PQ/HLG）自守卫，不依赖客户端开关
//   （单一事实源；客户端开关只负责"要不要做上变换"）。
//  DebangingOff 恒 0（抗色带常开，成本恒定、收益条件——AGENTS 工作铁律 6）。
//
// 引擎生命周期照 vf_vsr.c：lazy init、换 CUDA context 时**在旧 context 内**
// 销毁引擎/转换器/流/缓冲（见 AGENTS「运行中切 hwdec」的连环坑）。
// **参数变化不重建引擎**：Load 之后 SetU32 生效且与重建逐位一致（实测见
// engine_params_apply 的注释）——UI 滑块拖动因此可以只发 vf-command。

#include "filters/filter.h"
#include "filters/filter_internal.h"
#include "filters/user_filters.h"
#include "video/img_format.h"
#include "video/mp_image.h"
#include "video/csputils.h"
#include "options/m_option.h"
#include "common/msg.h"
#include "common/common.h"

#include <cuda.h>

#include "vfx_fatal.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include <libavutil/buffer.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_cuda.h>

#include "vfx_loader.h"
#include "cuda_shared.h"
#include "yuv_to_rgba.h"

// TrueHDR RGB10A2 input was added in VFX SDK 1.3.1.0 (nvidia-vfx 0.2.1.0).
// NvVFX_GetVersion packs (major << 24) | (minor << 16) | (release << 8) | build.
#define TRUEHDR_RGB10_MIN_SDK 0x01030100u

static double truehdr_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

// ── Options ────────────────────────────────────────────────────────────────
// 链串里恒 `enable=0`（默认关）：实际状态由客户端按 HDR 策略经 vf-command
// 下发（opt-in env `VSR_UPHDR=on`），见 docs/vfx-truehdr-investigation.md §8.2/8.4。

struct vf_truehdr_opts {
    bool enable;        // false = 直通（默认）；true = 上变换（HDR 内容仍自守卫直通）
    int luminance;      // 目标显示峰值 nit（SDK 参数，400–2000；客户端下面板物理峰值）
    int saturation;     // 100 = SDK 默认
    int contrast;       // 100 = SDK 默认
    int middle_gray;    // 50  = SDK 默认（范围 10–100，见库内参数文档串）
    bool debanding_off; // false = 抗色带**开**（默认/推荐；仅诊断用 true）
};

#define OPT_BASE_STRUCT struct vf_truehdr_opts

static const struct m_option vf_opts_fields[] = {
    {"enable",        OPT_BOOL(enable)},
    {"luminance",     OPT_INT(luminance), M_RANGE(400, 2000)},
    {"saturation",    OPT_INT(saturation), M_RANGE(0, 200)},
    {"contrast",      OPT_INT(contrast), M_RANGE(0, 200)},
    {"middle-gray",   OPT_INT(middle_gray), M_RANGE(10, 100)},
    {"debanding-off", OPT_BOOL(debanding_off)},
    {0}
};

static const struct vf_truehdr_opts vf_truehdr_opts_def = {
    .enable        = false,
    .luminance     = 650,
    .saturation    = 100,
    .contrast      = 100,
    .middle_gray   = 50,
    .debanding_off = false,
};

// ── Filter private state ───────────────────────────────────────────────────

struct priv {
    struct vf_truehdr_opts *opts;

    struct mp_cuda_ctx_ref *cuda_ref;
    CUstream  cuda_stream;
    bool      cuda_init_done;

    // ── TrueHDR engine (NvVFX effect + GPU images) ────────────────────
    void      *effect;
    NvCVImage  in_img;        // RGBA8 or RGB10A2 engine input
    NvCVImage  in10_img;      // legacy RGB10A2 staging for SDK < 1.3.1 (lazy)
    NvCVImage  out_img;       // RGB10A2 engine output
    bool       imgs_alloc;    // in_img/out_img allocated
    bool       in10_alloc;
    int        eng_w, eng_h;
    int        eng_in_bits;   // VFX_BITS_8 / VFX_BITS_10 of the loaded engine
    bool       sdk_rgb10_ok;  // SDK >= 1.3.1.0 supports TrueHDR RGB10A2 input
    bool       sdk_rgb10_warned;
    bool       loaded;
    // 引擎参数快照（变化即重建；不假设 SetU32 在 Load 后生效）
    int        e_luminance, e_saturation, e_contrast, e_middle_gray, e_debanding_off;
    bool       failed;        // 创建/Load 失败 → 永久直通（不每帧重试）
    bool       failed_warned;

    // ── YUV -> RGBA8/RGB10A2 converter (shared kernel; upstream raw frames) ──
    struct yuv_to_rgba yuv_conv;
    bool                yuv_conv_ready;
    int                 yuv_conv_bd;
    int                 yuv_conv_bits;
    enum yuv_matrix     yuv_conv_matrix;
    enum yuv_range      yuv_conv_range;

    // ── 输出缓冲（拥有权逐帧移交）──────────────────────────────────────
    AVBufferRef *av_hw_device;
    AVBufferRef *av_hw_frames;
    CUcontext    av_hw_frames_ctx;
    CUdeviceptr  out_buf;
    size_t       out_buf_size;
    int          out_pitch;

    int  video_w, video_h;

    bool sw_warned;      // 软解帧（链上无 hwup）直通只警告一次
    bool hdr_warned;     // HDR 内容直通日志只打一次
    bool fmt_warned;     // 不支持的输入格式警告只一次
    bool fmt_logged;     // 首次上变换的格式日志
    int  frame_count;

    // truehdr-status（每 30 帧）
    double status_t0;
    int    status_frames;
    double status_cost_ms;
    int    status_emit;
    double last_peak_nit, last_med_nit;
};

// ── CUDA context 绑定（vf_vsr.c ensure_cuda 的同构裁剪版）─────────────────

static bool ensure_cuda(struct mp_filter *f, struct priv *p,
                        struct mp_image *mpi)
{
    CUcontext borrow = mp_cuda_ctx_from_mpi(mpi);   // NULL = SW frame

    if (p->cuda_ref) {
        if (p->cuda_ref->ctx == borrow)
            return true;
    }

    if (cuInit(0) != CUDA_SUCCESS) {
        MP_ERR(f, "truehdr: cuInit failed\n");
        return false;
    }

    // ⚠ 所有 CUDA 资源都绑在创建它的 context 上：换 context（切软/硬解、
    // 上游换上下文）后复用旧句柄 → cuLaunchKernel/CUDA API 返回 400 →
    // 滤镜被 mpv 禁用（vf_vsr.c 同款实测）。必须在**旧 context 内**全部作废。
    if (p->cuda_ref) {
        CUcontext old = p->cuda_ref->ctx;
        if (old) cuCtxPushCurrent(old);
        if (p->loaded || p->effect) {
            if (p->effect) pfn_NvVFX_DestroyEffect(p->effect);
            p->effect = NULL;
            p->loaded = false;
        }
        if (p->imgs_alloc) {
            pfn_NvCVImage_Dealloc(&p->in_img);
            pfn_NvCVImage_Dealloc(&p->out_img);
            p->imgs_alloc = false;
        }
        if (p->in10_alloc) {
            pfn_NvCVImage_Dealloc(&p->in10_img);
            p->in10_alloc = false;
        }
        if (p->yuv_conv_ready) {
            yuv_to_rgba_destroy(&p->yuv_conv);
            p->yuv_conv_ready = false;
        }
        if (p->out_buf) {
            cuMemFree(p->out_buf);
            p->out_buf = 0;
            p->out_buf_size = 0;
        }
        if (p->cuda_init_done && p->cuda_stream) {
            cuStreamDestroy(p->cuda_stream);
            p->cuda_stream = NULL;
            p->cuda_init_done = false;
        }
        if (old) cuCtxPopCurrent(NULL);
        mp_cuda_ctx_ref_release(p->cuda_ref);
        p->cuda_ref = NULL;
        p->failed = false;       // 换 context 是一次重建机会（失败可能与此有关）
        p->fmt_logged = false;
        MP_VERBOSE(f, "truehdr: CUDA context changed — engine reset\n");
    }

    struct mp_cuda_ctx_ref *shared = mp_cuda_ctx_ref_from_mpi(mpi);
    if (shared) {
        mp_cuda_ctx_ref_acquire(shared);
        p->cuda_ref = shared;
    } else if (borrow) {
        p->cuda_ref = calloc(1, sizeof(*p->cuda_ref));
        p->cuda_ref->magic = MP_CUDA_CTX_REF_MAGIC;
        p->cuda_ref->ctx = borrow;
        p->cuda_ref->owned = false;
        p->cuda_ref->ctx_holder = av_buffer_ref(mpi->hwctx);
        if (!p->cuda_ref->ctx_holder) {
            MP_ERR(f, "truehdr: failed to hold hwdec frame ref\n");
            free(p->cuda_ref);
            p->cuda_ref = NULL;
            return false;
        }
        atomic_init(&p->cuda_ref->refs, 1);
    } else {
        MP_ERR(f, "truehdr: no CUDA context from input (software frame past passthrough)\n");
        return false;
    }

    cuCtxPushCurrent(p->cuda_ref->ctx);
    // 必须是**阻塞流**（VFX 1.3 内部有固定挂在 legacy 默认流上的环节，
    // 非阻塞流与 legacy 流没有隐含顺序 → 读到未落地的输入；vf_vsr.c 同款）。
    CUresult cr = cuStreamCreate(&p->cuda_stream, CU_STREAM_DEFAULT);
    cuCtxPopCurrent(NULL);
    if (cr != CUDA_SUCCESS) {
        MP_ERR(f, "truehdr: cuStreamCreate failed (%d)\n", cr);
        mp_cuda_ctx_ref_release(p->cuda_ref);
        p->cuda_ref = NULL;
        return false;
    }

    p->cuda_init_done = true;
    return true;
}

// ── YUV→RGBA8 转换器生命周期（共用 yuv_to_rgba 内核）──────────────────────

static bool ensure_yuv_converter(struct mp_filter *f, struct priv *p,
                                 int bit_depth, enum yuv_matrix matrix,
                                 enum yuv_range range, int out_bits)
{
    if (p->yuv_conv_ready && p->yuv_conv_bd == bit_depth &&
        p->yuv_conv_matrix == matrix && p->yuv_conv_range == range &&
        p->yuv_conv_bits == out_bits)
        return true;

    if (p->yuv_conv_ready)
        yuv_to_rgba_destroy(&p->yuv_conv);

    if (!yuv_to_rgba_init(&p->yuv_conv, bit_depth, matrix, range, out_bits)) {
        MP_ERR(f, "truehdr: yuv_to_rgba_init failed (bd=%d)\n", bit_depth);
        p->yuv_conv_ready = false;
        return false;
    }
    p->yuv_conv_bd = bit_depth;
    p->yuv_conv_bits = out_bits;
    p->yuv_conv_matrix = matrix;
    p->yuv_conv_range = range;
    p->yuv_conv_ready = true;
    return true;
}

// ── 引擎（NvVFX effect "TrueHDR"）生命周期 ────────────────────────────────
// Parameter changes use SetU32 hot updates (verified after Load; see
// engine_params_apply). A size, input-encoding, or DebandingOff change, or a
// SetU32 failure, rebuilds the engine.

static void engine_destroy(struct priv *p)
{
    if (p->effect)
        pfn_NvVFX_DestroyEffect(p->effect);
    p->effect = NULL;
    p->loaded = false;
    p->eng_in_bits = 0;
    if (p->imgs_alloc) {
        pfn_NvCVImage_Dealloc(&p->in_img);
        pfn_NvCVImage_Dealloc(&p->out_img);
        p->imgs_alloc = false;
    }
    // 10-bit 中转图也必须作废：它按**当时**的帧尺寸分配，尺寸变化（换片）后
    // 复用它会让 D2D 拷贝越界（引擎按新尺寸重建，中转图还是旧的）。
    if (p->in10_alloc) {
        pfn_NvCVImage_Dealloc(&p->in10_img);
        p->in10_alloc = false;
    }
}

static bool engine_create(struct mp_filter *f, struct priv *p, int w, int h,
                          int in_bits)
{
    struct vf_truehdr_opts *o = p->opts;
    const int in_pf = (in_bits == VFX_BITS_10) ? NVCV_RGB10A2 : NVCV_RGBA;
    const int in_ct = (in_bits == VFX_BITS_10) ? NVCV_P32 : NVCV_U8;

    engine_destroy(p);

    int ra = pfn_NvCVImage_Alloc(&p->in_img, w, h, in_pf, in_ct,
                                 NVCV_CHUNKY, NVCV_GPU, 32);
    int rb = pfn_NvCVImage_Alloc(&p->out_img, w, h, NVCV_RGB10A2, NVCV_P32,
                                 NVCV_CHUNKY, NVCV_GPU, 32);
    if (ra != 0 || rb != 0) {
        MP_ERR(f, "truehdr: NvCVImage_Alloc failed (%d/%d) %dx%d\n", ra, rb, w, h);
        vfx_report_error(f, "truehdr", "resource", (long)(ra ? ra : rb), w, h);
        if (ra == 0) pfn_NvCVImage_Dealloc(&p->in_img);
        if (rb == 0) pfn_NvCVImage_Dealloc(&p->out_img);
        return false;
    }
    p->imgs_alloc = true;

    int cr = pfn_NvVFX_CreateEffect("TrueHDR", &p->effect);
    if (cr != 0 || !p->effect) {
        MP_ERR(f, "truehdr: NvVFX_CreateEffect(TrueHDR) failed (%d)\n", cr);
        vfx_report_error(f, "truehdr", "engine", cr, w, h);
        engine_destroy(p);
        return false;
    }

    pfn_NvVFX_SetU32(p->effect, "Contrast",     (unsigned)o->contrast);
    pfn_NvVFX_SetU32(p->effect, "Saturation",   (unsigned)o->saturation);
    pfn_NvVFX_SetU32(p->effect, "MiddleGray",   (unsigned)o->middle_gray);
    pfn_NvVFX_SetU32(p->effect, "Luminance",    (unsigned)o->luminance);
    // 抗色带**常开**（0 = 开）：成本恒定（实测 1.6–4.3×，与内容无关）、
    // 收益条件（只有带色带的镜头受益）——不假设画面里"没有色带"（铁律 6）。
    pfn_NvVFX_SetU32(p->effect, "DebandingOff", (unsigned)o->debanding_off);
    pfn_NvVFX_SetImage(p->effect, "SrcImage0", &p->in_img);
    pfn_NvVFX_SetImage(p->effect, "DstImage0", &p->out_img);
    pfn_NvVFX_SetCudaStream(p->effect, "CudaStream", p->cuda_stream);

    double t0 = truehdr_now_ms();
    int lr = pfn_NvVFX_Load(p->effect);
    if (lr != 0) {
        MP_ERR(f, "truehdr: NvVFX_Load failed (%d) -- upconversion unavailable, passthrough\n", lr);
        vfx_report_error(f, "truehdr", VFX_ERR_IS_CUDA(lr) ? "resource" : "engine", lr, w, h);
        engine_destroy(p);
        return false;
    }
    MP_INFO(f, "truehdr: engine ready %dx%d input=%d-bit (Load %.0f ms) luminance=%d "
            "contrast=%d saturation=%d middle-gray=%d debanding=%s\n",
            w, h, in_bits, truehdr_now_ms() - t0, o->luminance, o->contrast, o->saturation,
            o->middle_gray, o->debanding_off ? "OFF(diagnostic)" : "on");

    p->loaded = true;
    p->eng_w = w;
    p->eng_h = h;
    p->eng_in_bits = in_bits;
    p->e_luminance = o->luminance;
    p->e_saturation = o->saturation;
    p->e_contrast = o->contrast;
    p->e_middle_gray = o->middle_gray;
    p->e_debanding_off = o->debanding_off;
    return true;
}

/// 参数**轻量更新**：Load 之后 `NvVFX_SetU32` 对 TrueHDR 生效，且与"重新 Load
/// 同参数"的输出**逐位一致**。实测（`build/scratch/truehdr_setu32.c`，1920x1080
/// 合成图、同一引擎只 SetU32 后重跑）：
///   Saturation 100→200 : 采样色度 0.1627 → 0.2377
///   MiddleGray 50→80   : 采样均值 24.1 → 38.7 nit
///   Luminance 400→1000 : 灰阶带均值 74.6 → 88.0 nit
///   对照组（destroy+create+Load 同参数）= 0.2537 / 38.7 nit —— **与 SetU32 路径相同**
/// 所以 UI 拖动参数（节流后每秒数次）不需要重建引擎：SetU32 即可，零卡顿。
/// ⚠ `DebandingOff` **没测**（它改的是 pass 图，"跳过 DL-Debander"很可能是 Load 期
/// 决定）→ 该参数变化一律返回 false，走重建路径（不假设）。
static bool engine_params_apply(struct mp_filter *f, struct priv *p)
{
    const struct vf_truehdr_opts *o = p->opts;
    if (p->e_debanding_off != o->debanding_off) {
        MP_INFO(f, "truehdr: debanding %d -> %d (rebuilding engine; this parameter is Load-time)\n",
                p->e_debanding_off, o->debanding_off);
        return false;
    }
    if (p->e_luminance == o->luminance && p->e_saturation == o->saturation &&
        p->e_contrast == o->contrast && p->e_middle_gray == o->middle_gray)
        return true;   // 无变化

    bool ok = true;
    if (p->e_contrast != o->contrast)
        ok &= pfn_NvVFX_SetU32(p->effect, "Contrast", (unsigned)o->contrast) == 0;
    if (p->e_saturation != o->saturation)
        ok &= pfn_NvVFX_SetU32(p->effect, "Saturation", (unsigned)o->saturation) == 0;
    if (p->e_middle_gray != o->middle_gray)
        ok &= pfn_NvVFX_SetU32(p->effect, "MiddleGray", (unsigned)o->middle_gray) == 0;
    if (p->e_luminance != o->luminance)
        ok &= pfn_NvVFX_SetU32(p->effect, "Luminance", (unsigned)o->luminance) == 0;
    if (!ok) {
        MP_WARN(f, "truehdr: SetU32 failed -> falling back to engine rebuild\n");
        return false;
    }
    MP_VERBOSE(f, "truehdr: params %d/%d/%d/%d -> %d/%d/%d/%d (SetU32, no rebuild)\n",
               p->e_contrast, p->e_saturation, p->e_middle_gray, p->e_luminance,
               o->contrast, o->saturation, o->middle_gray, o->luminance);
    p->e_contrast = o->contrast;
    p->e_saturation = o->saturation;
    p->e_middle_gray = o->middle_gray;
    p->e_luminance = o->luminance;
    return true;
}

/// Keep the loaded effect and hot-swap its in/out images to a new size instead of
/// destroy + create + Load. Verified on this machine: after Load at 1707x960,
/// SetU32(InputWidth/Height) + SetImage(new-size images) + Run is byte-identical
/// to a freshly loaded 2560x1440 engine (0.00% differing bytes), while skipping
/// the ~13 ms Load. It also stops the GPU-memory growth seen when a size change
/// during playback (fullscreen toggle / VSR scale change / file switch) rebuilt
/// the engine every time.
static bool engine_resize(struct mp_filter *f, struct priv *p, int w, int h,
                          int in_bits)
{
    int ow = p->eng_w, oh = p->eng_h;
    const int in_pf = (in_bits == VFX_BITS_10) ? NVCV_RGB10A2 : NVCV_RGBA;
    const int in_ct = (in_bits == VFX_BITS_10) ? NVCV_P32 : NVCV_U8;
    if (!p->effect || !p->loaded || !p->imgs_alloc ||
        p->eng_in_bits != in_bits)
        return false;

    pfn_NvCVImage_Dealloc(&p->in_img);
    pfn_NvCVImage_Dealloc(&p->out_img);
    p->imgs_alloc = false;
    if (p->in10_alloc) {
        pfn_NvCVImage_Dealloc(&p->in10_img);
        p->in10_alloc = false;
    }

    int ra = pfn_NvCVImage_Alloc(&p->in_img, w, h, in_pf, in_ct,
                                 NVCV_CHUNKY, NVCV_GPU, 32);
    int rb = pfn_NvCVImage_Alloc(&p->out_img, w, h, NVCV_RGB10A2, NVCV_P32,
                                 NVCV_CHUNKY, NVCV_GPU, 32);
    if (ra != 0 || rb != 0) {
        MP_ERR(f, "truehdr: resize alloc failed (%d/%d) %dx%d\n", ra, rb, w, h);
        if (ra == 0) pfn_NvCVImage_Dealloc(&p->in_img);
        if (rb == 0) pfn_NvCVImage_Dealloc(&p->out_img);
        memset(&p->in_img, 0, sizeof(p->in_img));
        memset(&p->out_img, 0, sizeof(p->out_img));
        return false;
    }
    p->imgs_alloc = true;

    pfn_NvVFX_SetU32(p->effect, "InputWidth", (unsigned)w);
    pfn_NvVFX_SetU32(p->effect, "InputHeight", (unsigned)h);
    int s0 = pfn_NvVFX_SetImage(p->effect, "SrcImage0", &p->in_img);
    int s1 = pfn_NvVFX_SetImage(p->effect, "DstImage0", &p->out_img);
    if (s0 != 0 || s1 != 0) {
        MP_WARN(f, "truehdr: SetImage after resize failed (%d/%d) -> rebuild\n", s0, s1);
        return false;
    }
    p->eng_w = w;
    p->eng_h = h;
    MP_INFO(f, "truehdr: resize %dx%d -> %dx%d (engine kept, %d-bit input)\n",
            ow, oh, w, h, in_bits);
    return true;
}


// ── 输出缓冲 / 帧构造（vf_vsr.c 输出段同构）───────────────────────────────

static bool ensure_out_buf(struct mp_filter *f, struct priv *p, int pitch, int h)
{
    size_t needed = (size_t)pitch * h;
    if (p->out_buf && p->out_buf_size >= needed) {
        p->out_pitch = pitch;
        return true;
    }
    if (p->out_buf) {
        cuMemFree(p->out_buf);
        p->out_buf = 0;
        p->out_buf_size = 0;
    }
    if (cuMemAlloc(&p->out_buf, needed) != CUDA_SUCCESS) {
        MP_ERR(f, "truehdr: cuMemAlloc(out) failed (%zu bytes)\n", needed);
        vfx_report_error(f, "truehdr", "resource", 0, pitch, (int)(needed / (pitch ? pitch : 1)));
        return false;
    }
    p->out_buf_size = needed;
    p->out_pitch = pitch;
    return true;
}

static void mp_image_dtor(void *ptr)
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
}

static void free_cuda_buf(void *opaque, uint8_t *data)
{
    struct mp_cuda_ctx_ref *r = opaque;
    if (r && r->ctx) cuCtxPushCurrent(r->ctx);
    // 不做流同步：帧只在消费端替换后释放，本滤镜每帧的流同步已把拷贝排干；
    // 对共享 context 的 stream 0 同步会等渲染线程（vf_vsr.c 同款理由）。
    cuMemFree((CUdeviceptr)data);
    if (r && r->ctx) cuCtxPopCurrent(NULL);
    if (r)
        mp_cuda_ctx_ref_release(r);
}

// 调用方须已 cuCtxPushCurrent；p->out_buf 的拥有权移交给返回帧。
static struct mp_image *make_output(struct mp_filter *f, struct priv *p,
                                    const struct mp_image *src, int w, int h)
{
    if (!mp_cuda_ensure_frames(f->log, p->cuda_ref->ctx, AV_PIX_FMT_RGBA,
                               w, h, &p->av_hw_device, &p->av_hw_frames,
                               &p->av_hw_frames_ctx))
        return NULL;

    mp_cuda_ctx_ref_acquire(p->cuda_ref);
    struct mp_image *out = talloc_zero(NULL, struct mp_image);
    talloc_set_destructor(out, mp_image_dtor);
    out->bufs[0] = av_buffer_create((uint8_t *)p->out_buf, (int)p->out_buf_size,
                                    free_cuda_buf, p->cuda_ref, 0);
    if (!out->bufs[0]) {
        mp_cuda_ctx_ref_release(p->cuda_ref);
        talloc_free(out);
        return NULL;
    }
    mp_image_setfmt(out, IMGFMT_CUDA);
    // 输出 = VFX RGB10A2 = IMGFMT_X2BGR10；sw_format 恒 RGBA（FFmpeg CUDA
    // hwframes 不支持 x2bgr10，10-bit 由 hw_subfmt 承载——vf_vsr.c 同款）。
    mp_image_sethwfmt(out, IMGFMT_CUDA, IMGFMT_X2BGR10);
    mp_image_params_guess_csp(&out->params);
    // 色彩元数据**对齐 mpv 自己的 NVIDIA True HDR 参考实现**
    //（third_party/mpv/video/filter/vf_d3d11vpp.c:410）：输出标为 HDR10
    //（pl_color_space_hdr10 = BT.2020/PQ/light=HDR10）+ 显式 content peak。
    // mpv 在 D3D 路径上只能"猜" max_luma=1000 并警告；我们这里**知道**
    // 目标峰值（SDK 的 Luminance 参数）→ 如实标注（口径与 video-params/
    // max-luma 同为绝对 nit，供下游 tone mapping 判定内容峰值）。
    out->params.color = pl_color_space_hdr10;
    out->params.color.hdr.max_luma = p->e_luminance;
    // A Dolby Vision input was already reshaped into PQ RGB by the input
    // conversion; the output must not go through the DV mapping again.
    if (dovi_from_image(src)) {
        out->params.repr.sys    = PL_COLOR_SYSTEM_RGB;
        out->params.repr.levels = PL_COLOR_LEVELS_FULL;
        out->params.repr.dovi   = NULL;
        out->params.no_dovi     = true;
    }
    out->params.p_w = src->params.p_w;
    out->params.p_h = src->params.p_h;
    out->w = w;
    out->h = h;
    out->params.w = w;
    out->params.h = h;
    out->planes[0] = (uint8_t *)p->out_buf;
    out->stride[0] = p->out_pitch;
    out->num_planes = 1;
    out->hwctx = av_buffer_ref(p->av_hw_frames);
    out->pts         = src->pts;
    out->dts         = src->dts;
    out->nominal_fps = src->nominal_fps;
    p->out_buf = 0;          // 拥有权移交
    p->out_buf_size = 0;
    return out;
}

// ── 输出采样（status 行的数值证据：PQ 码值 → nit）────────────────────────

static double pq_code_to_nits(double c)
{
    const double m1 = 2610.0 / 16384.0, m2 = 2523.0 / 4096.0 * 128.0;
    const double c1 = 3424.0 / 4096.0, c2 = 2413.0 / 4096.0 * 32.0,
                 c3 = 2392.0 / 4096.0 * 32.0;
    double p = pow(c, 1.0 / m2);
    double num = p - c1;
    if (num < 0) num = 0;
    double den = c2 - c3 * p;
    if (den <= 0) return 0;
    return 10000.0 * pow(num / den, 1.0 / m1);
}

/// 从引擎输出图里采样一行（读回 32 个点）→ nit 中位数/峰值。调用方须已同步流。
static void sample_output_nits(struct priv *p, double *med, double *peak)
{
    const int n = 32;
    unsigned int words[32];
    double nits[32];
    int y = p->eng_h / 2, w = p->eng_w;
    for (int i = 0; i < n; i++) {
        int x = (int)((double)i / (n - 1) * (w - 1));
        words[i] = 0;
        if (cuMemcpyDtoH(&words[i], (CUdeviceptr)p->out_img.pixels +
                         (size_t)y * p->out_img.pitch + (size_t)x * 4, 4)
            != CUDA_SUCCESS)
            words[i] = 0;
        unsigned int wd = words[i];
        double r = (wd & 0x3FF) / 1023.0, g = ((wd >> 10) & 0x3FF) / 1023.0,
               b = ((wd >> 20) & 0x3FF) / 1023.0;
        nits[i] = (pq_code_to_nits(r) + pq_code_to_nits(g) + pq_code_to_nits(b)) / 3.0;
    }
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++)
            if (nits[j] < nits[i]) { double t = nits[i]; nits[i] = nits[j]; nits[j] = t; }
    *med = nits[n / 2];
    *peak = nits[n - 1];
}

// ── status 行（每 30 帧；OSD/日志的单一来源，与 vsr-status 同频道）────────

static void emit_status(struct mp_filter *f, struct priv *p, const char *mode)
{
    if (++p->status_emit < 30)
        return;
    p->status_emit = 0;
    double el = p->status_t0 > 0 ? (truehdr_now_ms() - p->status_t0) / 1000.0 : 0;
    if (strcmp(mode, "active") == 0 && el > 0) {
        mp_msg(f->log, MSGL_STATUS,
               "truehdr-status: mode=active cost=%.1fms fps=%.0f luminance=%d "
               "peak=%.0fnit med=%.0fnit\n",
               p->status_cost_ms / (p->status_frames ? p->status_frames : 1),
               p->status_frames / el, p->e_luminance, p->last_peak_nit,
               p->last_med_nit);
    } else {
        mp_msg(f->log, MSGL_STATUS, "truehdr-status: mode=passthrough\n");
    }
    p->status_t0 = truehdr_now_ms();
    p->status_frames = 0;
    p->status_cost_ms = 0;
}

static bool copy_frame_to_nvcv(struct mp_filter *f, NvCVImage *dst,
                               const struct mp_image *src, int w, int h,
                               CUstream stream)
{
    CUDA_MEMCPY2D copy = {0};

    copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.srcDevice     = (CUdeviceptr)src->planes[0];
    copy.srcPitch      = (size_t)src->stride[0];
    copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
    copy.dstDevice     = (CUdeviceptr)dst->pixels;
    copy.dstPitch      = (size_t)dst->pitch;
    copy.WidthInBytes  = (size_t)w * 4;
    copy.Height        = (size_t)h;
    if (cuMemcpy2DAsync(&copy, stream) != CUDA_SUCCESS) {
        MP_ERR(f, "truehdr: input D2D copy failed\n");
        return false;
    }
    return true;
}

// ── f_process ──────────────────────────────────────────────────────────────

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
        MP_ERR(f, "truehdr: non-video frame received\n");
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        return;
    }

    struct mp_image *mpi = frame.data;
    p->frame_count++;

    // ── 直通判定（逐帧，不缓存）─────────────────────────────────────────
    //  ① 关闭（默认）② 引擎不可用 ③ HDR 内容（transfer PQ/HLG——自守卫，
    //  不依赖客户端开关）④ 非 CUDA 帧（软解且链上无 hwup）。
    const bool is_hw = (mpi->imgfmt == IMGFMT_CUDA);
    // HDR 内容判据对齐 mpv 参考实现（vf_d3d11vpp.c:151 的 want_nvidia_true_hdr）：
    // `!pl_color_space_is_hdr(...)` 才做上变换（libplacebo 口径：有效信号峰值
    // 高于 SDR 参考白即 HDR——覆盖 PQ/HLG 及带 hdr 元数据的场合）。
    const bool content_hdr = pl_color_space_is_hdr(&mpi->params.color);

    if (!is_hw) {
        if (!p->sw_warned) {
            MP_WARN(f, "truehdr: software frames — passthrough (prepend @hwup)\n");
            p->sw_warned = true;
        }
        emit_status(f, p, "passthrough");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (content_hdr) {
        if (!p->hdr_warned) {
            MP_INFO(f, "truehdr: HDR content (transfer=%d primaries=%d) -- passthrough, no upconversion\n",
                    (int)mpi->params.color.transfer, (int)mpi->params.color.primaries);
            p->hdr_warned = true;
        }
        emit_status(f, p, "passthrough");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }
    if (!p->opts->enable || p->failed) {
        emit_status(f, p, "passthrough");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }

    // TrueHDR takes chunky RGBA8 (8-bit) or RGB10A2 packing (1.3.1+).
    // The project's 10-bit RGB path is X2BGR10, which matches NVCV_RGB10A2;
    // X2RGB10 has the opposite R/B order and is deliberately not accepted.
    const int subfmt = mpi->params.hw_subfmt;
    const bool in_rgba8  = (subfmt == IMGFMT_RGBA);
    const bool in_rgb10  = (subfmt == IMGFMT_X2BGR10);
    const bool in_yuv    = !vfx_imgfmt_is_rgb(subfmt);
    if (!in_rgba8 && !in_rgb10 && !in_yuv) {
        if (!p->fmt_warned) {
            MP_WARN(f, "truehdr: unsupported input subfmt=%d "
                    "(expected RGBA, X2BGR10, or YUV) — passthrough\n", subfmt);
            p->fmt_warned = true;
        }
        emit_status(f, p, "passthrough");
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }

    const int w = mpi->w, h = mpi->h;
    p->video_w = w;
    p->video_h = h;

    if (!ensure_cuda(f, p, mpi)) {
        vfx_report_error(f, "truehdr", "driver", 0, w, h);
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        return;
    }
    cuCtxPushCurrent(p->cuda_ref->ctx);

    double t0 = truehdr_now_ms();

    // YUV input is converted straight to RGB10A2 (both 8-bit and 10-bit
    // sources) when the SDK accepts RGB10A2; older runtimes fall back to
    // RGBA8. RGB8 input (RGBA) is already exact and stays RGBA8.
    int yuv_bd = 0;
    int src_bits = VFX_BITS_8;
    int want_bits = VFX_BITS_8;
    if (in_yuv) {
        yuv_bd = mp_imgfmt_get_desc(subfmt).bpp[0];
        src_bits = vfx_bits_from_imgfmt(subfmt);
        want_bits = VFX_BITS_10;
    } else if (in_rgb10) {
        src_bits = VFX_BITS_10;
        want_bits = VFX_BITS_10;
    }
    int in_bits = want_bits;
    if (in_bits == VFX_BITS_10 && !p->sdk_rgb10_ok) {
        if (!p->sdk_rgb10_warned) {
            p->sdk_rgb10_warned = true;
            MP_INFO(f, "truehdr: VFX SDK < 1.3.1 (or version unknown) — "
                    "RGB10A2 input unavailable, using RGBA8\n");
        }
        in_bits = VFX_BITS_8;
    }

    // ── 引擎（尺寸/参数不匹配则热换图或重建；失败 → 永久直通）────────────
    // 尺寸变化（全屏/缩放/换片）：先试 SetImage 热换（引擎常驻，无 Load）；
    // 失败才退回 destroy + create + Load。
    if (p->loaded && p->eng_in_bits != in_bits)
        engine_destroy(p);
    if (p->loaded && (p->eng_w != w || p->eng_h != h) &&
        !engine_resize(f, p, w, h, in_bits))
        engine_destroy(p);
    // 参数变化 → SetU32 轻量更新（零重建，见 engine_params_apply）；失败/尺寸变化
    // → 重建。UI 滑块的节流拖动就走这条路。
    const bool need_rebuild = !p->loaded || !engine_params_apply(f, p);
    if (need_rebuild) {
        if (!engine_create(f, p, w, h, in_bits)) {
            p->failed = true;
            if (!p->failed_warned) {
                MP_WARN(f, "truehdr: upconversion unavailable -- passthrough (no retry)\n");
                p->failed_warned = true;
            }
            cuCtxPopCurrent(NULL);
            emit_status(f, p, "passthrough");
            mp_pin_in_write(f->ppins[1], frame);
            return;
        }
    }

    if (!p->fmt_logged) {
        p->fmt_logged = true;
        MP_INFO(f, "truehdr: %dx%d subfmt=%d (src=%d-bit, input=%d-bit) → X2BGR10 HDR10 "
                "(primaries=%d transfer=%d max_luma=%d) luminance=%d debanding=%s\n",
                w, h, subfmt, src_bits, in_bits,
                (int)pl_color_space_hdr10.primaries, (int)pl_color_space_hdr10.transfer,
                p->e_luminance, p->e_luminance,
                p->e_debanding_off ? "OFF(diagnostic)" : "on");
    }

    // ── Input -> engine input image ──────────────────────────────────────
    bool in_ok = true;
    if (in_yuv) {
        enum yuv_matrix mx = matrix_from_repr(&mpi->params);
        enum yuv_range  rn = range_from_levels(mpi->params.repr.levels);
        const struct pl_dovi_metadata *dovi = dovi_from_image(mpi);
        if (!ensure_yuv_converter(f, p, yuv_bd, mx, rn, in_bits)) {
            in_ok = false;
        } else if (!yuv_to_rgba_convert(&p->yuv_conv,
                                        mpi->planes[0], mpi->stride[0],
                                        mpi->planes[1], mpi->stride[1],
                                        w, h, p->in_img.pixels, p->in_img.pitch,
                                        p->cuda_stream, dovi)) {
            MP_ERR(f, "truehdr: yuv_to_rgba_convert failed\n");
            in_ok = false;
        }
    } else if (in_rgba8) {
        in_ok = copy_frame_to_nvcv(f, &p->in_img, mpi, w, h, p->cuda_stream);
    } else if (in_bits == VFX_BITS_10) {
        // X2BGR10 packed RGB matches NVCV_RGB10A2/P32 (R bits 0-9).
        in_ok = copy_frame_to_nvcv(f, &p->in_img, mpi, w, h, p->cuda_stream);
    } else {
        // Legacy SDK fallback: stage RGB10A2, then transfer down to RGBA8.
        if (!p->in10_alloc) {
            int r = pfn_NvCVImage_Alloc(&p->in10_img, w, h, NVCV_RGB10A2,
                                        NVCV_P32, NVCV_CHUNKY, NVCV_GPU, 32);
            if (r != 0) {
                MP_ERR(f, "truehdr: in10 alloc failed (%d)\n", r);
                in_ok = false;
            } else {
                p->in10_alloc = true;
            }
        }
        if (in_ok) {
            in_ok = copy_frame_to_nvcv(f, &p->in10_img, mpi, w, h, p->cuda_stream);
            if (in_ok &&
                pfn_NvCVImage_Transfer(&p->in10_img, &p->in_img, 1.0f,
                                       p->cuda_stream, NULL) != 0) {
                MP_ERR(f, "truehdr: 10-bit→8-bit transfer failed\n");
                in_ok = false;
            }
        }
    }

    if (!in_ok) {
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        cuCtxPopCurrent(NULL);
        return;
    }

    // ── 上变换 ──────────────────────────────────────────────────────────
    int rr = pfn_NvVFX_Run(p->effect, 0);
    if (rr != 0) {
        MP_ERR(f, "truehdr: NvVFX_Run failed -- passthrough and disabled\n");
        vfx_report_error(f, "truehdr", VFX_ERR_IS_CUDA(rr) ? "resource" : "engine",
                         rr, w, h);
        p->failed = true;
        cuCtxPopCurrent(NULL);
        mp_pin_in_write(f->ppins[1], frame);
        return;
    }

    if (!ensure_out_buf(f, p, p->out_img.pitch, h)) {
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        cuCtxPopCurrent(NULL);
        return;
    }

    {
        CUDA_MEMCPY2D copy = {0};
        copy.srcMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.srcDevice     = (CUdeviceptr)p->out_img.pixels;
        copy.srcPitch      = (size_t)p->out_img.pitch;
        copy.dstMemoryType = CU_MEMORYTYPE_DEVICE;
        copy.dstDevice     = p->out_buf;
        copy.dstPitch      = (size_t)p->out_pitch;
        copy.WidthInBytes  = (size_t)w * 4;
        copy.Height        = (size_t)h;
        if (cuMemcpy2DAsync(&copy, p->cuda_stream) != CUDA_SUCCESS) {
            MP_ERR(f, "truehdr: output D2D copy failed\n");
            mp_frame_unref(&frame);
            mp_filter_internal_mark_failed(f);
            cuCtxPopCurrent(NULL);
            return;
        }
        cuStreamSynchronize(p->cuda_stream);
    }

    // status 数值证据（读回 32 点，PQ → nit）
    sample_output_nits(p, &p->last_med_nit, &p->last_peak_nit);

    struct mp_image *out = make_output(f, p, mpi, w, h);
    if (!out) {
        mp_frame_unref(&frame);
        mp_filter_internal_mark_failed(f);
        cuCtxPopCurrent(NULL);
        return;
    }

    MP_DBG(f, "truehdr: frame %d %dx%d → X2BGR10 PQ\n", p->frame_count, w, h);
    talloc_free(mpi);

    p->status_cost_ms += truehdr_now_ms() - t0;
    p->status_frames++;
    emit_status(f, p, "active");

    mp_pin_in_write(f->ppins[1], MAKE_FRAME(MP_FRAME_VIDEO, out));
    cuCtxPopCurrent(NULL);
}

// ── truehdr_command ────────────────────────────────────────────────────────
// 客户端经 `vf-command truehdr <param> <value>` 下发（派发名 = 过滤器名）：
//   enable 0|1|off|on     上变换开关（真值由客户端 HDR 策略决定；HDR 内容仍自守卫）
//   luminance <400..2000> 目标显示峰值 nit（客户端下面板物理峰值）
//   saturation 0..200 / contrast 0..200 / middle-gray 10..100
//   —— 范围/默认全部照 libnvVFXTrueHDR.so 内的参数文档串（该 effect 只有这 5 个
//      可调参数 + BatchSize(=1)；没有质量档/色域/transfer 类旋钮）
// 参数只改私有 opts，f_process 下一帧比对后走 SetU32 热更新（零重建）。

static bool parse_bool_arg(const char *arg, int *out)
{
    if (!arg) return false;
    if (!strcmp(arg, "1") || !strcmp(arg, "on") || !strcmp(arg, "yes")) { *out = 1; return true; }
    if (!strcmp(arg, "0") || !strcmp(arg, "off") || !strcmp(arg, "no")) { *out = 0; return true; }
    return false;
}

static bool parse_int_arg(const char *arg, int lo, int hi, int *out)
{
    if (!arg || !*arg) return false;
    char *end = NULL;
    long v = strtol(arg, &end, 10);
    if (!end || *end != '\0' || v < lo || v > hi) return false;
    *out = (int)v;
    return true;
}

static bool truehdr_command(struct mp_filter *f, struct mp_filter_command *cmd)
{
    struct priv *p = f->priv;
    if (cmd->type != MP_FILTER_COMMAND_TEXT || !cmd->arg)
        return false;

    struct vf_truehdr_opts *o = p->opts;
    if (!strcmp(cmd->cmd, "enable")) {
        int v;
        if (!parse_bool_arg(cmd->arg, &v)) return false;
        if (o->enable != v) {
            MP_INFO(f, "truehdr: enable %d -> %d (vf-command)\n", o->enable, v);
            o->enable = v;
        }
        return true;
    }
    if (!strcmp(cmd->cmd, "luminance")) {
        int v;
        if (!parse_int_arg(cmd->arg, 400, 2000, &v)) return false;
        if (o->luminance != v) {
            MP_INFO(f, "truehdr: luminance %d -> %d nit (vf-command)\n", o->luminance, v);
            o->luminance = v;
        }
        return true;
    }
    if (!strcmp(cmd->cmd, "saturation")) {
        int v;
        if (!parse_int_arg(cmd->arg, 0, 200, &v)) return false;
        if (o->saturation != v) {
            MP_INFO(f, "truehdr: saturation %d -> %d (vf-command)\n", o->saturation, v);
            o->saturation = v;
        }
        return true;
    }
    if (!strcmp(cmd->cmd, "contrast")) {
        int v;
        if (!parse_int_arg(cmd->arg, 0, 200, &v)) return false;
        if (o->contrast != v) {
            MP_INFO(f, "truehdr: contrast %d -> %d (vf-command)\n", o->contrast, v);
            o->contrast = v;
        }
        return true;
    }
    if (!strcmp(cmd->cmd, "middle-gray")) {
        int v;
        if (!parse_int_arg(cmd->arg, 10, 100, &v)) return false;
        if (o->middle_gray != v) {
            MP_INFO(f, "truehdr: middle-gray %d -> %d (vf-command)\n", o->middle_gray, v);
            o->middle_gray = v;
        }
        return true;
    }
    // debanding-off 只作诊断 A/B（默认恒 0 = 抗色带开，铁律 6）
    if (!strcmp(cmd->cmd, "debanding-off")) {
        int v;
        if (!parse_bool_arg(cmd->arg, &v)) return false;
        if (o->debanding_off != v) {
            MP_WARN(f, "truehdr: debanding-off %d -> %d (diagnostic only; always 0 by default)\n",
                    o->debanding_off, v);
            o->debanding_off = v;
        }
        return true;
    }
    return false;
}

// ── f_reset / f_destroy ────────────────────────────────────────────────────

static void f_reset(struct mp_filter *f)
{
    struct priv *p = f->priv;
    // Keep the engine. mpv resets the filter chain on every seek, and destroying
    // + re-loading here both costs a Load (~13 ms) and leaks GPU memory: measured
    // with 720p + VSR auto + VFG, twenty exact seeks grew the process from 1221
    // to 3127 MiB (~95 MB per seek), while the same seeks with TrueHDR disabled
    // stayed flat (807 MiB). TrueHDR is a per-frame operation with no cross-seek
    // state, so reuse is safe; a size change is handled by engine_resize() and a
    // bit-depth/parameter change by engine_params_apply() on the next frame.
    p->frame_count = 0;
}

static void f_destroy(struct mp_filter *f)
{
    struct priv *p = f->priv;

    bool ctx_pushed = false;
    if (p->cuda_ref && p->cuda_ref->ctx)
        ctx_pushed = (cuCtxPushCurrent(p->cuda_ref->ctx) == CUDA_SUCCESS);

    engine_destroy(p);   // 含 in10_img（10-bit 中转图）
    if (p->yuv_conv_ready) {
        yuv_to_rgba_destroy(&p->yuv_conv);
        p->yuv_conv_ready = false;
    }
    if (p->out_buf) {
        if (ctx_pushed) cuMemFree(p->out_buf);
        p->out_buf = 0;
        p->out_buf_size = 0;
    }
    if (p->cuda_init_done && ctx_pushed)
        cuStreamDestroy(p->cuda_stream);
    p->cuda_stream = NULL;

    if (ctx_pushed)
        cuCtxPopCurrent(NULL);

    // frames/device 载体释放必须发生在无 push 状态（uninit 可能 cuCtxDestroy）
    if (p->av_hw_frames) { av_buffer_unref(&p->av_hw_frames); p->av_hw_frames = NULL; }
    if (p->av_hw_device) { av_buffer_unref(&p->av_hw_device); p->av_hw_device = NULL; }

    if (p->cuda_ref) {
        mp_cuda_ctx_ref_release(p->cuda_ref);
        p->cuda_ref = NULL;
    }
    p->cuda_init_done = false;
}

// ── Filter info / create / registration ────────────────────────────────────

static const struct mp_filter_info vf_truehdr_filter = {
    .name      = "truehdr",
    .priv_size = sizeof(struct priv),
    .process   = f_process,
    .reset     = f_reset,
    .destroy   = f_destroy,
    .command   = truehdr_command,
};

static struct mp_filter *vf_truehdr_create(struct mp_filter *parent, void *options)
{
    struct mp_filter *f = mp_filter_create(parent, &vf_truehdr_filter);
    if (!f) {
        talloc_free(options);
        return NULL;
    }

    mp_filter_add_pin(f, MP_PIN_IN, "in");
    mp_filter_add_pin(f, MP_PIN_OUT, "out");

    struct priv *p = f->priv;
    p->opts = talloc_steal(p, options);

    if (!vfx_load_libraries()) {
        MP_ERR(f, "truehdr: failed to load the VFX libraries -- passthrough\n");
        vfx_report_error(f, "truehdr", "sdk", 0, 0, 0);
        p->failed = true;
        p->failed_warned = true;
    } else {
        p->sdk_rgb10_ok = vfx_sdk_version() >= TRUEHDR_RGB10_MIN_SDK;
    }
    return f;
}

const struct mp_user_filter_entry vf_truehdr = {
    .desc = {
        .name          = "truehdr",
        .description   = "SDR→HDR10 AI up-conversion via NVIDIA VFX SDK TrueHDR",
        .priv_size     = sizeof(OPT_BASE_STRUCT),
        .priv_defaults = &vf_truehdr_opts_def,
        .options       = vf_opts_fields,
    },
    .create = vf_truehdr_create,
};
