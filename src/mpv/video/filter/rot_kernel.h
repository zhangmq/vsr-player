// rot_kernel.h — shared CUDA rotation kernel source for vf_rot / vf_vfg.
//
// The kernels use element pitches (bytes divided by element size), not byte
// pitches.  mode: 1 = clockwise 90°, 2 = counter-clockwise 90°, 3 = 180°.
#pragma once

static const char *kRotKernelSrc =
"extern \"C\" __global__ void rot_u8(const unsigned char *__restrict__ s, int sp,\n"
"    unsigned char *__restrict__ d, int dp, int sw, int sh, int dw, int dh, int mode)\n"
"{\n"
"    int x = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int y = blockIdx.y * blockDim.y + threadIdx.y;\n"
"    if (x >= dw || y >= dh) return;\n"
"    int sx, sy;\n"
"    if (mode == 1)      { sx = y;         sy = sh - 1 - x; }\n"
"    else if (mode == 2) { sx = sw - 1 - y; sy = x; }\n"
"    else                { sx = sw - 1 - x; sy = sh - 1 - y; }\n"
"    d[(long)y * dp + x] = s[(long)sy * sp + sx];\n"
"}\n"
"extern \"C\" __global__ void rot_u16(const unsigned short *__restrict__ s, int sp,\n"
"    unsigned short *__restrict__ d, int dp, int sw, int sh, int dw, int dh, int mode)\n"
"{\n"
"    int x = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int y = blockIdx.y * blockDim.y + threadIdx.y;\n"
"    if (x >= dw || y >= dh) return;\n"
"    int sx, sy;\n"
"    if (mode == 1)      { sx = y;         sy = sh - 1 - x; }\n"
"    else if (mode == 2) { sx = sw - 1 - y; sy = x; }\n"
"    else                { sx = sw - 1 - x; sy = sh - 1 - y; }\n"
"    d[(long)y * dp + x] = s[(long)sy * sp + sx];\n"
"}\n"
"extern \"C\" __global__ void rot_u32(const unsigned int *__restrict__ s, int sp,\n"
"    unsigned int *__restrict__ d, int dp, int sw, int sh, int dw, int dh, int mode)\n"
"{\n"
"    int x = blockIdx.x * blockDim.x + threadIdx.x;\n"
"    int y = blockIdx.y * blockDim.y + threadIdx.y;\n"
"    if (x >= dw || y >= dh) return;\n"
"    int sx, sy;\n"
"    if (mode == 1)      { sx = y;         sy = sh - 1 - x; }\n"
"    else if (mode == 2) { sx = sw - 1 - y; sy = x; }\n"
"    else                { sx = sw - 1 - x; sy = sh - 1 - y; }\n"
"    d[(long)y * dp + x] = s[(long)sy * sp + sx];\n"
"}\n";
