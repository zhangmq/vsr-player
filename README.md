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
- **AI frame interpolation** — VFX `VideoFrameGeneration` ×2/×3/×4, quality hot-switchable (`vf_vfg`), optional portrait interpolation (`--fruc-portrait-rotate`)
- **10-bit / HDR end to end** — RGB10A2 through the AI stages (8-bit sources are promoted to RGB10A2 inside VSR/VFG, and 8/10-bit YUV reaches TrueHDR as RGB10A2 on SDK 1.3.1), automatic HDR10 output for HDR content, opt-in SDR→HDR10 upconversion (`vf_truehdr`)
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

**0.8.5**

- **Portrait interpolation** — an optional VFG mode that avoids the engine's slow portrait
  path. Enable **Portrait interpolation** in the VFX panel, or use
  `--fruc-portrait-rotate on|off`; it is off by default. 1080p portrait VFG Medium drops
  from ~7 ms to ~2 ms per output frame, and a portrait 4K VSR 2× + VFG chain from 33–40 ms
  to 4–5 ms; landscape input is untouched.
- **Fixed: over-budget VSR/VFG no longer collapses display to single-digit fps** — when the
  audio clock outruns the filter chain, late source frames are now dropped before the VFX
  chain instead of at the VO, so the picture keeps moving at the achievable rate (40 fps
  for a 23 ms VSR case, 60 fps for an over-budget VSR+VFG chain) with zero VO drops. This
  is frame skipping, not automatic quality reduction.
- **Fixed: MPEG-4 Part 2 now uses NVDEC hardware decoding** — MPEG-4/Xvid files had been
  forced to software decode because `mpeg4` was missing from the hwdec whitelist.
- **Docs** — refreshed the VSR comparison screenshot with a 720p anime frame and its CC BY
  3.0 credit; documented portrait interpolation and its CLI/RPC controls.

**0.8.4**

- **Fixed: the player failed to start after a system `libdisplay-info` upgrade** — both the
  `standard` and `full` packages now ship `libdisplay-info`, so a system SONAME bump
  (`.so.3` → `.so.4`) no longer prevents startup.
- **Fixed: normal playback OSD was affected by the 3D height scaling** — the 2D aspect,
  volume and quality toasts now keep Qt's normal DPI scaling; only the per-eye OSD on the
  3D glasses screen scales with the window height.
- **Fixed: the quality/VFX panel could leave the window or be cut off in a small window** —
  the panel is kept inside the window and repositioned on resize; when it does not fit it
  narrows, its button rows wrap, and its content scrolls (the scrollbar appears only when
  the content actually overflows). The SDR→HDR10 advanced dialog gets the same treatment.
- **Fixed: the playlist scrollbar was shown even when the list fit** — it now appears only
  when the list actually needs to scroll.
- **Settings memory cleaned up** — speed is now session-only and no longer survives a
  restart; volume is global and is no longer overridden per file; mpv's resume state keeps
  only the playback position, while track/subtitle/delay/network-stream choices live in the
  player's own per-file memory.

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

## Screenshots

<p align="center">
  <img src="docs/images/player-screenshot.jpg" width="760" alt="Player UI">
</p>

**VSR comparison** — original 720p (left) and the same frame at 4× High (right):

<p align="center">
  <img src="docs/images/yuzusoft-op_orig.jpg" width="49%" alt="Original 720p frame from Yuzusoft OP">
  <img src="docs/images/yuzusoft-op_vsr.jpg" width="49%" alt="VSR 4x upscaled frame">
</p>

*Frame from Yuzusoft「サノバウィッチ」OPムービー by yuzusoft公式チャンネル, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), via [Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Yuzusoft_%22Sabbat_of_The_Witch%22_OP_Movie.2015_(%E3%82%86%E3%81%9A%E3%82%BD%E3%83%95%E3%83%88%E3%80%8C%E3%82%B5%E3%83%8E%E3%83%90%E3%82%A6%E3%82%A3%E3%83%83%E3%83%81%E3%80%8DOP%E3%83%A0%E3%83%BC%E3%83%93%E3%83%BC).webm). Frame extracted at 58.9s; right image upscaled 4× with VSR. See [image credits](docs/images/CREDITS.md).*

## Quick start

**Source build** (recommended — the binaries match your system libraries by construction):

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# prepare third_party/ first: see docs/third-party-setup-en.md
./scripts/build-from-source.sh
```

Installer and build-script messages follow the system locale; set `VSR_LANG=en` or
`VSR_LANG=zh` to force English or Chinese.

**Prebuilt tarball** — `standard` is a **thin package (~7 MB)**: it ships the players,
libmpv, libdisplay-info, the two Wayland helper modules and a machine-readable
dependency manifest. FFmpeg, the media stack, CUDA, libplacebo and **Qt ≥ 6.12** come from
your system, and `install.sh` refuses to install when
the system cannot satisfy a manifest entry — naming the missing library, what needs it, and
the distro-specific command that would install it (nothing is installed automatically):

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # installs into ~/.local, no sudo
```

The prebuilt tarball installs a **VSR Player** launcher entry and can be used as the default
video/audio handler. An **x86_64 AppImage** is built with `scripts/build_appimage.sh`. It
bundles its user-space stack — glibc and its loader, Qt, FFmpeg, libplacebo, Mesa's
user-space OpenGL/Vulkan/VA-API drivers, the Vulkan loader and the other application
libraries — so the distribution's own glibc, Qt and FFmpeg are not used, and FUSE is not
required. The host provides only the kernel-coupled and service layer: kernel, modules and
firmware; the NVIDIA proprietary driver (including its Vulkan/OpenGL/CUDA/NVDEC
libraries); and the desktop/audio services. The system CA trust store is still needed for
the in-app VFX download. On NVIDIA the system's driver must match its
kernel module; on AMD/Intel the Mesa user-space drivers are bundled while the kernel driver
and firmware still come from the system. A working Vulkan 1.4 driver is required, and AI
features additionally need a supported NVIDIA GPU and driver. See
[wiki: Installation](https://github.com/zhangmq/vsr-player/wiki/Installation) for the exact
boundary. VFX is optional in every package: the AppImage/GUI offers the
pinned runtime download on startup when VFX is missing (or later from the VFX panel), and
`install.sh` asks before downloading; non-interactive installs skip VFX unless
`--accept-vfx-license` is passed. The player itself works normally without VFX. Packaging
variants, manual builds and version compatibility:
[wiki: Installation](https://github.com/zhangmq/vsr-player/wiki/Installation).

## Requirements

| | Minimum | Notes |
|---|---|---|
| GPU | RTX 20-series | VSR needs RTX 20+; the default interpolation backend needs **Ada/Blackwell** (Ampere+ for the frozen RIFE source build) |
| Driver | 570.190+, 580.82+ or 590.44+ (newer branches accepted) | Required by the pinned VFX SDK 1.3.1; Wayland works out of the box |
| VFX SDK | 1.3.1 (`nvidia-vfx` 0.2.1.0, pinned), optional | When missing, the AppImage/GUI offers the download on startup and from the VFX panel. `install.sh` asks first; non-interactive installs download only with `--accept-vfx-license`. SHA-256 verified, never into a Python environment. GUI downloads also need a system CA store (e.g. `ca-certificates`) |
| Qt | 6.11+ for source builds; 6.12+ for the standard tarball | The AppImage and the prebuilt `full` tarball bundle Qt; the AppImage needs no system Qt |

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
- [`docs/third-party-setup-en.md`](docs/third-party-setup-en.md) — preparing `third_party/` for source builds
  (中文：[third-party-setup.md](docs/third-party-setup.md))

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
