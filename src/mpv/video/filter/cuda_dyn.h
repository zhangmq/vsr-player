#pragma once

/*
 * CUDA driver API / NVRTC, loaded at runtime.
 *
 * libmpv must not carry libcuda.so.1 / libnvrtc.so.N in its NEEDED list: the
 * package has to start on machines without an NVIDIA driver (the AI filters
 * then degrade to passthrough, see vfx_report_error(..., "sdk", ...)). The
 * filters still call the plain CUDA entry points; cuda_dyn.c defines those very
 * symbols as forwarders that dlopen() the library on first use and return
 * CUDA_ERROR_NOT_INITIALIZED / NVRTC_ERROR_INTERNAL_ERROR when it is missing.
 *
 * cuda_dyn_probe() reports what was found without needing a CUDA context.
 */

typedef struct CudaDynInfo {
    int cuda_loaded;     ///< libcuda.so.1 opened and the symbols we use resolved
    int nvrtc_loaded;    ///< libnvrtc.so.N opened and the symbols we use resolved
    int driver_version;  ///< cuDriverGetVersion (0 when unavailable)
    int nvrtc_major;     ///< nvrtcVersion (0 when unavailable)
    int nvrtc_minor;
    char error[256];     ///< first dlopen/dlsym failure, human readable
} CudaDynInfo;

/// Loads both libraries (idempotent, thread-safe) and fills @p info when non-null.
/// Returns the value of info->cuda_loaded (non-zero = driver API usable).
int cuda_dyn_probe(CudaDynInfo *info);
