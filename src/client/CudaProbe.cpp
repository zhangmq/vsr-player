#include "CudaProbe.h"

#include <dlfcn.h>

#include <cstdio>
#include <cstring>
#include <vector>

// Minimal CUDA driver API declarations (no cuda.h dependency).
namespace {

typedef int CUresult;                 // CUDA_SUCCESS == 0
typedef int CUdevice;                 // 不透明句柄
struct CUuuid { char bytes[16]; };

constexpr CUresult kCudaSuccess = 0;

struct CudaApi {
    void *lib = nullptr;
    CUresult (*cuInit)(unsigned) = nullptr;
    CUresult (*cuDeviceGetCount)(int *) = nullptr;
    CUresult (*cuDeviceGet)(CUdevice *, int) = nullptr;
    // CUDA 11.4+ 有 cuDeviceGetUuid_v2（MIG 感知）；老驱动只有 cuDeviceGetUuid。
    // 两个都试：能用 v2 就用 v2。
    CUresult (*cuDeviceGetUuid)(CUuuid *, CUdevice) = nullptr;
    CUresult (*cuDeviceGetName)(char *, int, CUdevice) = nullptr;
    CUresult (*cuDeviceGetAttribute)(int *, int, CUdevice) = nullptr;

    bool load() {
        if (lib) return true;
        // 无 NVIDIA 驱动的机器上失败是**正常情况**，不打印。
        lib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!lib) lib = dlopen("libcuda.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib) return false;
        cuInit = (CUresult (*)(unsigned))dlsym(lib, "cuInit");
        cuDeviceGetCount = (CUresult (*)(int *))dlsym(lib, "cuDeviceGetCount");
        cuDeviceGet = (CUresult (*)(CUdevice *, int))dlsym(lib, "cuDeviceGet");
        cuDeviceGetUuid = (CUresult (*)(CUuuid *, CUdevice))dlsym(lib, "cuDeviceGetUuid_v2");
        if (!cuDeviceGetUuid)
            cuDeviceGetUuid = (CUresult (*)(CUuuid *, CUdevice))dlsym(lib, "cuDeviceGetUuid");
        cuDeviceGetName = (CUresult (*)(char *, int, CUdevice))dlsym(lib, "cuDeviceGetName");
        // Optional: used by the VFX preflight to reject pre-Turing GPUs. Older
        // drivers always export it, but keep it optional like the other probes.
        cuDeviceGetAttribute = (CUresult (*)(int *, int, CUdevice))dlsym(lib, "cuDeviceGetAttribute");
        return cuInit && cuDeviceGetCount && cuDeviceGet && cuDeviceGetUuid;
    }
};

std::string hex_uuid(const unsigned char *b) {
    char buf[40];
    snprintf(buf, sizeof(buf),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7],
             b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
    return buf;
}

}  // namespace

CudaProbeResult cuda_probe_for_vulkan_uuid(const uint8_t uuid[16]) {
    CudaProbeResult r;
    CudaApi api;
    if (!api.load()) {
        r.detail = "libcuda not loadable (no NVIDIA driver?)";
        return r;
    }
    CUresult cu = api.cuInit(0);
    if (cu != kCudaSuccess) {
        r.detail = "cuInit failed (" + std::to_string(cu) + ")";
        return r;
    }
    int n = 0;
    if (api.cuDeviceGetCount(&n) != kCudaSuccess || n <= 0) {
        r.detail = "CUDA reports 0 visible devices (CUDA_VISIBLE_DEVICES?)";
        return r;
    }
    r.deviceCount = n;
    r.driverOk = true;

    std::vector<std::string> names;
    for (int i = 0; i < n; i++) {
        CUdevice dev = 0;
        if (api.cuDeviceGet(&dev, i) != kCudaSuccess)
            continue;
        char name[128] = {0};
        if (api.cuDeviceGetName && api.cuDeviceGetName(name, sizeof(name) - 1, dev) != kCudaSuccess)
            name[0] = '\0';
        std::string nm = name[0] ? name : "(unknown)";
        names.push_back(nm);

        CUuuid id{};
        if (api.cuDeviceGetUuid(&id, dev) != kCudaSuccess)
            continue;
        if (memcmp(id.bytes, uuid, 16) == 0) {
            r.matched = true;
            r.matchedIndex = i;
            r.matchedName = nm;
            if (api.cuDeviceGetAttribute) {
                // CUDA driver enum values (cuda.h): COMPUTE_CAPABILITY_MAJOR=75,
                // COMPUTE_CAPABILITY_MINOR=76.
                int major = 0, minor = 0;
                if (api.cuDeviceGetAttribute(&major, 75, dev) == kCudaSuccess &&
                    api.cuDeviceGetAttribute(&minor, 76, dev) == kCudaSuccess) {
                    r.matchedComputeMajor = major;
                    r.matchedComputeMinor = minor;
                }
            }
        }
    }

    std::string list;
    for (size_t i = 0; i < names.size(); i++) {
        if (i) list += ", ";
        list += names[i];
    }
    r.detail = "CUDA sees " + std::to_string(r.deviceCount) + " device(s): " + list;
    if (!r.matched)
        r.detail += " (Vulkan device uuid=" + hex_uuid(uuid) + " is not among them)";
    return r;
}
