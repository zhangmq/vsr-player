// src/client/DoviGpu.cpp
#include "DoviGpu.h"

#include <string>

#include "Log.h"

#include <dlfcn.h>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

// Set by the app once at startup (see PlayerViewModel::initAiAvailability):
// whether the Vulkan device can share images as DMA-BUFs. vf_dovi_vk needs
// exactly that, and probing it again would mean creating a second Vulkan device.
bool g_dmaBufInterop = false;

// The GPU chain. `color_trc`/`color_primaries`/`colorspace` are the *output*
// description libplacebo tags the frame with after the reshape: PQ + BT.2020,
// the same thing our CUDA kernel and vf_dovi produce.
const char kGpuChain[] =
    "lavfi=[libplacebo=format=x2bgr10:color_trc=16:color_primaries=9:colorspace=9]";

// FFmpeg is already loaded in this process (libmpv links libavfilter), but this
// file deliberately includes no FFmpeg headers: the probe needs five stable
// entry points, resolved with dlsym(RTLD_DEFAULT). That keeps a client build
// independent of the FFmpeg headers used for libmpv and makes "FFmpeg without
// the libplacebo filter" a runtime fallback instead of a link error.
struct AVFilter;
struct AVFilterContext;
struct AVFilterGraph;

using fn_get_by_name = const AVFilter *(*)(const char *);
using fn_graph_alloc = AVFilterGraph *(*)(void);
using fn_create_filter = int (*)(AVFilterContext **, const AVFilter *, const char *,
                                 const char *, void *, AVFilterGraph *);
using fn_link = int (*)(AVFilterContext *, unsigned, AVFilterContext *, unsigned);
using fn_graph_config = int (*)(AVFilterGraph *, void *);
using fn_graph_free = void (*)(AVFilterGraph **);

struct Api {
    fn_get_by_name get_by_name;
    fn_graph_alloc graph_alloc;
    fn_create_filter create_filter;
    fn_link link;
    fn_graph_config graph_config;
    fn_graph_free graph_free;
};

template <typename T>
bool resolve(T &fn, const char *name)
{
    fn = reinterpret_cast<T>(dlsym(RTLD_DEFAULT, name));
    return fn != nullptr;
}

bool loadApi(Api &api)
{
    return resolve(api.get_by_name, "avfilter_get_by_name") &&
           resolve(api.graph_alloc, "avfilter_graph_alloc") &&
           resolve(api.create_filter, "avfilter_graph_create_filter") &&
           resolve(api.link, "avfilter_link") &&
           resolve(api.graph_config, "avfilter_graph_config") &&
           resolve(api.graph_free, "avfilter_graph_free");
}

// Configuring a tiny graph is the closest we can get to "will the real chain
// work" without a frame: the filter's input init runs here, which is where
// libplacebo creates its GPU device and negotiates the output format. Failures
// (no Vulkan, unsupported device) therefore surface now and not on the first
// DV frame in the middle of playback.
bool probe()
{
    const auto t0 = std::chrono::steady_clock::now();
    auto elapsedMs = [t0] {
        return std::chrono::duration<double, std::milli>(
                   std::chrono::steady_clock::now() - t0).count();
    };

    // Escape hatch, same spirit as VSR_HDR=off: force the software path to
    // compare the two, or when a driver breaks the libplacebo filter.
    if (const char *env = getenv("VSR_DOVI_GPU")) {
        if (!*env || !strcmp(env, "0") || !strcmp(env, "off") || !strcmp(env, "no")) {
            MLOG_INFO("dovi: GPU reshape disabled by VSR_DOVI_GPU=%s", env);
            return false;
        }
    }

    Api api{};
    if (!loadApi(api)) {
        MLOG_INFO("dovi: libavfilter symbols unavailable, GPU reshape disabled");
        return false;
    }
    const AVFilter *buffer = api.get_by_name("buffer");
    const AVFilter *placebo = api.get_by_name("libplacebo");
    const AVFilter *sink = api.get_by_name("buffersink");
    if (!buffer || !placebo || !sink) {
        MLOG_INFO("dovi: FFmpeg has no libplacebo filter, GPU reshape disabled");
        return false;
    }

    AVFilterGraph *graph = api.graph_alloc();
    if (!graph) {
        MLOG_WARN("dovi: avfilter_graph_alloc failed, GPU reshape disabled");
        return false;
    }
    AVFilterContext *in = nullptr, *flt = nullptr, *out = nullptr;
    // 64x64 yuv420p (pix_fmt 0) is enough to negotiate; no frame is pushed.
    int r = api.create_filter(&in, buffer, "in",
                              "video_size=64x64:pix_fmt=0:time_base=1/25", nullptr,
                              graph);
    if (r >= 0)
        r = api.create_filter(&flt, placebo, "dovi_gpu", "format=x2bgr10", nullptr,
                              graph);
    if (r >= 0)
        r = api.create_filter(&out, sink, "out", nullptr, nullptr, graph);
    if (r >= 0)
        r = api.link(in, 0, flt, 0);
    if (r >= 0)
        r = api.link(flt, 0, out, 0);
    if (r >= 0)
        r = api.graph_config(graph, nullptr);
    api.graph_free(&graph);

    if (r < 0) {
        MLOG_WARN("dovi: FFmpeg's libplacebo filter cannot initialise here "
                  "(error %d, %.0f ms), using the software reshape", r, elapsedMs());
        return false;
    }
    // One-off cost (~device creation + format probing); logged because it is
    // paid inside the on_preloaded hook, i.e. it delays the first DV frame.
    MLOG_INFO("dovi: GPU reshape probe ok (%.0f ms)", elapsedMs());
    return true;
}

} // namespace

void dovi::initVkSupport(bool dmaBufInterop)
{
    g_dmaBufInterop = dmaBufInterop;
}

bool dovi::vkChainAvailable()
{
    // Same escape hatch as the lavfi probe: VSR_DOVI_GPU=0 forces the software
    // reshape (useful to compare paths, or when a driver breaks DMA-BUF export).
    if (!g_dmaBufInterop)
        return false;
    if (const char *env = getenv("VSR_DOVI_GPU")) {
        if (!*env || !strcmp(env, "0") || !strcmp(env, "off") || !strcmp(env, "no"))
            return false;
    }
    return true;
}

std::string dovi::vkChain(const std::string &uuidHex, int profile)
{
    std::string chain = "@dovi_vk:dovi_vk";
    if (!uuidHex.empty()) {
        chain += ":vk-uuid=";
        chain += uuidHex;
    }
    // The filter decides from this plus the frame's own transfer whether the
    // RPU has to be applied: profiles 7 and 8 with an HDR10 base layer are
    // playable as-is, profile 5 (IPT) never is.
    chain += ":profile=";
    chain += std::to_string(profile);
    return chain;
}

std::string dovi::vkUpChain(const std::string &uuidHex)
{
    if (!vkChainAvailable())
        return std::string();
    // On by default: the upload is the entry point of the GPU pipeline, not an
    // optimisation — the reshape consumes a published DMA-BUF now, and AMD
    // upscaling/interpolation will later build on the same frame. Hardware
    // frames pass through untouched; software frames are written directly into
    // LINEAR host-visible exportable images (zero GPU copy). VSR_VKUP_CHAIN=0
    // turns the node off (diagnostics / driver workarounds).
    const char *env = getenv("VSR_VKUP_CHAIN");
    if (env && (!strcmp(env, "0") || !strcmp(env, "off") || !strcmp(env, "no")))
        return std::string();
    std::string chain = "@vkup:vkup";
    if (!uuidHex.empty()) {
        chain += ":vk-uuid=";
        chain += uuidHex;
    }
    return chain + ",";
}

const char *dovi::gpuChain()
{
    return kGpuChain;
}

bool dovi::gpuChainAvailable()
{
    static const bool available = probe();
    return available;
}

int dovi::profileFromMpv(mpv_handle *mpv)
{
    if (!mpv) return 0;
    int64_t n = 0;
    if (mpv_get_property(mpv, "track-list/count", MPV_FORMAT_INT64, &n) < 0)
        return 0;
    for (int64_t i = 0; i < n; i++) {
        const std::string base = "track-list/" + std::to_string(i);
        char *type = nullptr;
        if (mpv_get_property(mpv, (base + "/type").c_str(), MPV_FORMAT_STRING,
                             &type) < 0)
            continue;
        const bool isVideo = type && !strcmp(type, "video");
        mpv_free(type);
        if (!isVideo)
            continue;
        int64_t profile = 0;
        // Unavailable (read as 0) for everything that is not DV.
        if (mpv_get_property(mpv, (base + "/dolby-vision-profile").c_str(),
                             MPV_FORMAT_INT64, &profile) < 0)
            continue;
        if (profile > 0)
            return int(profile);
    }
    return 0;
}
