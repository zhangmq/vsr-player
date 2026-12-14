// src/client/DoviGpu.h
//
// GPU Dolby Vision reshape for machines without CUDA.
//
// Why it lives here and not in the VO: our VO is vo_gpu (libmpv render API), and
// vo_gpu cannot do the DV reshape at all — video.c calls
// mp_image_params_restore_dovi_mapping() before handing the frame to the
// renderer, i.e. it deliberately treats a DV frame as its container format
// (IPT-coded YUV) and the picture comes out with wrong colours. On CUDA
// machines our own kernel does the reshape in the YUV->RGB pass
// (video/filter/yuv_to_rgba.c). Everywhere else we hand the frame to FFmpeg's
// libplacebo filter: it implements exactly the math vo_gpu_next uses
// (pl_shader_dovi_reshape), runs it on the GPU, and — because mpv's lavfi
// bridge passes hw frames through untouched — keeps the zero-copy hardware
// decode path. When that filter is unusable, vf_dovi (pure C) is the fallback.
#pragma once

#include <mpv/client.h>

#include <string>

namespace dovi {

/// The `vf` chain for our own Vulkan reshape filter (vf_dovi_vk), or "" when it
/// cannot be used here.
///
/// This is the fastest of the three paths on machines without CUDA: the filter
/// owns a private Vulkan device, reshapes on the GPU and exports the result as
/// a DMA-BUF, so the VO samples it directly (no download + re-upload). `uuidHex`
/// is the 32-hex-digit UUID of the Vulkan physical device the VO renders on — the
/// filter must allocate on the same GPU that samples the dmabuf.
std::string vkChain(const std::string &uuidHex, int profile);

/// The `vf` chain node that uploads software-decoded frames onto the VO's GPU
/// as DMA-BUFs (vf_vkup), with the trailing comma that joins it to the next
/// filter. Enabled by default (`VSR_VKUP_CHAIN=0` disables it): the upload is
/// the entry point of the GPU pipeline — the reshape now, AMD upscaling and
/// interpolation later — and every downstream GPU consumer wants a published
/// DMA-BUF regardless of how the file was decoded. Frames that are already
/// DMA-BUFs pass through untouched; software frames are written on the CPU
/// into LINEAR host-visible exportable images (zero GPU copy, RADV and ANV),
/// with a direct-upload or staging + blit fallback where those are not
/// available.
///
/// Why the chain needs it as a separate node: every downstream consumer
/// branches on the frame it receives, and that branch must not depend on how
/// the file happened to be decoded. vf_vkup guarantees that either the frame
/// is a published DMA-BUF (import branch) or it is still a software frame
/// (upload branch, i.e. the consumer gets exactly what it would have got
/// without this node).
std::string vkUpChain(const std::string &uuidHex);

/// True when vkChain() is usable on this machine: Vulkan is available and the
/// device can share images as DMA-BUFs (`VulkanContext::dmaBufInteropEnabled()`).
/// Unlike gpuChainAvailable() this costs nothing — it only mirrors a flag that
/// startup already determined.
bool vkChainAvailable();

/// Called once at startup with the Vulkan device's DMA-BUF capability (see
/// VulkanContext::dmaBufInteropEnabled()).
void initVkSupport(bool dmaBufInterop);

/// The `vf` chain for the GPU path. `x2bgr10` is what our own paths output
/// (IMGFMT_X2BGR10, 10-bit packed RGB) so the rest of the pipeline — HDR
/// detection, the composite shader — sees the same format as on a CUDA machine.
const char *gpuChain();

/// True when gpuChain() can actually be instantiated here: FFmpeg was built
/// with the libplacebo filter *and* that filter manages to create its GPU
/// device. Probed once on first use (creating the probe device costs ~50 ms on
/// a weak iGPU), so call it from a place where that is acceptable.
bool gpuChainAvailable();

/// Dolby Vision profile of the video track of the file currently loaded in
/// `mpv` (0 when the file is not DV or nothing is loaded).
///
/// The demuxer fills mp_codec_params from the container's dvcC/dvvC box (mp4) or
/// the MKV dovi config block, so this works as soon as the file is opened —
/// before any frame is decoded. Must be called from a thread that may use the
/// client API (i.e. not the GUI thread while playback is running).
int profileFromMpv(mpv_handle *mpv);

} // namespace dovi
