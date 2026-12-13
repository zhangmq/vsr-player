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

namespace dovi {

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
