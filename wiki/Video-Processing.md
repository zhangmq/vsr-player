# Video Processing

> [中文](Video-Processing-zh) · English

Everything the NVIDIA Video Effects SDK offers is wired into a single GPU filter chain
inside mpv:

- **AI super-resolution + denoise** — real-time 2×/3×/4× upscaling on Tensor Cores
  (`vf_vsr`), plus a denoise pass (Low…Ultra) that also works standalone at scale=1
- **AI frame interpolation** — VFX `VideoFrameGeneration` integer multipliers ×2/×3/×4 with
  a hot-switchable quality mode (`vf_vfg`)
- **HDR** — the AI stages carry **10-bit RGB10A2** end to end (`cuda[x2bgr10]`): 8-bit
  sources are promoted to RGB10A2 inside VSR/VFG, and 8-bit YUV also enters TrueHDR as
  RGB10A2 on SDK 1.3.1, so HDR/10-bit SDR sources are not crushed to
  8 bits before the AI stages; **HDR10 output** is
  enabled automatically for HDR content on an HDR-capable display, and **SDR→HDR10
  upconversion** (VFX TrueHDR, `vf_truehdr`) is available behind an opt-in toggle
- **Dolby Vision** — profile 5/8 (and the base layer of profile 7) reshaped to PQ/BT.2020
  in the filter chain, on the CUDA, Vulkan and software paths
- **Frozen legacy backend** — RIFE (TensorRT) interpolation (`vf_rife`) is kept as a
  **source-build option only** (`-Dfruc_backend=rife`): no prebuilt package, no further
  development

## Switching stages quickly

| Shortcut | Stage |
|---|---|
| `Ctrl+1` / `Ctrl+2` / `Ctrl+3` / `Ctrl+4` / `Ctrl+0` | Super-resolution: off / 2× / 3× / 4× / auto |
| `Ctrl+Shift+1` … `Ctrl+Shift+4` | Interpolation: off / 2× / 3× / 4× |
| `Ctrl+Shift+0` | Cycle the interpolation output cap: 48 → 60 → 120 fps |
| `Ctrl+H` | SDR→HDR10 upconversion on / off |

Every change flashes a short toast at the bottom of the picture (one per eye in a 3D
session), and the OSD rows below show the result. If the AI stack is unavailable the toast
says so instead of pretending to switch.

## Reading the OSD

The three VFX rows share one shape — `<setting> | <what the filter reports>`:

```
VSR     2× High   | 2560×1440 mode=active scale=2.00 cost=2.8ms fps=30
TrueHDR on 400nit | mode=passthrough          ← HDR content, nothing to upconvert
FRUC    2× Medium | mode=active src=30.00 k=2 out=60.00 cost=0.7ms
```

- `mode=active` always carries the per-frame cost; `mode=passthrough reason=…` only appears
  while the stage is enabled and deliberately idling (for interpolation the usual reason is
  `max-fps`, i.e. `k × source fps` above the cap);
- a stage that is switched off prints just `off` — no passthrough noise;
- `Source` carries the content-side HDR state (content peak, whether upconversion runs) and
  `Output` the real output mode (`HDR10 · BT.2020/PQ · display 380nit` or `SDR`).

## When memory or the driver runs out

If a VFX stage fails with a CUDA out-of-memory or driver error, playback stops and a card
explains what happened instead of silently bypassing the AI stages: the out-of-VRAM card
names the two likely causes (VFX settings too high for the GPU, or a memory leak in the
application — please report it), the driver-error card points at the log. Free memory (or
lower the settings) and press play to continue.

## Filter chain

```
demux → decode → [deint] → [vf_hwup] → [vf_eye] → [vf_rot] → [vf_vsr] → [vf_truehdr] → [vf_vfg] → VO (libmpv) → Qt scene graph
                              ↑           ↑          ↑          ↑              ↑             ↑
                       SW→CUDA upload  single eye  rotate   VSR + denoise   TrueHDR        VFG
                                                                          (SDR→HDR10)   (VFX SDK)
```

The order is a cost decision, not a matter of taste — each stage sits where it is billed
**once per source frame** instead of once per output frame:

- **`vf_hwup` first**: software-decoded frames are uploaded to CUDA once, so every
  downstream stage only ever sees hardware frames (no-op when decoding is already hardware).
- **`vf_vsr` before `vf_vfg`**: everything placed *after* interpolation is billed ×2/×3/×4,
  and VSR is the expensive stage (measured: ~8–9 ms for a 1080p→4K frame, ~3 ms for VFG at
  4K, ~5 ms for TrueHDR at 4K). So upscaling runs once per source frame on the small
  picture, and interpolation runs last, on the finished picture. `--fruc-order pre` puts VFG
  in front of VSR — that multiplies the VSR bill by the interpolation factor, which is why
  `post` is the default and `pre` exists only for experiments.
- **`vf_eye` before `vf_vsr`**: single-eye output (see [3D and Single-Eye](3D-and-Single-Eye))
  cuts the eye out first, so the upscaler runs on the per-eye picture instead of the
  side-by-side frame.
- **`vf_rot` before `vf_vsr`**: rotation is a pure pixel shuffle; doing it before upscaling
  means the upscaler sees the final orientation (and its auto factor follows the rotated
  frame).
- **`vf_truehdr` between VSR and VFG**: after VSR so that VSR keeps the SDR input
  distribution it was tuned and validated against, and before VFG so the upconversion also
  runs once per source frame. VFG's 10-bit path then interpolates HDR10 frames natively.
- **`vf_truehdr` is opt-in and self-guarding**: it only runs for SDR content (the filter
  re-checks the frame's transfer function and passes HDR content straight through), and
  only when the toggle is on; with the panel in SDR mode the output stays SDR and mpv
  tone-maps the upconverted frames back down.
- **TrueHDR input precision**: with VFX SDK 1.3.1 (`nvidia-vfx` 0.2.1.0), 10-bit SDR input
  reaches TrueHDR as packed RGB10A2 instead of being reduced to RGBA8; older runtimes keep
  the 8-bit fallback.
- **10-bit intermediate for 8-bit SDR**: VSR/VFG process 8-bit YUV and 8-bit RGB inputs as
  RGB10A2 (RGB8 is promoted with NvCVImage_Transfer); the final SDR output is still 8-bit
  and dithered by mpv. TrueHDR's YUV input, including 8-bit sources, is converted to
  RGB10A2 on SDK 1.3.1 and falls back to RGBA8 on older runtimes; an 8-bit RGB (RGBA8)
  input to TrueHDR stays on its exact 8-bit path.
- **RIFE builds** use a fixed different order — `hwup → rife → vsr` (interpolation at source
  resolution, then upscaling) with `truehdr` at the tail. Frozen: source build only.

Supporting pieces:

- mpv manages demux, decode, A/V sync, timing, seek and VO.
- `vf_vsr` receives an `mp_image` and outputs an upscaled one; YUV→RGB conversion is a
  self-written NVRTC CUDA kernel (NV12/P010/P016 → RGBA8 or packed RGB10A2, D2D).
- Frontend: Qt 6 + QML (`src/client/`) — `MpvController` (libmpv wrapper),
  `PlayerViewModel` (single source of truth), Vulkan device shared with mpv.
- mpv patch scheme: `third_party/mpv` (pristine 0.42.0) + `src/mpv` overlay, merged by
  `scripts/build_mpv.sh`.

## Output leg and HDR

`vo=libmpv` renders into a Vulkan swapchain shared with the Qt scene graph. Its format and
the colour-space declaration follow *content × display capability*:

- 8-bit SDR by default;
- **HDR10** (PQ/BT.2020, 10-bit, with the content's static metadata) when HDR content meets
  an HDR-capable display;
- the SDR→HDR10 case when upconversion is on.

Switching happens at runtime (playlist changes, display changes) with no restart. The OSD's
`Output` line reports the **actual** swapchain format, not the intent.

Display capability cannot be read from Qt on Linux (`QRhiSwapChain::hdrInfo()` is a
hardcoded default; `isFormatSupported()` only reports compositor-wide support). The only
reliable source is the surface's preferred description via `wp_color_management_v1`
(`gamut_area` / transfer function); when that is unavailable the player stays in SDR on
purpose.

## Dolby Vision

Dolby Vision is reshaped in our filter chain before the video reaches the VO, because mpv's
`vo_gpu` backend ignores the RPU. Profiles 5 and 8 and the base layer of profile 7 use the
same maths; the result is tagged PQ/BT.2020 and the RPU mapping is cleared so downstream
stages do not apply it twice. Profile 7's enhancement layer is not decoded.

- **CUDA** — the reshape runs in the existing YUV→RGB pass, with no extra frame download.
- **Vulkan / AMD and Intel** — `vf_dovi_vk` imports software or VAAPI frames as DMA-BUFs,
  renders the reshape with libplacebo and exports a PQ/BT.2020 RGB10 DMA-BUF that the VO
  samples directly. It is chosen per file when the device has the required DMA-BUF
  extensions; otherwise the FFmpeg libplacebo chain or `vf_dovi` is used.
- **Software fallback** — `vf_dovi` runs the same reshape on the CPU and is also the
  fallback for preview thumbnails when the GPU probe fails.

The chain is selected per file: a non-Dolby-Vision source gets no extra software filter, so
hardware-decoded frames stay on the zero-copy path. Dolby Vision also stays intact through
rotation and single-eye output.

## Auto-scaled 3D sources

With `scale=auto`, the factor is computed **per eye** — see
[3D and Single-Eye](3D-and-Single-Eye) for the formula and measurements.

## Portrait video and the interpolation quality tier

NVIDIA's VFG engine takes a noticeably slower internal path for **portrait / narrow** inputs
(this is VFX SDK 1.3 behaviour, not code from this project):

| Input (`--fruc-quality medium`) | Engine time per interpolation |
|---|---|
| 1920×1080 landscape | ≈2.5 ms |
| 3840×2160 landscape | ≈3.4 ms |
| 1920×3328 portrait | ≈15–28 ms |

The tier ordering also inverts for portrait: with the same 1920×3328 input, LOW ≈4 ms,
**MEDIUM ≈15–28 ms**, **HIGH ≈5.5 ms**. With portrait interpolation off, pick **High** in the
quality popup's "Interpolation quality" row (faster *and* better looking), or Low; **avoid
Medium**. In-player numbers for the same portrait clip (30 fps ×2): MEDIUM ≈15 ms per output
frame, HIGH ≈5.5 ms, LOW ≈4 ms.

**Portrait interpolation** (VFG only, default off) lets the filter rotate portrait frames
90° into landscape staging buffers, run VFG on the landscape dimensions, and rotate the
result back. Filter-boundary dimensions and orientation are unchanged, landscape input is
untouched, and the 8-bit and 10-bit paths are both supported. Enable it with **Portrait
interpolation** in the VFX panel, `--fruc-portrait-rotate on`, or RPC
`set-fruc-portrait-rotate on`. Measured on an RTX 5060 Ti: 1080p portrait VFG Medium
6.9–7.8 ms → 2.0–2.2 ms; portrait 4K VSR 2× + VFG Medium 33–40 ms → 4.0–5.1 ms; 10-bit
VSR 2× + TrueHDR + VFG Medium 29–31 ms → 3.6–3.8 ms. The first output frame is
pixel-identical between the option off and on.

Reproducible with `tests/vfg/vfg_timing_probe.c` (a plain NvVFX probe, no player involved).
