<p align="center">
  <img src="data/vsr-player.svg" width="120" alt="VSR Player icon">
</p>

# VSR Player

[![Latest release](https://img.shields.io/github/v/release/zhangmq/vsr-player?style=flat-square)](https://github.com/zhangmq/vsr-player/releases)
[![License](https://img.shields.io/badge/license-GPLv2%2B-blue?style=flat-square)](LICENSE)

Real-time AI video processing player for Linux, built directly on the **NVIDIA Video
Effects SDK**: neural super-resolution + denoising, frame interpolation, and a 10-bit HDR
pipeline with HDR10 output and SDR→HDR10 upconversion. Built on **libmpv** (demux, decode,
A/V sync, VO all handled by mpv) with a Qt 6 / QML frontend on a Vulkan device shared with
mpv.

> NVIDIA's driver-level RTX Video Super Resolution has no Linux interface. The Video Effects
> SDK exposes the same models with a Linux runtime, so this project calls its C API directly
> from a player. That is a workaround, not the ideal place for this kind of processing — it
> exists because there is no driver-level path on Linux.

## What it does

- **AI super-resolution + denoise** — real-time 2×/3×/4× (`vf_vsr`); denoise also works at scale=1
- **AI frame interpolation** — VFX `VideoFrameGeneration` ×2/×3/×4, quality hot-switchable (`vf_vfg`)
- **10-bit / HDR end to end** — RGB10A2 through the whole chain, automatic HDR10 output for HDR content, opt-in SDR→HDR10 upconversion (`vf_truehdr`)
- **Dolby Vision** — reshape to PQ/BT.2020 on CUDA, Vulkan or software paths; works with rotation, single-eye output and thumbnails
- **Network video** — yt-dlp streams pick a resolution up to the primary display's physical short edge, prefer the best codec the GPU can decode in hardware, and can step down automatically when playback falls behind
- **3D on XR glasses** (headline feature) — play 3D videos (side-by-side or top-and-bottom) on XR glasses in 3D mode: fullscreen picture on the glasses, controls stay on the desktop
- **2D output** — watch one eye of a 3D source as a normal full-frame picture, with VSR applied per eye (`vf_eye`)
- **Blu-ray discs** — an `.iso` (or a BDMV directory) is **one playlist entry**; the disc's titles live
  in the right-click **Title** panel (`Title 2 · 1:48:26`, plus a synthetic `Disc menu` row), and the
  disc boots into its own menu by default (Preferences → Disc → Boot into disc menu). HDMV and BD-J
  menus are navigable with the arrow keys, Enter/Esc, the mouse, `Ctrl+M` (root) and `Ctrl+Shift+M`
  (pop-up). BD-J menus need a Java VM plus libbluray's BD-J jar — see
  [the wiki](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists) for what does and does
  not work. 3D Blu-ray (MVC) is out of scope: convert to SBS offline first
- **Hover thumbnails** — the progress bar previews the frame under the pointer, with the time and the chapter name; works for local files, network streams, Blu-ray and DVD
- **Everyday player** — NVDEC decode, Vulkan rendering, auto-hide QML UI, playlist, tracks and delay control, loop modes, speed presets and 0.1× steps, screenshots, JSON IPC, standalone `mpv-vsr` CLI

## Pipeline

```
demux → decode → [deint] → [hwup] → [eye] → [rot]
      → [vsr] → [truehdr] → [vfg] → VO (libmpv) → Qt scene graph
```

Each bracket is a filter of this project (mpv's own pipeline handles everything else). The
order is a cost decision, not a matter of taste: software-decoded frames are uploaded to CUDA
once at the front, upscaling runs **once per source frame** on the small picture, and
interpolation runs last on the finished picture — everything placed after interpolation would
be billed ×2/×3/×4.

## What's new

**0.8.3**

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

**0.8.2**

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

<p align="center">
  <img src="docs/images/player-screenshot.jpg" width="760" alt="Player UI">
</p>

**VSR comparison** — original 720p (left) and the same frame at 4× (right):

<p align="center">
  <img src="docs/images/00003_orig.jpg" width="49%" alt="Original 720p frame">
  <img src="docs/images/00003_vsr.jpg" width="49%" alt="VSR 4x upscaled frame">
</p>

## Quick start

**Source build** (recommended — the binaries match your system libraries by construction):

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# prepare third_party/ first: see docs/third-party-setup.md
./scripts/build-from-source.sh
```

**Prebuilt tarball** — `standard` is a **thin package (~7 MB)**: it ships the players,
libmpv, the two Wayland helper modules and a machine-readable
dependency manifest. FFmpeg, the media stack, CUDA, libplacebo and **Qt ≥ 6.12** come from
your system (VFX is downloaded at install time), and `install.sh` refuses to install when
the system cannot satisfy a manifest entry — naming the missing library, what needs it, and
the distro-specific command that would install it (nothing is installed automatically):

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # installs into ~/.local, no sudo
```

Both install a **VSR Player** launcher entry and can be used as the default video/audio
handler. Packaging variants, manual builds and version compatibility:
[wiki: Installation](https://github.com/zhangmq/vsr-player/wiki/Installation).

## Requirements

| | Minimum | Notes |
|---|---|---|
| GPU | RTX 20-series | VSR needs RTX 20+; the default interpolation backend needs **Ada/Blackwell** (Ampere+ for the frozen RIFE source build) |
| Driver | 570+ | Wayland works out of the box |
| VFX SDK | 1.3 (`nvidia-vfx` 0.2.0.0) | `install.sh` fetches it from NVIDIA's index, never into a Python environment |
| Qt | 6.12+ | Otherwise use the prebuilt `full` tarball (bundles Qt) |

## Playing

```bash
vsr-player video.mkv            # file
vsr-player ~/Videos             # directory → playlist
vsr-player                      # restore the last playlist, load nothing until Play
```

| Key | Action |
|---|---|
| `Space` | Play / pause |
| `←` / `→` | Seek ∓5 s (`Shift` = ±10 s) |
| `↑` / `↓` | Volume ±5 % |
| `Ctrl+←` / `Ctrl+→` | Previous / next playlist entry |
| `A` / `Shift+A` | Cycle aspect ratio forward / backward |
| `V` | Subtitles on / off |
| `,` / `.` | Step one frame back / forward |
| `P` / `F` / `Tab` / `S` | Playlist · fullscreen · OSD · screenshot |
| `Delete` / `Shift+Delete` | Remove the current entry / move the file to trash |
| `Menu` / `F10` | Right-click menu (keyboard-navigable) |
| `Ctrl+1/2/3/4` / `Ctrl+0` | Upscaling: off / 2× / 3× / 4× / auto |
| `Ctrl+Shift+1/2/3/4` / `Ctrl+Shift+0` | Interpolation: off / 2× / 3× / 4× / cycle the output cap (48·60·120) |
| `Ctrl+H` | SDR→HDR10 upconversion on / off |
| `Z` / `Shift+Z` / `Ctrl+Alt+Z` | Subtitle delay −50 ms / +50 ms / reset |
| `Ctrl++` `Ctrl+-` / `Ctrl+Alt+0` | Audio delay +50 ms / −50 ms / reset |
| `Ctrl+Q` | Quit |
| `J` / `K` / `L` | 3D or single-eye mode: layout · eye order · full/half |

The right-click menu holds the rest — tracks and network streams, subtitle/audio delay,
**Picture processing** (deinterlace, rotation), 3D and **About**. Every option, the JSON IPC
commands and the standalone `mpv-vsr` CLI: [wiki: Usage](https://github.com/zhangmq/vsr-player/wiki/Usage).

## Documentation

- **Wiki** — [Installation](https://github.com/zhangmq/vsr-player/wiki/Installation) ·
  [Usage](https://github.com/zhangmq/vsr-player/wiki/Usage) ·
  [Video Processing](https://github.com/zhangmq/vsr-player/wiki/Video-Processing) ·
  [3D and Single-Eye](https://github.com/zhangmq/vsr-player/wiki/3D-and-Single-Eye) ·
  [Blu-ray and Playlists](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists) ·
  [Troubleshooting](https://github.com/zhangmq/vsr-player/wiki/Troubleshooting) ·
  [Development](https://github.com/zhangmq/vsr-player/wiki/Development)
- [`docs/`](docs) — engineering notes and measurements (HDR pipeline, VFX SDK, TrueHDR, 3D conversion, …)
- [`docs/third-party-setup.md`](docs/third-party-setup.md) — preparing `third_party/` for source builds

## Status & scope

The video-processing side is feature-complete for its intended scope. Everything else —
window chrome, control layout, hover behaviour, OSD wording — reflects the author's
preference rather than a specification and may change at any time; this README is not a
roadmap.

Development happens on a single GPU generation and a small set of test files, so rough edges
are expected: crashes, artifacts or hangs that were never seen here can still happen on other
combinations. Bug reports and pull requests are welcome. The repository is deliberately
agent-friendly — an AI coding agent can read the pipeline, the mpv patch overlay and the
design records in `docs/` to locate issues quickly.

## License

GPLv2+. The project compiles a patched mpv and links against libmpv, so distributed binaries
are derivative works of mpv and are distributed under the same license. The NVIDIA Video
Effects SDK runtime is NVIDIA proprietary software and is not covered by this project's
license. See [LICENSE](LICENSE).

---

[中文版](README_zh.md)
