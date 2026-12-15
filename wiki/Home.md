# VSR Player

> [中文](Home-zh) · English

Real-time AI video processing player for Linux, built directly on the **NVIDIA Video
Effects SDK**: neural super-resolution + denoising, frame interpolation, and a 10-bit
HDR pipeline with HDR10 output and SDR→HDR10 upconversion. Built on **libmpv** (demux,
decode, A/V sync, VO all handled by mpv) with a Qt 6 / QML frontend on a Vulkan device
shared with mpv.

> NVIDIA's driver-level RTX Video Super Resolution has no Linux interface. The Video
> Effects SDK exposes the same models with a Linux runtime, so this project calls its C
> API directly from a player. That is a workaround, not the ideal place for this kind of
> processing — it exists because there is no driver-level path on Linux.

## What it does

- **AI super-resolution + denoise** — real-time 2×/3×/4× (`vf_vsr`), denoise also works at scale=1
- **AI frame interpolation** — VFX `VideoFrameGeneration` ×2/×3/×4 with hot-switchable quality (`vf_vfg`)
- **10-bit / HDR end to end** — RGB10A2 through the whole chain, automatic HDR10 output for HDR content, opt-in SDR→HDR10 upconversion (`vf_truehdr`)
- **Dolby Vision** — reshape to PQ/BT.2020 on CUDA, Vulkan or software paths; works with rotation, single-eye output and thumbnails
- **Network video** — yt-dlp streams pick a resolution up to the primary display's physical short edge, prefer the best codec the GPU can decode in hardware, and can step down automatically when playback falls behind
- **3D on XR glasses** — play 3D videos (side-by-side or top-and-bottom) on XR glasses in 3D mode: fullscreen picture on the glasses, controls stay on the desktop. Everything else (Blu-ray ISO, 2D output, rotation, playlist naming) is supporting work around it
- **2D output** — watch one eye of a 3D source as a normal full-frame picture, with VSR applied per eye (`vf_eye`)
- **Blu-ray ISO** — `.iso` behaves like a folder/m3u: mpv expands it into titles, the player shows them with names and durations
- **Everyday player** — NVDEC decode, Vulkan rendering, auto-hide QML UI, playlist, loop modes, speed presets and 0.1× steps, screenshots, JSON IPC, standalone `mpv-vsr` CLI

## Recent additions

### 0.8.3

- **Dolby Vision** — Dolby Vision videos (profiles 5 and 8, plus the base layer of profile 7)
  now get the correct colors instead of shifted ones. The reshape runs in the CUDA YUV→RGB
  pass, in a zero-copy Vulkan path on AMD/Intel, or as a software fallback; hover thumbnails
  use the same reshape, and colors stay correct after rotation and single-eye output.
  Profile 7's enhancement layer is still not decoded.
- **Network videos choose a stream automatically** — yt-dlp-resolved videos prefer a
  resolution no higher than the primary display's physical short edge, then the best codec
  the GPU can decode in hardware, then bitrate. **Preferences → Network video** holds
  **Auto-match network streams** and the opt-in **Automatic quality downgrade**, which steps
  down one resolution after sustained low rendered fps or cache stalls. **Tracks → Video →
  Network stream** can still pin a stream for the current file or return to **Automatic
  stream**.
- **The speed menu is simplified** — it keeps 0.5×, 1× and 2× presets and adds **Faster** /
  **Slower** rows that change the current speed by 0.1× per click (additive, 0.1×–4×). The
  header shows the current speed; a preset closes the popup, while Faster/Slower keep it
  open for repeated clicks.
- **Rotation and single-eye output now work without CUDA** — on AMD/Intel machines they use
  mpv's display-level options. Single-eye aspect handling is now consistent on both the
  CUDA and non-CUDA paths, and the 3D OSD panels scale with the window height.
- **Fixed: video could be corrupted on Intel GPUs (Mesa ANV)** — a Vulkan image transition
  told the driver that the previous contents did not matter, which showed up as noise and
  black blocks. Ordinary 8-bit SDR content was affected too.
- **Fixed: VAAPI hardware decoding silently used a copying path on AMD/Intel** — the client
  now gives mpv the DRM render node and DMABUF device extensions it needs, so hardware
  frames stay zero-copy and CPU usage drops.
- **Fixed: the full package could not find its bundled `libmujs.so`** — libmujs has no
  SONAME, so the linker recorded the build machine's absolute `/usr/lib/libmujs.so`; both
  variants now rewrite that to a plain filename, so the full package uses its bundled copy
  on systems with a different library layout.

### 0.8.2

- **The seek bar is rebuilt on mpv's OSC semantics** — the clickable band is the whole 14 px strip
  and grows upwards to 30 px on hover, so it can be grabbed from the very edge of the bottom bar
  without stealing clicks from the button row below. Press jumps exactly to that point, dragging
  scrubs with keyframe seeks (mpv coalesces them), releasing lands exactly once more, and the wheel
  seeks ±10 s. A small accent-coloured caret above the knob marks where the pointer maps to.
- **Click the picture to play/pause**, as in mpv. The centre icon is a plain status indicator now —
  no click target, no hover highlight — and clicking anywhere that is not UI toggles playback,
  including on the glasses screen in 3D. Clicking a popup or panel (including its padding and the
  gaps between rows) is never treated as a click on the picture.
- **Fixed: the hover thumbnail did not show the frame under the pointer** — the preview cached per
  2 s bucket and captured the picture before its exact seek had finished, so it often showed a
  keyframe near that bucket's start (2.4 s off on the test content) and could stay on it after the
  pointer stopped. Each request now lands on the pointer's own time.
- **Fixed: the first thumbnail after switching videos was still the previous video's** — a source
  change (and closing the panel) now clears the picture, so the panel stays blank until the new
  source delivers its frame.
- **Fixed: a playlist row's full-path tooltip was clipped by the playlist panel** — tooltips now sit
  above every panel.
- **Colours are defined once**: every QML colour comes from a single `Theme` singleton by role, with
  two visible unifications (the centre button uses the shared white control veils, the playlist
  scrollbar is one thumb plus opacity).

## Screenshots

![Player UI](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/player-screenshot.jpg)

**VSR comparison** — original 720p, and the same frame at 4×:

![Original 720p frame](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/00003_orig.jpg)
![VSR 4x upscaled frame](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/00003_vsr.jpg)

## Quick start

**Source build** (recommended — the binaries match your system libraries by construction):

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# prepare third_party/ first: see docs/third-party-setup.md
./scripts/build-from-source.sh
```

**Prebuilt tarball** — `standard` is a thin package: it ships the players, libmpv, the
Wayland helper modules and a dependency manifest; FFmpeg, the
media stack, CUDA, libplacebo and Qt ≥ 6.12 come from the system, VFX is fetched at install
time:

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # installs into ~/.local, no sudo
```

Both paths install a **VSR Player** launcher entry and can be used as the default
video/audio handler.

## Requirements

| | Minimum | Notes |
|---|---|---|
| GPU | RTX 20-series | VSR needs RTX 20+; the default interpolation backend needs **Ada/Blackwell** |
| Driver | 570+ | Wayland works out of the box |
| VFX SDK | 1.3 (`nvidia-vfx` 0.2.0.0) | `install.sh` downloads it from NVIDIA's index, never into a Python env |
| Qt | 6.12+ | Build the `full` variant if your distro ships older Qt |

## Playing

```bash
vsr-player video.mkv            # file
vsr-player ~/Videos             # directory → playlist
vsr-player                      # restores the last playlist, loads nothing until Play
```

| Key | Action |
|---|---|
| `Space` | Play / pause |
| `←` / `→` | Seek ∓5 s (`Shift` = ±10 s) |
| `↑` / `↓` | Volume ±5 % |
| `Ctrl+←` / `Ctrl+→` | Previous / next playlist entry |
| `A` / `Shift+A` | Cycle aspect (`16:9` → `4:3` → `2.35:1` → `no`) |
| `P` | Playlist panel |
| `F` | Fullscreen |
| `Tab` | OSD info overlay |
| `S` | Screenshot |
| `Menu` / `Shift+F10` / `F10` | Right-click menu (keyboard-navigable) |
| `Ctrl+Q` | Quit |
| `3D` mode: `J` / `K` / `L` | Layout (SBS/TAB) · eye order · full/half |

The right-click menu holds the rest — tracks and network streams, subtitle/audio delay,
picture processing, 3D, About — and hovering the progress bar shows thumbnails. Full option
list, JSON IPC commands and the standalone `mpv-vsr` CLI: see the wiki.

## Documentation

- **Wiki** — user guides: installation, usage, 3D and single-eye output, Blu-ray, troubleshooting
- [`docs/third-party-setup.md`](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md) — preparing `third_party/`
- [`docs/`](https://github.com/zhangmq/vsr-player/tree/master/docs) — engineering notes and measurements (HDR pipeline, VFX SDK, TrueHDR, 3D conversion, …)

## Status & scope

The video-processing side is feature-complete for its intended scope. Everything else —
window chrome, control layout, hover behaviour, OSD wording — reflects the author's
preference rather than a specification and may change at any time; this README is not a
roadmap.

Development happens on a single GPU generation and a small set of test files, so rough
edges are expected: crashes, artifacts or hangs that were never seen here can still
happen on other combinations. Bug reports and pull requests are welcome. The repository
is deliberately agent-friendly — an AI coding agent can read the pipeline, the mpv patch
overlay and the design records in `docs/` to locate issues quickly.

## License

GPLv2+. The project compiles a patched mpv and links against libmpv, so distributed
binaries are derivative works of mpv and are distributed under the same license. The
NVIDIA Video Effects SDK runtime is NVIDIA proprietary software and is not covered by
this project's license.
