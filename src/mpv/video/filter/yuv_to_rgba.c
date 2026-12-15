// yuv_to_rgba.c — CUDA YUV(NV12/P010/P016)→chunky U8 RGBA via NVRTC
// Parameterized color matrix + range, compiled into kernel as #defines.
//
// Dolby Vision (profile 5/8) needs more than a matrix: the RPU carries a
// per-frame piecewise reshape (polynomial or MMR) plus the YCC→RGB and
// LMS→RGB matrices. libplacebo implements that only as a GPU shader, so the
// math is ported here from its shader (src/shaders/colorspace.c:
// pl_shader_dovi_reshape + the PL_COLOR_SYSTEM_DOLBYVISION decode branch) and
// runs in the same CUDA pass as the ordinary matrix conversion.

#include "yuv_to_rgba.h"

#include <cuda.h>
#include <nvrtc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ── Dolby Vision kernel-side data ──────────────────────────────────────
// Mirrored verbatim in kDoviStructSrc below; the two definitions must stay
// field-for-field identical (same types, same order) — see the static
// asserts after the struct.
struct dovi_comp {
    unsigned int num_pivots;
    float pivots[9];
    unsigned int method[8];
    float poly[8][3];
    unsigned int mmr_order[8];
    float mmr_const[8];
    float mmr[8][3][7];
};

struct dovi_kernel_data {
    float nonlinear[3][3];  // RPU ycc_to_rgb
    float coff[3];          // -nonlinear * nonlinear_offset
    float lms2rgb[3][3];    // fixed BT.2020 HPE inverse * RPU rgb_to_lms
    struct dovi_comp comp[3];
};

// Layout the kernel also relies on (mirrored in kDoviStructSrc): 4 + 36 + 32
// + 96 + 32 + 32 + 672 = 904 bytes per component, no padding in between.
_Static_assert(sizeof(struct dovi_comp) == 904, "dovi_comp layout drift");
_Static_assert(sizeof(struct dovi_kernel_data) == 36 + 12 + 36 + 3 * 904,
               "dovi_kernel_data layout drift");

static const char *kDoviStructSrc =
"typedef struct {\n"
"    unsigned int num_pivots;\n"
"    float pivots[9];\n"
"    unsigned int method[8];\n"
"    float poly[8][3];\n"
"    unsigned int mmr_order[8];\n"
"    float mmr_const[8];\n"
"    float mmr[8][3][7];\n"
"} DoviComp;\n"
"typedef struct {\n"
"    float nonlinear[3][3];\n"
"    float coff[3];\n"
"    float lms2rgb[3][3];\n"
"    DoviComp comp[3];\n"
"} DoviData;\n"
"__device__ float dv_pq_eotf(float x) {\n"
"    x = powf(fminf(fmaxf(x, 0.0f), 1.0f), 1.0f / 78.84375f);\n"
"    x = fmaxf(x - 0.8359375f, 0.0f) / (18.8515625f - 18.6875f * x);\n"
"    return powf(x, 1.0f / 0.1593017578125f);\n"
"}\n"
"__device__ float dv_pq_inv(float x) {\n"
"    x = powf(fmaxf(x, 0.0f), 0.1593017578125f);\n"
"    x = (0.8359375f + 18.8515625f * x) / (1.0f + 18.6875f * x);\n"
"    return powf(x, 78.84375f);\n"
"}\n";

static const char *kKernelSrc =
"extern \"C\" __global__ void yuv_to_rgb_kernel(\n"
"    const unsigned char* __restrict__ y_plane,\n"
"    int y_pitch,\n"
"    const unsigned char* __restrict__ uv_plane,\n"
"    int uv_pitch,\n"
"    unsigned char* __restrict__ rgba_output,\n"
"    int rgba_pitch,\n"
"    int width,\n"
"    int height)\n"
"{\n"
"    int x = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int y = blockIdx.y * blockDim.y + threadIdx.y;\n"
"    if (x >= width || y >= height) return;\n"
"\n"
"    float Y, U, V;\n"
"    if (BIT_DEPTH <= 8) {\n"
"        Y = (float)y_plane[y * y_pitch + x];\n"
"    } else {\n"
"        const unsigned short* y16 = (const unsigned short*)y_plane;\n"
"        Y = (float)y16[y * y_pitch / 2 + x];\n"
"    }\n"
"\n"
"    int uv_x = x & ~1;\n"
"    int uv_y = y / 2;\n"
"    if (BIT_DEPTH <= 8) {\n"
"        U = (float)uv_plane[uv_y * uv_pitch + uv_x];\n"
"        V = (float)uv_plane[uv_y * uv_pitch + uv_x + 1];\n"
"    } else {\n"
"        const unsigned short* uv16 = (const unsigned short*)uv_plane;\n"
"        int idx = uv_y * (uv_pitch / 2) + uv_x;\n"
"        U = (float)uv16[idx];\n"
"        V = (float)uv16[idx + 1];\n"
"    }\n"
"\n"
"    // BIT_DEPTH = 样本存储位（mpv imgfmt_desc.bpp[0]）。\n"
"    // P010/P016（16）：10bit 数据 MSB 对齐（低 6 位清 0，见 mpv\n"
"    // img_format.c：P010 has the lower 6 bits cleared to 0）——\n"
"    // 值域必须按 16bit 满幅（65535），10bit 的 limited 值\n"
"    // （64/512/1023）左对齐后为 4096/32768/65472。按 10bit 右对齐\n"
"    // 归一化会把左对齐值放大 64 倍 → 饱和 → 品红。\n"
"    float y_max = (BIT_DEPTH <= 8) ? 255.0f\n"
"                 : (BIT_DEPTH >= 16) ? 65535.0f : 1023.0f;\n"
"    float uv_max = y_max;\n"
"\n"
"    if (YUV_RANGE_LIMITED) {\n"
"        // limited（TV）码域跨度：luma 16..235、chroma 16..240（8-bit 基准），\n"
"        // 其他位深按同一比例——10-bit packed ×4、P010/P016（16bit 存储、\n"
"        // 10bit 数据 MSB 对齐）×64。\n"
"        // ⚠ 不能用 y_max - y_min（8bit 239 / P010 61439）：那会把白位只送到\n"
"        // 满幅的 91.6%（实测：8bit 白 → 234/255，P010 白 → 934/1023）。\n"
"        // 口径 = libplacebo（src/colorspace.c limited 分支：scale =\n"
"        // 2^bits/(2^bits-1)，ymax=235/256*scale、ymin=16/256*scale、\n"
"        // cmax=240/256*scale、cmid=128/256*scale）= ffmpeg swscale 的\n"
"        // (Y-16)*255/219。实测对账见 build/scratch/range/（合成彩条：内核 vs\n"
"        // libplacebo 公式 vs ffmpeg swscale，限幅内逐通道 ≤1 LSB）。\n"
"        float y_min   = (BIT_DEPTH <= 8) ? 16.0f\n"
"                       : (BIT_DEPTH >= 16) ? 4096.0f : 64.0f;\n"
"        float y_span  = (BIT_DEPTH <= 8) ? 219.0f\n"
"                       : (BIT_DEPTH >= 16) ? 56064.0f : 876.0f;\n"
"        float uv_mid  = (BIT_DEPTH <= 8) ? 128.0f\n"
"                       : (BIT_DEPTH >= 16) ? 32768.0f : 512.0f;\n"
"        float uv_span = (BIT_DEPTH <= 8) ? 224.0f\n"
"                       : (BIT_DEPTH >= 16) ? 57344.0f : 896.0f;\n"
"        Y = (Y - y_min) / y_span;\n"
"        U = (U - uv_mid) / uv_span;\n"
"        V = (V - uv_mid) / uv_span;\n"
"    } else {\n"
"        Y = Y / y_max;\n"
"        U = U / uv_max - 0.5f;\n"
"        V = V / uv_max - 0.5f;\n"
"    }\n"
"\n"
"    float r = __saturatef(Y + K_RV * V);\n"
"    float g = __saturatef(Y - K_GU * U - K_GV * V);\n"
"    float b = __saturatef(Y + K_BU * U);\n"
"\n"
"    int out_idx = y * rgba_pitch + x * 4;\n"
"#if OUT_BITS == 10\n"
"    // 打包 RGB10A2（小端 u32）：R bit0-9 / G bit10-19 / B bit20-29 / A bit30-31。\n"
"    // 与 mpv IMGFMT_X2RGB10、VK_FORMAT_A2B10G10R10_UNORM_PACK32 同位序\n"
"    //（实测依据见 yuv_to_rgba.h 的 VFX_BITS_10 注释）。\n"
"    unsigned int r10 = (unsigned int)(r * 1023.0f + 0.5f);\n"
"    unsigned int g10 = (unsigned int)(g * 1023.0f + 0.5f);\n"
"    unsigned int b10 = (unsigned int)(b * 1023.0f + 0.5f);\n"
"    *(unsigned int *)(rgba_output + out_idx) =\n"
"        r10 | (g10 << 10) | (b10 << 20) | (3u << 30);\n"
"#else\n"
"    rgba_output[out_idx + 0] = (unsigned char)(r * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 1] = (unsigned char)(g * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 2] = (unsigned char)(b * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 3] = 255;\n"
"#endif\n"
"}\n";

// The Dolby Vision kernel: same planes/geometry as the classic one, plus the
// per-frame RPU data by value. Normalisation keeps the raw codes (chroma
// centred at 0.5) because the RPU matrix and its offset do the level/centre
// handling themselves — subtracting 0.5 here would double-apply it.
static const char *kDoviKernelSrc =
"extern \"C\" __global__ void yuv_to_rgb_dovi_kernel(\n"
"    const unsigned char* __restrict__ y_plane,\n"
"    int y_pitch,\n"
"    const unsigned char* __restrict__ uv_plane,\n"
"    int uv_pitch,\n"
"    unsigned char* __restrict__ rgba_output,\n"
"    int rgba_pitch,\n"
"    int width,\n"
"    int height,\n"
"    DoviData dv)\n"
"{\n"
"    int x = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int y = blockIdx.y * blockDim.y + threadIdx.y;\n"
"    if (x >= width || y >= height) return;\n"
"\n"
"    float Y, U, V;\n"
"    if (BIT_DEPTH <= 8) {\n"
"        Y = (float)y_plane[y * y_pitch + x];\n"
"    } else {\n"
"        const unsigned short* y16 = (const unsigned short*)y_plane;\n"
"        Y = (float)y16[y * y_pitch / 2 + x];\n"
"    }\n"
"    int uv_x = x & ~1;\n"
"    int uv_y = y / 2;\n"
"    if (BIT_DEPTH <= 8) {\n"
"        U = (float)uv_plane[uv_y * uv_pitch + uv_x];\n"
"        V = (float)uv_plane[uv_y * uv_pitch + uv_x + 1];\n"
"    } else {\n"
"        const unsigned short* uv16 = (const unsigned short*)uv_plane;\n"
"        int idx = uv_y * (uv_pitch / 2) + uv_x;\n"
"        U = (float)uv16[idx];\n"
"        V = (float)uv16[idx + 1];\n"
"    }\n"
"    float vmax = (BIT_DEPTH <= 8) ? 255.0f\n"
"                : (BIT_DEPTH >= 16) ? 65535.0f : 1023.0f;\n"
"    float s[3];\n"
"    s[0] = Y / vmax; s[1] = U / vmax; s[2] = V / vmax;\n"
"\n"
"    float cs[3];\n"
"    for (int c = 0; c < 3; c++) {\n"
"        int np = (int)dv.comp[c].num_pivots;\n"
"        float lo = np ? dv.comp[c].pivots[0] : 0.0f;\n"
"        float hi = np ? dv.comp[c].pivots[np - 1] : 1.0f;\n"
"        cs[c] = fminf(fmaxf(s[c], lo), hi);\n"
"    }\n"
"\n"
"    float out[3];\n"
"    for (int c = 0; c < 3; c++) {\n"
"        int np = (int)dv.comp[c].num_pivots;\n"
"        if (np < 2) { out[c] = fminf(fmaxf(cs[c], 0.0f), 1.0f); continue; }\n"
"        int seg = 0;\n"
"        for (int i = 1; i < np - 1; i++)\n"
"            if (cs[c] >= dv.comp[c].pivots[i]) seg = i;\n"
"        float r;\n"
"        if (dv.comp[c].method[seg] == 0) {\n"
"            const float* p = dv.comp[c].poly[seg];\n"
"            r = (p[2] * cs[c] + p[1]) * cs[c] + p[0];\n"
"        } else {\n"
"            const float* m0 = dv.comp[c].mmr[seg][0];\n"
"            float sx = cs[0], sy = cs[1], sz = cs[2];\n"
"            float X0 = sx * sy, X1 = sx * sz, X2 = sy * sz, X3 = sx * sy * sz;\n"
"            r = dv.comp[c].mmr_const[seg];\n"
"            r += m0[0] * sx + m0[1] * sy + m0[2] * sz;\n"
"            r += m0[3] * X0 + m0[4] * X1 + m0[5] * X2 + m0[6] * X3;\n"
"            if ((int)dv.comp[c].mmr_order[seg] >= 2) {\n"
"                const float* m1 = dv.comp[c].mmr[seg][1];\n"
"                float sx2 = sx * sx, sy2 = sy * sy, sz2 = sz * sz;\n"
"                float Y0 = X0 * X0, Y1 = X1 * X1, Y2 = X2 * X2, Y3 = X3 * X3;\n"
"                r += m1[0] * sx2 + m1[1] * sy2 + m1[2] * sz2;\n"
"                r += m1[3] * Y0 + m1[4] * Y1 + m1[5] * Y2 + m1[6] * Y3;\n"
"                if ((int)dv.comp[c].mmr_order[seg] >= 3) {\n"
"                    const float* m2 = dv.comp[c].mmr[seg][2];\n"
"                    r += m2[0] * sx2 * sx + m2[1] * sy2 * sy + m2[2] * sz2 * sz;\n"
"                    r += m2[3] * Y0 * X0 + m2[4] * Y1 * X1\n"
"                       + m2[5] * Y2 * X2 + m2[6] * Y3 * X3;\n"
"                }\n"
"            }\n"
"        }\n"
"        out[c] = fminf(fmaxf(r, 0.0f), 1.0f);\n"
"    }\n"
"\n"
"    float rgb[3];\n"
"    for (int i = 0; i < 3; i++)\n"
"        rgb[i] = dv.nonlinear[i][0] * out[0] + dv.nonlinear[i][1] * out[1]\n"
"               + dv.nonlinear[i][2] * out[2] + dv.coff[i];\n"
"    float lin[3];\n"
"    for (int i = 0; i < 3; i++) lin[i] = dv_pq_eotf(rgb[i]);\n"
"    float lms[3];\n"
"    for (int i = 0; i < 3; i++)\n"
"        lms[i] = dv.lms2rgb[i][0] * lin[0] + dv.lms2rgb[i][1] * lin[1]\n"
"               + dv.lms2rgb[i][2] * lin[2];\n"
"    float o[3];\n"
"    for (int i = 0; i < 3; i++)\n"
"        o[i] = fminf(fmaxf(dv_pq_inv(lms[i]), 0.0f), 1.0f);\n"
"\n"
"    int out_idx = y * rgba_pitch + x * 4;\n"
"#if OUT_BITS == 10\n"
"    unsigned int r10 = (unsigned int)(o[0] * 1023.0f + 0.5f);\n"
"    unsigned int g10 = (unsigned int)(o[1] * 1023.0f + 0.5f);\n"
"    unsigned int b10 = (unsigned int)(o[2] * 1023.0f + 0.5f);\n"
"    *(unsigned int *)(rgba_output + out_idx) =\n"
"        r10 | (g10 << 10) | (b10 << 20) | (3u << 30);\n"
"#else\n"
"    rgba_output[out_idx + 0] = (unsigned char)(o[0] * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 1] = (unsigned char)(o[1] * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 2] = (unsigned char)(o[2] * 255.0f + 0.5f);\n"
"    rgba_output[out_idx + 3] = 255;\n"
"#endif\n"
"}\n";

// Fixed BT.2020-referred HPE LMS -> RGB inverse, hard-coded in libplacebo's
// Dolby Vision decode branch (src/shaders/colorspace.c).
static const float kLms2rgbFixed[3][3] = {
    { 3.064396767855625f,  -2.165961226711146f,    0.1015574148869036f  },
    { -0.65613130540261551f, 1.7855694129834121f, -0.12943951030147041f },
    { 0.017360633500538487f, -0.047244531564539943f, 1.0298894699757705f },
};

static void build_dovi_data(struct dovi_kernel_data *d,
                            const struct pl_dovi_metadata *m)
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

// ── Matrix coefficient helpers ─────────────────────────────────────────

static void get_matrix_defines(enum yuv_matrix m,
                                const char **k_rv, const char **k_gu,
                                const char **k_gv, const char **k_bu)
{
    // Kr + Kg + Kb = 1.0 for all matrices, coefficients pre-computed:
    // K_RV = 2*(1-Kr), K_GU = 2*(1-Kb)*Kb/Kg, K_GV = 2*(1-Kr)*Kr/Kg, K_BU = 2*(1-Kb)
    static const char *rv_601 = "1.402f",  *gu_601 = "0.34414f";
    static const char *gv_601 = "0.71414f", *bu_601 = "1.772f";
    static const char *rv_709 = "1.5748f",  *gu_709 = "0.18732f";
    static const char *gv_709 = "0.46812f", *bu_709 = "1.8556f";
    static const char *rv_2020 = "1.4746f",  *gu_2020 = "0.16455f";
    static const char *gv_2020 = "0.57135f", *bu_2020 = "1.8814f";

    switch (m) {
    case YUV_MATRIX_BT709:
        *k_rv = rv_709; *k_gu = gu_709; *k_gv = gv_709; *k_bu = bu_709; break;
    case YUV_MATRIX_BT2020:
        *k_rv = rv_2020; *k_gu = gu_2020; *k_gv = gv_2020; *k_bu = bu_2020; break;
    default:
        *k_rv = rv_601; *k_gu = gu_601; *k_gv = gv_601; *k_bu = bu_601; break;
    }
}

// ── Init ───────────────────────────────────────────────────────────────

bool yuv_to_rgba_init(struct yuv_to_rgba *c, int bit_depth,
                       enum yuv_matrix matrix, enum yuv_range range,
                       int out_bits)
{
    if (c->ready) return true;

    size_t src_len = strlen(kDoviStructSrc) + strlen(kKernelSrc) +
                     strlen(kDoviKernelSrc) + 1;
    char *src = malloc(src_len);
    if (!src) {
        fprintf(stderr, "yuv_to_rgba: out of memory building the kernel source\n");
        return false;
    }
    snprintf(src, src_len, "%s%s%s", kDoviStructSrc, kKernelSrc, kDoviKernelSrc);

    nvrtcProgram prog;
    nvrtcResult res = nvrtcCreateProgram(&prog, src,
                                         "yuv_to_rgb_kernel", 0, NULL, NULL);
    free(src);
    if (res != NVRTC_SUCCESS) {
        fprintf(stderr, "yuv_to_rgba: nvrtcCreateProgram failed: %s\n",
                nvrtcGetErrorString(res));
        return false;
    }

    int major = 0, minor = 0;
    CUdevice dev;
    cuCtxGetDevice(&dev);
    cuDeviceGetAttribute(&major, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MAJOR, dev);
    cuDeviceGetAttribute(&minor, CU_DEVICE_ATTRIBUTE_COMPUTE_CAPABILITY_MINOR, dev);

    char arch[32];
    snprintf(arch, sizeof(arch), "--gpu-architecture=compute_%d%d", major, minor);

    const char *k_rv, *k_gu, *k_gv, *k_bu;
    get_matrix_defines(matrix, &k_rv, &k_gu, &k_gv, &k_bu);

    char bd_str[32], range_str[32], ob_str[32];
    snprintf(bd_str, sizeof(bd_str), "-DBIT_DEPTH=%d", bit_depth);
    snprintf(range_str, sizeof(range_str), "-DYUV_RANGE_LIMITED=%d",
             range == YUV_RANGE_LIMITED ? 1 : 0);
    snprintf(ob_str, sizeof(ob_str), "-DOUT_BITS=%d",
             out_bits == VFX_BITS_10 ? 10 : 8);

    char krv_str[64], kgu_str[64], kgv_str[64], kbu_str[64];
    snprintf(krv_str, sizeof(krv_str), "-DK_RV=%s", k_rv);
    snprintf(kgu_str, sizeof(kgu_str), "-DK_GU=%s", k_gu);
    snprintf(kgv_str, sizeof(kgv_str), "-DK_GV=%s", k_gv);
    snprintf(kbu_str, sizeof(kbu_str), "-DK_BU=%s", k_bu);

    const char *opts[] = {arch, "--use_fast_math",
                          bd_str, range_str, ob_str,
                          krv_str, kgu_str, kgv_str, kbu_str};
    int nopts = 9;

    res = nvrtcCompileProgram(prog, nopts, opts);
    if (res != NVRTC_SUCCESS) {
        size_t log_size;
        nvrtcGetProgramLogSize(prog, &log_size);
        char *log = (char *)malloc(log_size);
        nvrtcGetProgramLog(prog, log);
        fprintf(stderr, "yuv_to_rgba: NVRTC compile failed:\n%s\n", log);
        free(log);
        nvrtcDestroyProgram(&prog);
        return false;
    }

    size_t ptx_size;
    nvrtcGetPTXSize(prog, &ptx_size);
    char *ptx = (char *)malloc(ptx_size);
    nvrtcGetPTX(prog, ptx);
    nvrtcDestroyProgram(&prog);

    CUresult cu_res = cuModuleLoadData(&c->module, ptx);
    free(ptx);
    if (cu_res != CUDA_SUCCESS) {
        fprintf(stderr, "yuv_to_rgba: cuModuleLoadData failed (%d)\n", cu_res);
        return false;
    }

    cu_res = cuModuleGetFunction(&c->kernel, c->module, "yuv_to_rgb_kernel");
    if (cu_res != CUDA_SUCCESS) {
        fprintf(stderr, "yuv_to_rgba: cuModuleGetFunction failed (%d)\n", cu_res);
        return false;
    }
    // The Dolby Vision kernel lives in the same module; a failure here only
    // disables DV playback (a plain conversion is still available), so it is
    // reported but not fatal.
    cu_res = cuModuleGetFunction(&c->kernel_dovi, c->module,
                                 "yuv_to_rgb_dovi_kernel");
    if (cu_res != CUDA_SUCCESS) {
        fprintf(stderr, "yuv_to_rgba: no Dolby Vision kernel (%d)\n", cu_res);
        c->kernel_dovi = NULL;
    }

    fprintf(stderr, "yuv_to_rgba: kernel compiled (sm_%d%d, bd=%d, out=%d-bit)\n",
            major, minor, bit_depth, out_bits == VFX_BITS_10 ? 10 : 8);
    c->ready = true;
    return true;
}

// ── Convert ────────────────────────────────────────────────────────────

bool yuv_to_rgba_convert(struct yuv_to_rgba *c,
                          void *y_plane,   int y_pitch,
                          void *uv_plane,  int uv_pitch,
                          int width, int height,
                          void *rgba_output, int rgba_pitch,
                          CUstream stream,
                          const struct pl_dovi_metadata *dovi)
{
    if (!c->ready) return false;

    int block_x = 16, block_y = 16;
    int grid_x = (width  + block_x - 1) / block_x;
    int grid_y = (height + block_y - 1) / block_y;

    if (dovi && c->kernel_dovi) {
        struct dovi_kernel_data dv;
        build_dovi_data(&dv, dovi);
        void *dargs[] = {
            &y_plane, &y_pitch,
            &uv_plane, &uv_pitch,
            &rgba_output, &rgba_pitch,
            &width, &height,
            &dv,
        };
        CUresult res = cuLaunchKernel(c->kernel_dovi,
            grid_x, grid_y, 1,
            block_x, block_y, 1,
            0, stream, dargs, NULL);
        if (res != CUDA_SUCCESS) {
            fprintf(stderr, "yuv_to_rgba: dovi cuLaunchKernel failed (%d)\n", res);
            return false;
        }
        return true;
    }

    void *args[] = {
        &y_plane, &y_pitch,
        &uv_plane, &uv_pitch,
        &rgba_output, &rgba_pitch,
        &width, &height
    };

    CUresult res = cuLaunchKernel(c->kernel,
        grid_x, grid_y, 1,
        block_x, block_y, 1,
        0, stream, args, NULL);

    if (res != CUDA_SUCCESS) {
        fprintf(stderr, "yuv_to_rgba: cuLaunchKernel failed (%d)\n", res);
        return false;
    }
    return true;
}

// ── Destroy ────────────────────────────────────────────────────────────

void yuv_to_rgba_destroy(struct yuv_to_rgba *c)
{
    if (c->module) {
        cuModuleUnload(c->module);
        c->module = NULL;
        c->kernel = NULL;
        c->kernel_dovi = NULL;
    }
    c->ready = false;
}
