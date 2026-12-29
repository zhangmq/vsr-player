/*
 * CUDA driver API / NVRTC, loaded at runtime.
 *
 * Why this file exists: libmpv used to link libcuda/libnvrtc, so libmpv.so.2
 * had NEEDED entries for both and the package refused to load on machines
 * without an NVIDIA driver ("error while loading shared libraries:
 * libcuda.so.1"). Only the VFX filters need those symbols, and only once they
 * actually run, so this translation unit defines the same symbols as
 * forwarders: dlopen() on first use, dlsym() the entry point, and return
 * CUDA_ERROR_NOT_INITIALIZED / NVRTC_ERROR_INTERNAL_ERROR when the library or
 * the symbol is not there. The existing error paths in the filters then report
 * a "sdk" failure and the client disables the VFX panel.
 *
 * The compiler still type-checks every call against the real prototypes in
 * cuda.h/nvrtc.h, and because cuda.h maps the public names to ABI names
 * (cuMemAlloc -> cuMemAlloc_v2, cuCtxCreate -> cuCtxCreate_v4, ...), the
 * definitions below land on exactly the symbols the filter objects reference.
 * Keep the table in sync with `nm -u` on the filter objects: a missing entry is
 * a link error, which is the intended failure mode.
 */

#include <dlfcn.h>
#include <glob.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include <cuda.h>
#include <nvrtc.h>

#include "cuda_dyn.h"

/* Columns: public name (renamed by cuda.h), table field, dlsym name, parameter
 * list (definition), argument list (call). */
#define CU_FUNCS(X)                                                                         \
    X(cuInit, Init, "cuInit", (unsigned int flags), (flags))                                \
    X(cuDeviceGet, DeviceGet, "cuDeviceGet", (CUdevice *dev, int ord), (dev, ord))          \
    X(cuDeviceGetCount, DeviceGetCount, "cuDeviceGetCount", (int *count), (count))          \
    X(cuDeviceGetName, DeviceGetName, "cuDeviceGetName",                                    \
      (char *name, int len, CUdevice dev), (name, len, dev))                                \
    X(cuDeviceGetUuid, DeviceGetUuid, "cuDeviceGetUuid_v2",                                 \
      (CUuuid *uuid, CUdevice dev), (uuid, dev))                                            \
    X(cuDeviceGetAttribute, DeviceGetAttribute, "cuDeviceGetAttribute",                     \
      (int *pi, CUdevice_attribute attrib, CUdevice dev), (pi, attrib, dev))                \
    X(cuCtxCreate, CtxCreate, "cuCtxCreate_v4",                                             \
      (CUcontext *pctx, CUctxCreateParams *params, unsigned int flags, CUdevice dev),       \
      (pctx, params, flags, dev))                                                            \
    X(cuCtxDestroy, CtxDestroy, "cuCtxDestroy_v2", (CUcontext ctx), (ctx))                  \
    X(cuCtxGetDevice, CtxGetDevice, "cuCtxGetDevice", (CUdevice *dev), (dev))               \
    X(cuCtxPushCurrent, CtxPushCurrent, "cuCtxPushCurrent_v2", (CUcontext ctx), (ctx))      \
    X(cuCtxPopCurrent, CtxPopCurrent, "cuCtxPopCurrent_v2", (CUcontext *pctx), (pctx))      \
    X(cuMemAlloc, MemAlloc, "cuMemAlloc_v2",                                                \
      (CUdeviceptr *dptr, size_t bytesize), (dptr, bytesize))                               \
    X(cuMemFree, MemFree, "cuMemFree_v2", (CUdeviceptr dptr), (dptr))                       \
    X(cuMemGetInfo, MemGetInfo, "cuMemGetInfo_v2",                                          \
      (size_t *free, size_t *total), (free, total))                                         \
    X(cuMemcpy2D, Memcpy2D, "cuMemcpy2D_v2", (const CUDA_MEMCPY2D *pCopy), (pCopy))         \
    X(cuMemcpy2DAsync, Memcpy2DAsync, "cuMemcpy2DAsync_v2",                                 \
      (const CUDA_MEMCPY2D *pCopy, CUstream hStream), (pCopy, hStream))                     \
    X(cuMemcpyDtoH, MemcpyDtoH, "cuMemcpyDtoH_v2",                                          \
      (void *dstHost, CUdeviceptr srcDevice, size_t count), (dstHost, srcDevice, count))    \
    X(cuMemcpyHtoD, MemcpyHtoD, "cuMemcpyHtoD_v2",                                          \
      (CUdeviceptr dstDevice, const void *srcHost, size_t count), (dstDevice, srcHost, count)) \
    X(cuStreamCreate, StreamCreate, "cuStreamCreate",                                       \
      (CUstream *phStream, unsigned int flags), (phStream, flags))                          \
    X(cuStreamDestroy, StreamDestroy, "cuStreamDestroy_v2", (CUstream hStream), (hStream))  \
    X(cuStreamSynchronize, StreamSynchronize, "cuStreamSynchronize",                        \
      (CUstream hStream), (hStream))                                                        \
    X(cuModuleLoadData, ModuleLoadData, "cuModuleLoadData",                                 \
      (CUmodule *module, const void *image), (module, image))                               \
    X(cuModuleUnload, ModuleUnload, "cuModuleUnload", (CUmodule hmod), (hmod))              \
    X(cuModuleGetFunction, ModuleGetFunction, "cuModuleGetFunction",                        \
      (CUfunction *hfunc, CUmodule hmod, const char *name), (hfunc, hmod, name))            \
    X(cuLaunchKernel, LaunchKernel, "cuLaunchKernel",                                       \
      (CUfunction f, unsigned int gx, unsigned int gy, unsigned int gz,                     \
       unsigned int bx, unsigned int by, unsigned int bz, unsigned int sharedMemBytes,      \
       CUstream hStream, void **kernelParams, void **extra),                                \
      (f, gx, gy, gz, bx, by, bz, sharedMemBytes, hStream, kernelParams, extra))

#define NVRTC_FUNCS(X)                                                                      \
    X(nvrtcCreateProgram, CreateProgram, "nvrtcCreateProgram",                              \
      (nvrtcProgram *prog, const char *src, const char *name, int numHeaders,               \
       const char *const *headers, const char *const *includeNames),                        \
      (prog, src, name, numHeaders, headers, includeNames))                                 \
    X(nvrtcDestroyProgram, DestroyProgram, "nvrtcDestroyProgram",                           \
      (nvrtcProgram *prog), (prog))                                                         \
    X(nvrtcCompileProgram, CompileProgram, "nvrtcCompileProgram",                           \
      (nvrtcProgram prog, int numOptions, const char *const *options),                      \
      (prog, numOptions, options))                                                          \
    X(nvrtcGetPTXSize, GetPTXSize, "nvrtcGetPTXSize",                                       \
      (nvrtcProgram prog, size_t *ptxSizeRet), (prog, ptxSizeRet))                          \
    X(nvrtcGetPTX, GetPTX, "nvrtcGetPTX", (nvrtcProgram prog, char *ptx), (prog, ptx))      \
    X(nvrtcGetProgramLogSize, GetProgramLogSize, "nvrtcGetProgramLogSize",                  \
      (nvrtcProgram prog, size_t *logSizeRet), (prog, logSizeRet))                          \
    X(nvrtcGetProgramLog, GetProgramLog, "nvrtcGetProgramLog",                              \
      (nvrtcProgram prog, char *log), (prog, log))

struct cuda_api {
#define CU_FIELD(name, field, sym, params, args) CUresult(CUDAAPI * field) params;
    CU_FUNCS(CU_FIELD)
#undef CU_FIELD
};

struct nvrtc_api {
#define NVRTC_FIELD(name, field, sym, params, args) nvrtcResult (*field) params;
    NVRTC_FUNCS(NVRTC_FIELD)
#undef NVRTC_FIELD
    const char *(*GetErrorString)(nvrtcResult result);
};

static struct cuda_api g_cu;
static struct nvrtc_api g_nvrtc;
static void *g_cuda_lib;
static void *g_nvrtc_lib;
static pthread_once_t g_cuda_once = PTHREAD_ONCE_INIT;
static pthread_once_t g_nvrtc_once = PTHREAD_ONCE_INIT;
static char g_err[256];

static void set_err(const char *fmt, const char *arg)
{
    if (g_err[0])
        return;
    snprintf(g_err, sizeof(g_err), fmt, arg);
}

static void load_cuda(void)
{
    /* Report the canonical soname's error: the unversioned fallback usually fails
     * with the same message, but when only "libcuda.so" is absent the two differ and
     * the versioned one is what users should look for. */
    char first_err[200] = "";
    g_cuda_lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!g_cuda_lib) {
        const char *e = dlerror();
        if (e)
            snprintf(first_err, sizeof(first_err), "%s", e);
        g_cuda_lib = dlopen("libcuda.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_cuda_lib) {
            const char *e2 = dlerror();
            set_err("libcuda: %s", first_err[0] ? first_err : (e2 ? e2 : "not found"));
            fprintf(stderr, "cuda-dyn: %s\n", g_err);
            return;
        }
    }

#define CU_LOAD(name, field, sym, params, args)                     \
    *(void **)(&g_cu.field) = dlsym(g_cuda_lib, sym);                \
    if (!g_cu.field)                                                \
        set_err("libcuda: missing symbol %s", sym);
    CU_FUNCS(CU_LOAD)
#undef CU_LOAD

    if (g_err[0]) {
        fprintf(stderr, "cuda-dyn: %s\n", g_err);
        return;
    }

    typedef CUresult(CUDAAPI * drv_version_fn)(int *);
    drv_version_fn drv_version = NULL;
    *(void **)(&drv_version) = dlsym(g_cuda_lib, "cuDriverGetVersion");

    int version = 0, devices = -1;
    if (drv_version)
        drv_version(&version);
    /* cuInit is required before any device query; it is idempotent, and the
     * filters call it themselves anyway. Report it here because "driver
     * present but no usable device" is exactly the case users need to see. */
    CUresult init = g_cu.Init(0);
    if (init == CUDA_SUCCESS && g_cu.DeviceGetCount(&devices) != CUDA_SUCCESS)
        devices = -1;
    fprintf(stderr, "cuda-dyn: libcuda loaded (driver API %d.%d, cuInit=%d, %d device%s)\n",
            version / 1000, (version % 1000) / 10, (int)init, devices,
            devices == 1 ? "" : "s");
}

static void load_nvrtc(void)
{
    char first_err[200] = "";
    g_nvrtc_lib = dlopen("libnvrtc.so.13", RTLD_NOW | RTLD_LOCAL);
    if (!g_nvrtc_lib) {
        const char *e = dlerror();
        if (e)
            snprintf(first_err, sizeof(first_err), "%s", e);
        g_nvrtc_lib = dlopen("libnvrtc.so", RTLD_NOW | RTLD_LOCAL);
        if (!g_nvrtc_lib) {
            const char *e2 = dlerror();
            set_err("libnvrtc: %s", first_err[0] ? first_err : (e2 ? e2 : "not found"));
            fprintf(stderr, "cuda-dyn: %s\n", g_err);
            return;
        }
    }

    /* libnvrtc dlopen()s libnvrtc-builtins.so.<abi> itself. Its own directory
     * is not necessarily in the loader search path (a source build points at
     * the CUDA toolkit via libmpv's RPATH only). Preload the sibling builtins
     * from wherever libnvrtc was loaded from, with RTLD_GLOBAL, so that its
     * later dlopen() by name reuses the already-loaded object. */
    {
        Dl_info info;
        void *probe = dlsym(g_nvrtc_lib, "nvrtcVersion");
        if (probe && dladdr(probe, &info) && info.dli_fname) {
            char dir[PATH_MAX];
            if (snprintf(dir, sizeof(dir), "%s", info.dli_fname) < (int)sizeof(dir)) {
                char *slash = strrchr(dir, '/');
                if (slash) {
                    *slash = '\0';
                    char pattern[PATH_MAX];
                    if (snprintf(pattern, sizeof(pattern),
                                 "%s/libnvrtc-builtins.so.*", dir) < (int)sizeof(pattern)) {
                        glob_t g;
                        if (glob(pattern, 0, NULL, &g) == 0) {
                            const char *best = NULL;
                            size_t best_len = 0;
                            for (size_t i = 0; i < g.gl_pathc; i++) {
                                const char *p = g.gl_pathv[i];
                                const char *base = strrchr(p, '/');
                                base = base ? base + 1 : p;
                                size_t len = strlen(base);
                                if (!best || len < best_len) {
                                    best = p;
                                    best_len = len;
                                }
                            }
                            if (best)
                                (void)dlopen(best, RTLD_NOW | RTLD_GLOBAL);
                            globfree(&g);
                        }
                    }
                }
            }
        }
    }

#define NVRTC_LOAD(name, field, sym, params, args)                  \
    *(void **)(&g_nvrtc.field) = dlsym(g_nvrtc_lib, sym);            \
    if (!g_nvrtc.field)                                             \
        set_err("libnvrtc: missing symbol %s", sym);
    NVRTC_FUNCS(NVRTC_LOAD)
#undef NVRTC_LOAD

    *(void **)(&g_nvrtc.GetErrorString) = dlsym(g_nvrtc_lib, "nvrtcGetErrorString");
    if (!g_nvrtc.GetErrorString)
        set_err("libnvrtc: missing symbol %s", "nvrtcGetErrorString");

    if (g_err[0]) {
        fprintf(stderr, "cuda-dyn: %s\n", g_err);
        return;
    }

    typedef nvrtcResult (*nvrtc_version_fn)(int *, int *);
    nvrtc_version_fn nvrtc_version = NULL;
    *(void **)(&nvrtc_version) = dlsym(g_nvrtc_lib, "nvrtcVersion");

    int major = 0, minor = 0;
    if (nvrtc_version)
        nvrtc_version(&major, &minor);
    fprintf(stderr, "cuda-dyn: libnvrtc loaded (%d.%d)\n", major, minor);
}

int cuda_dyn_probe(CudaDynInfo *info)
{
    CudaDynInfo local;
    memset(&local, 0, sizeof(local));

    pthread_once(&g_cuda_once, load_cuda);
    pthread_once(&g_nvrtc_once, load_nvrtc);

    local.cuda_loaded = g_cuda_lib && g_cu.Init && g_cu.DeviceGetCount;
    local.nvrtc_loaded = g_nvrtc_lib && g_nvrtc.CreateProgram && g_nvrtc.CompileProgram;
    snprintf(local.error, sizeof(local.error), "%s", g_err);

    if (local.cuda_loaded) {
        typedef CUresult(CUDAAPI * drv_version_fn)(int *);
        drv_version_fn drv_version = NULL;
        *(void **)(&drv_version) = dlsym(g_cuda_lib, "cuDriverGetVersion");
        if (drv_version)
            drv_version(&local.driver_version);
    }
    if (local.nvrtc_loaded) {
        typedef nvrtcResult (*nvrtc_version_fn)(int *, int *);
        nvrtc_version_fn nvrtc_version = NULL;
        *(void **)(&nvrtc_version) = dlsym(g_nvrtc_lib, "nvrtcVersion");
        if (nvrtc_version)
            nvrtc_version(&local.nvrtc_major, &local.nvrtc_minor);
    }

    if (info)
        *info = local;
    return local.cuda_loaded;
}

/* The forwarders. Each one pays one pthread_once() (fast path after init) and
 * one indirect call; the filters call these a few times per frame at most. */

#define CU_FWD(name, field, sym, params, args)      \
    CUresult CUDAAPI name params                    \
    {                                               \
        pthread_once(&g_cuda_once, load_cuda);      \
        if (!g_cu.field)                            \
            return CUDA_ERROR_NOT_INITIALIZED;      \
        return g_cu.field args;                     \
    }
CU_FUNCS(CU_FWD)
#undef CU_FWD

#define NVRTC_FWD(name, field, sym, params, args)   \
    nvrtcResult name params                         \
    {                                               \
        pthread_once(&g_nvrtc_once, load_nvrtc);    \
        if (!g_nvrtc.field)                         \
            return NVRTC_ERROR_INTERNAL_ERROR;      \
        return g_nvrtc.field args;                  \
    }
NVRTC_FUNCS(NVRTC_FWD)
#undef NVRTC_FWD

const char *nvrtcGetErrorString(nvrtcResult result)
{
    pthread_once(&g_nvrtc_once, load_nvrtc);
    if (!g_nvrtc.GetErrorString)
        return "nvrtc unavailable";
    return g_nvrtc.GetErrorString(result);
}
