#include "HwDecodeCaps.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QString>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <vector>

namespace {

// ── VAAPI ────────────────────────────────────────────────────────────────
//
// libva is loaded at runtime: the client has no build-time VAAPI dependency
// and machines without VAAPI (or a DRM render node) simply skip this probe.

constexpr int kVaProfileH264Main = 6;
constexpr int kVaProfileH264High = 7;
constexpr int kVaProfileH264ConstrainedBaseline = 13;
constexpr int kVaProfileHEVCMain = 17;
constexpr int kVaProfileHEVCMain10 = 18;
constexpr int kVaProfileVP9Profile0 = 19;
constexpr int kVaProfileVP9Profile2 = 21;
constexpr int kVaProfileAV1Profile0 = 32;
constexpr int kVaEntrypointVLD = 1;

struct VaApi {
    void *lib = nullptr;
    void *drm_lib = nullptr;
    void *(*get_display_drm)(int) = nullptr;
    int (*initialize)(void *, int *, int *) = nullptr;
    int (*terminate)(void *) = nullptr;
    int (*query_profiles)(void *, int *, int *) = nullptr;
    int (*query_entrypoints)(void *, int, int *, int *) = nullptr;
    int (*max_profiles)(void *) = nullptr;
    int (*max_entrypoints)(void *) = nullptr;
    const char *(*vendor_string)(void *) = nullptr;

    bool load() {
        if (lib) return true;
        lib = dlopen("libva.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!lib) lib = dlopen("libva.so", RTLD_NOW | RTLD_LOCAL);
        drm_lib = dlopen("libva-drm.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!drm_lib) drm_lib = dlopen("libva-drm.so", RTLD_NOW | RTLD_LOCAL);
        if (!lib || !drm_lib) return false;
        get_display_drm = (void *(*)(int))dlsym(drm_lib, "vaGetDisplayDRM");
        initialize = (int (*)(void *, int *, int *))dlsym(lib, "vaInitialize");
        terminate = (int (*)(void *))dlsym(lib, "vaTerminate");
        query_profiles = (int (*)(void *, int *, int *))dlsym(lib, "vaQueryConfigProfiles");
        query_entrypoints =
            (int (*)(void *, int, int *, int *))dlsym(lib, "vaQueryConfigEntrypoints");
        max_profiles = (int (*)(void *))dlsym(lib, "vaMaxNumProfiles");
        max_entrypoints = (int (*)(void *))dlsym(lib, "vaMaxNumEntrypoints");
        vendor_string = (const char *(*)(void *))dlsym(lib, "vaQueryVendorString");
        return get_display_drm && initialize && terminate && query_profiles &&
               query_entrypoints && max_profiles && max_entrypoints;
    }
};

std::string truncate_detail(const std::string &s, size_t max_len = 180)
{
    if (s.size() <= max_len) return s;
    return s.substr(0, max_len) + "...";
}

bool query_vaapi(const char *drm_node, HwDecodeCaps *out, std::string *detail)
{
    VaApi api;
    if (!api.load()) {
        *detail = "libva/libva-drm not loadable";
        return false;
    }
    if (!drm_node || !*drm_node) {
        *detail = "no DRM render node";
        return false;
    }
    int fd = open(drm_node, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        *detail = std::string("cannot open ") + drm_node + ": " + strerror(errno);
        return false;
    }
    void *dpy = api.get_display_drm(fd);
    if (!dpy) {
        close(fd);
        *detail = "vaGetDisplayDRM failed";
        return false;
    }
    int major = 0, minor = 0;
    int va_status = api.initialize(dpy, &major, &minor);
    if (va_status != 0) {
        close(fd);
        *detail = "vaInitialize failed (" + std::to_string(va_status) + ")";
        return false;
    }

    std::string vendor;
    if (api.vendor_string) {
        const char *v = api.vendor_string(dpy);
        if (v && *v) vendor = v;
    }

    int max_profiles = api.max_profiles(dpy);
    if (max_profiles <= 0) max_profiles = 64;
    std::vector<int> profiles(max_profiles);
    int num_profiles = 0;
    va_status = api.query_profiles(dpy, profiles.data(), &num_profiles);
    if (va_status != 0) {
        api.terminate(dpy);
        close(fd);
        *detail = "vaQueryConfigProfiles failed (" + std::to_string(va_status) + ")";
        return false;
    }
    if (num_profiles > max_profiles) num_profiles = max_profiles;
    profiles.resize(num_profiles);

    int max_entrypoints = api.max_entrypoints(dpy);
    if (max_entrypoints <= 0) max_entrypoints = 64;

    auto decode_supported = [&](int profile) -> bool {
        if (std::find(profiles.begin(), profiles.end(), profile) == profiles.end())
            return false;
        std::vector<int> eps(max_entrypoints);
        int num_eps = 0;
        if (api.query_entrypoints(dpy, profile, eps.data(), &num_eps) != 0)
            return false;
        for (int i = 0; i < num_eps && i < max_entrypoints; i++)
            if (eps[i] == kVaEntrypointVLD) return true;
        return false;
    };

    out->queried = true;
    out->backend = "vaapi";
    out->h264 = decode_supported(kVaProfileH264Main) ||
                decode_supported(kVaProfileH264High) ||
                decode_supported(kVaProfileH264ConstrainedBaseline);
    out->hevc = decode_supported(kVaProfileHEVCMain) ||
                decode_supported(kVaProfileHEVCMain10);
    out->vp9 = decode_supported(kVaProfileVP9Profile0);
    out->vp9_10 = decode_supported(kVaProfileVP9Profile2);
    out->av1 = decode_supported(kVaProfileAV1Profile0);
    out->detail = "VAAPI" + (vendor.empty() ? std::string() : " (" + vendor + ")");
    out->detail = truncate_detail(out->detail);

    api.terminate(dpy);
    close(fd);
    *detail = out->detail;
    return true;
}

// ── NVDEC ────────────────────────────────────────────────────────────────
//
// cuvidGetDecoderCaps() needs a current CUDA context. We retain the primary
// context for the chosen device, query, then restore whatever was current and
// release our reference. The driver API is loaded dynamically (no cuda.h at
// build time), matching CudaProbe.cpp.

constexpr int kCudaVideoCodecH264 = 4;
constexpr int kCudaVideoCodecHEVC = 8;
constexpr int kCudaVideoCodecVP9 = 10;
constexpr int kCudaVideoCodecAV1 = 11;
constexpr int kCudaVideoChromaFormat420 = 1;

struct CuvidDecodeCaps {
    int eCodecType;
    int eChromaFormat;
    unsigned int nBitDepthMinus8;
    unsigned int reserved1[3];
    unsigned char bIsSupported;
    unsigned char nNumNVDECs;
    unsigned short nOutputFormatMask;
    unsigned int nMaxWidth;
    unsigned int nMaxHeight;
    unsigned int nMaxMBCount;
    unsigned short nMinWidth;
    unsigned short nMinHeight;
    unsigned char bIsHistogramSupported;
    unsigned char nCounterBitDepth;
    unsigned short nMaxHistogramBins;
    unsigned char bIsDecodeStatsSupported;
    unsigned char reserved4[3];
    unsigned int reserved3[9];
};

struct NvApi {
    void *cuda = nullptr;
    void *cuvid = nullptr;
    int (*cuInit)(unsigned) = nullptr;
    int (*cuDriverGetVersion)(int *) = nullptr;
    int (*cuDeviceGet)(int *, int) = nullptr;
    int (*cuCtxGetCurrent)(void **) = nullptr;
    int (*cuCtxSetCurrent)(void *) = nullptr;
    int (*cuDevicePrimaryCtxRetain)(void **, int) = nullptr;
    int (*cuDevicePrimaryCtxRelease)(int) = nullptr;
    int (*cuvidGetDecoderCaps)(CuvidDecodeCaps *) = nullptr;

    bool load() {
        if (cuda) return true;
        cuda = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!cuda) cuda = dlopen("libcuda.so", RTLD_NOW | RTLD_LOCAL);
        cuvid = dlopen("libnvcuvid.so.1", RTLD_NOW | RTLD_LOCAL);
        if (!cuvid) cuvid = dlopen("libnvcuvid.so", RTLD_NOW | RTLD_LOCAL);
        if (!cuda || !cuvid) return false;
        cuInit = (int (*)(unsigned))dlsym(cuda, "cuInit");
        cuDriverGetVersion = (int (*)(int *))dlsym(cuda, "cuDriverGetVersion");
        cuDeviceGet = (int (*)(int *, int))dlsym(cuda, "cuDeviceGet");
        cuCtxGetCurrent = (int (*)(void **))dlsym(cuda, "cuCtxGetCurrent");
        cuCtxSetCurrent = (int (*)(void *))dlsym(cuda, "cuCtxSetCurrent");
        cuDevicePrimaryCtxRetain =
            (int (*)(void **, int))dlsym(cuda, "cuDevicePrimaryCtxRetain");
        cuDevicePrimaryCtxRelease =
            (int (*)(int))dlsym(cuda, "cuDevicePrimaryCtxRelease_v2");
        if (!cuDevicePrimaryCtxRelease)
            cuDevicePrimaryCtxRelease =
                (int (*)(int))dlsym(cuda, "cuDevicePrimaryCtxRelease");
        cuvidGetDecoderCaps =
            (int (*)(CuvidDecodeCaps *))dlsym(cuvid, "cuvidGetDecoderCaps");
        return cuInit && cuDeviceGet && cuCtxGetCurrent && cuCtxSetCurrent &&
               cuDevicePrimaryCtxRetain && cuvidGetDecoderCaps;
    }
};

bool query_nvdec(int cuda_device, HwDecodeCaps *out, std::string *detail)
{
    NvApi api;
    if (!api.load()) {
        *detail = "libcuda/libnvcuvid not loadable";
        return false;
    }
    int r = api.cuInit(0);
    if (r != 0) {
        *detail = "cuInit failed (" + std::to_string(r) + ")";
        return false;
    }
    int driver_version = 0;
    if (api.cuDriverGetVersion) api.cuDriverGetVersion(&driver_version);

    int ordinal = cuda_device >= 0 ? cuda_device : 0;
    int dev = 0;
    r = api.cuDeviceGet(&dev, ordinal);
    if (r != 0) {
        *detail = "cuDeviceGet failed (" + std::to_string(r) + ")";
        return false;
    }

    void *prev_ctx = nullptr;
    api.cuCtxGetCurrent(&prev_ctx);
    void *ctx = nullptr;
    r = api.cuDevicePrimaryCtxRetain(&ctx, dev);
    if (r != 0 || !ctx) {
        *detail = "cuDevicePrimaryCtxRetain failed (" + std::to_string(r) + ")";
        return false;
    }
    r = api.cuCtxSetCurrent(ctx);
    if (r != 0) {
        api.cuDevicePrimaryCtxRelease(dev);
        *detail = "cuCtxSetCurrent failed (" + std::to_string(r) + ")";
        return false;
    }

    auto supported = [&](int codec, unsigned int bit_depth_minus8) -> bool {
        CuvidDecodeCaps caps = {};
        caps.eCodecType = codec;
        caps.eChromaFormat = kCudaVideoChromaFormat420;
        caps.nBitDepthMinus8 = bit_depth_minus8;
        if (api.cuvidGetDecoderCaps(&caps) != 0) return false;
        return caps.bIsSupported != 0;
    };

    const bool av1 = supported(kCudaVideoCodecAV1, 0);
    const bool vp9_10 = supported(kCudaVideoCodecVP9, 2);
    const bool vp9 = supported(kCudaVideoCodecVP9, 0);
    const bool hevc = supported(kCudaVideoCodecHEVC, 0) ||
                      supported(kCudaVideoCodecHEVC, 2);
    const bool h264 = supported(kCudaVideoCodecH264, 0);

    api.cuCtxSetCurrent(prev_ctx);
    if (api.cuDevicePrimaryCtxRelease) api.cuDevicePrimaryCtxRelease(dev);

    out->queried = true;
    out->backend = "nvdec";
    out->av1 = av1;
    out->vp9_10 = vp9_10;
    out->vp9 = vp9;
    out->hevc = hevc;
    out->h264 = h264;
    out->detail = "NVDEC (CUDA device " + std::to_string(ordinal) +
                  ", driver " + std::to_string(driver_version) + ")";
    *detail = out->detail;
    return true;
}

std::string uuid_hex(const uint8_t uuid[16])
{
    static const char *hex = "0123456789abcdef";
    std::string s;
    s.reserve(32);
    for (int i = 0; i < 16; i++) {
        s.push_back(hex[uuid[i] >> 4]);
        s.push_back(hex[uuid[i] & 0xf]);
    }
    return s;
}

}  // namespace

std::string HwDecodeCaps::ytdlLimit() const
{
    if (av1) return "av01";
    if (vp9_10) return "vp9.2";
    if (vp9) return "vp9";
    if (hevc) return "hevc";
    if (h264) return "h264";
    return "";
}

std::string HwDecodeCaps::summary() const
{
    auto bit = [](bool v) { return v ? "1" : "0"; };
    std::string s = "backend=" + (backend.empty() ? std::string("none") : backend);
    s += " av1=" + std::string(bit(av1));
    s += " vp9_10=" + std::string(bit(vp9_10));
    s += " vp9=" + std::string(bit(vp9));
    s += " hevc=" + std::string(bit(hevc));
    s += " h264=" + std::string(bit(h264));
    const std::string limit = ytdlLimit();
    s += " limit=" + (limit.empty() ? std::string("none") : limit);
    if (!detail.empty()) s += " (" + detail + ")";
    return s;
}

HwDecodeCaps hwdecode_probe(const std::string &hwdec, int cuda_device,
                            const char *drm_node)
{
    HwDecodeCaps out;
    if (hwdec.empty() || hwdec == "no") {
        out.detail = "hardware decode disabled";
        return out;
    }

    const bool wants_nvdec = hwdec.find("nvdec") != std::string::npos ||
                             hwdec.find("cuda") != std::string::npos;
    const bool wants_vaapi = hwdec.find("vaapi") != std::string::npos;
    std::string detail;

    if (wants_nvdec) {
        if (query_nvdec(cuda_device, &out, &detail)) return out;
    } else if (wants_vaapi) {
        if (query_vaapi(drm_node, &out, &detail)) return out;
    } else {
        // auto-safe / auto: prefer the decoder on the render GPU (VAAPI),
        // then fall back to NVDEC on machines without a usable VAAPI driver.
        if (query_vaapi(drm_node, &out, &detail)) return out;
        if (query_nvdec(cuda_device, &out, &detail)) return out;
    }
    out.queried = false;
    out.backend.clear();
    out.detail = detail.empty() ? "no hardware decode backend available" : detail;
    return out;
}

HwDecodeCaps hwdecode_caps_cached(const std::string &hwdec, int cuda_device,
                                  const char *drm_node,
                                  const uint8_t gpu_uuid[16],
                                  bool force_refresh)
{
    if (hwdec.empty() || hwdec == "no") {
        return hwdecode_probe(hwdec, cuda_device, drm_node);
    }

    QSettings settings(QStringLiteral("vsr-player"), QStringLiteral("vsr-player"));
    QString mode = QString::fromStdString(hwdec);
    mode.replace(QLatin1Char('/'), QLatin1Char('_'));
    const QString key = QStringLiteral("networkHwDecode/v1/") +
                        QString::fromStdString(uuid_hex(gpu_uuid)) +
                        QStringLiteral("/") + mode;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    constexpr qint64 kMaxAgeSecs = 14 * 24 * 60 * 60;

    if (!force_refresh && settings.contains(key)) {
        QJsonParseError err = {};
        const QJsonDocument doc = QJsonDocument::fromJson(
            settings.value(key).toString().toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject o = doc.object();
            const qint64 ts = o.value(QStringLiteral("ts")).toVariant().toLongLong();
            if (ts <= now && now - ts <= kMaxAgeSecs &&
                o.value(QStringLiteral("queried")).toBool()) {
                HwDecodeCaps out;
                out.queried = true;
                out.from_cache = true;
                out.av1 = o.value(QStringLiteral("av1")).toBool();
                out.vp9_10 = o.value(QStringLiteral("vp9_10")).toBool();
                out.vp9 = o.value(QStringLiteral("vp9")).toBool();
                out.hevc = o.value(QStringLiteral("hevc")).toBool();
                out.h264 = o.value(QStringLiteral("h264")).toBool();
                out.backend = o.value(QStringLiteral("backend")).toString().toStdString();
                out.detail = o.value(QStringLiteral("detail")).toString().toStdString();
                return out;
            }
        }
    }

    HwDecodeCaps out = hwdecode_probe(hwdec, cuda_device, drm_node);
    if (!out.queried) return out;

    QJsonObject o;
    o[QStringLiteral("ts")] = static_cast<double>(now);
    o[QStringLiteral("queried")] = true;
    o[QStringLiteral("av1")] = out.av1;
    o[QStringLiteral("vp9_10")] = out.vp9_10;
    o[QStringLiteral("vp9")] = out.vp9;
    o[QStringLiteral("hevc")] = out.hevc;
    o[QStringLiteral("h264")] = out.h264;
    o[QStringLiteral("backend")] = QString::fromStdString(out.backend);
    o[QStringLiteral("detail")] = QString::fromStdString(out.detail);
    settings.setValue(key, QString::fromUtf8(
                               QJsonDocument(o).toJson(QJsonDocument::Compact)));
    settings.sync();
    return out;
}
