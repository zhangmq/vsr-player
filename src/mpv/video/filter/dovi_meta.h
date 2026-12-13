// src/mpv/video/filter/dovi_meta.h
//
// Dolby Vision metadata helpers shared by the CUDA path (yuv_to_rgba.h) and the
// software path (vf_dovi.c). Kept free of CUDA headers so that no-rtx builds
// (no CUDA toolkit) can include it.
#pragma once

#include <libplacebo/colorspace.h>  // pl_dovi_metadata
#include <libavutil/buffer.h>       // AVBufferRef
#include "video/mp_image.h"         // struct mp_image / mp_image_params

/// Per-frame Dolby Vision metadata carried by the frame (NULL when the frame
/// is not DV, or when the decoder did not hand one over).
///
/// mpv maps the RPU through libavutil + libplacebo into `mpi->dovi`
/// (pl_dovi_metadata) and switches `repr.sys` to PL_COLOR_SYSTEM_DOLBYVISION;
/// the reshape itself has no CPU implementation in libplacebo, so both of our
/// paths implement it: CUDA in yuv_to_rgba.c, C in vf_dovi.c.
static inline const struct pl_dovi_metadata *dovi_from_image(const struct mp_image *mpi)
{
    if (!mpi || mpi->params.repr.sys != PL_COLOR_SYSTEM_DOLBYVISION)
        return NULL;
    if (!mpi->dovi || !mpi->dovi->data)
        return NULL;
    return (const struct pl_dovi_metadata *)mpi->dovi->data;
}

/// Mark output parameters after a Dolby Vision frame has been reshaped into
/// PQ/BT.2020 RGB: the pixels are now HDR10-compatible PQ codes and must not go
/// through the DV mapping a second time.
static inline void params_apply_dovi_output(struct mp_image_params *p)
{
    p->color.primaries = PL_COLOR_PRIM_BT_2020;
    p->color.transfer  = PL_COLOR_TRC_PQ;
    p->repr.sys        = PL_COLOR_SYSTEM_RGB;
    p->repr.levels     = PL_COLOR_LEVELS_FULL;
    p->repr.dovi       = NULL;
    p->no_dovi         = true;
}
