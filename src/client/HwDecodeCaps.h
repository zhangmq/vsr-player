#pragma once
#include <cstdint>
#include <string>

/// Hardware decode capabilities of the GPU that will decode video.
///
/// The flags are the codec classes that yt-dlp's `format-sort` understands;
/// they select the codec class after resolution and before bitrate within a
/// codec when choosing a network video stream (bitrate is never compared
/// across codecs). Queries happen once at startup and are cached on disk, so
/// opening a URL does not wait for a probe.
struct HwDecodeCaps {
    bool queried = false;   // a probe (or a cached probe) supplied these flags
    bool from_cache = false;
    bool av1 = false;       // AV1 Main (profile 0)
    bool vp9_10 = false;    // VP9 profile 2 (10-bit)
    bool vp9 = false;       // VP9 profile 0 (8-bit)
    bool hevc = false;      // HEVC Main or Main10
    bool h264 = false;
    std::string backend;    // "vaapi", "nvdec", or empty
    std::string detail;     // driver/probe description for logs

    /// Highest-quality hardware-decodable codec in yt-dlp's `vcodec` order.
    /// Empty when no hardware decoder was found.
    std::string ytdlLimit() const;
    std::string summary() const;
};

/// Probe the decoder backend that `hwdec` would use for the current render
/// GPU. `cuda_device` is the CUDA ordinal matching the Vulkan device (-1 means
/// unknown), `drm_node` is that GPU's DRM render node (may be null). Local
/// only: no network, no window, no test decode.
HwDecodeCaps hwdecode_probe(const std::string &hwdec, int cuda_device,
                            const char *drm_node);

/// Cache-aware wrapper around hwdecode_probe. A fresh on-disk entry (keyed by
/// render GPU UUID and requested `hwdec` mode) is returned without probing;
/// otherwise the probe runs and its result is stored. `force_refresh` skips
/// the cached value.
HwDecodeCaps hwdecode_caps_cached(const std::string &hwdec, int cuda_device,
                                  const char *drm_node,
                                  const uint8_t gpu_uuid[16],
                                  bool force_refresh);
