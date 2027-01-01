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
- **AI frame interpolation** — VFX `VideoFrameGeneration` ×2/×3/×4 with hot-switchable quality (`vf_vfg`), optional portrait interpolation (`--fruc-portrait-rotate`)
- **10-bit / HDR end to end** — RGB10A2 through the AI stages (8-bit sources are promoted to RGB10A2 inside VSR/VFG, and 8/10-bit YUV reaches TrueHDR as RGB10A2 on SDK 1.3.1), automatic HDR10 output for HDR content, opt-in SDR→HDR10 upconversion (`vf_truehdr`)
- **Dolby Vision** — reshape to PQ/BT.2020 on CUDA, Vulkan or software paths; works with rotation, single-eye output and thumbnails
- **Network video** — yt-dlp streams pick a resolution up to the primary display's physical short edge, prefer the best codec the GPU can decode in hardware, and can step down automatically when playback falls behind
- **3D on XR glasses** — play 3D videos (side-by-side or top-and-bottom) on XR glasses in 3D mode: fullscreen picture on the glasses, controls stay on the desktop. Everything else (Blu-ray ISO, 2D output, rotation, playlist naming) is supporting work around it
- **2D output** — watch one eye of a 3D source as a normal full-frame picture, with VSR applied per eye (`vf_eye`)
- **Blu-ray ISO** — `.iso` behaves like a folder/m3u: mpv expands it into titles, the player shows them with names and durations
- **Everyday player** — NVDEC decode, Vulkan rendering, auto-hide QML UI, playlist, loop modes, speed presets and 0.1× steps, screenshots, JSON IPC, standalone `mpv-vsr` CLI

## Recent additions

### 0.8.5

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

### 0.8.4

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

## Screenshots

![Player UI](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/player-screenshot.jpg)

**VSR comparison** — original 720p, and the same frame at 4× High:

![Original 720p frame](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/yuzusoft-op_orig.jpg)
![VSR 4x upscaled frame](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/yuzusoft-op_vsr.jpg)

*Frame from Yuzusoft「サノバウィッチ」OPムービー by yuzusoft公式チャンネル, [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), via [Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Yuzusoft_%22Sabbat_of_The_Witch%22_OP_Movie.2015_(%E3%82%86%E3%81%9A%E3%82%BD%E3%83%95%E3%83%88%E3%80%8C%E3%82%B5%E3%83%8E%E3%83%90%E3%82%A6%E3%82%A3%E3%83%83%E3%83%81%E3%80%8DOP%E3%83%A0%E3%83%BC%E3%83%93%E3%83%BC).webm). Frame extracted at 58.9s; right image upscaled 4× with VSR.*

## Quick start

**Source build** (recommended — the binaries match your system libraries by construction):

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# prepare third_party/ first: see docs/third-party-setup-en.md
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

The prebuilt tarball installs a **VSR Player** launcher entry and can be used as the default
video/audio handler. An **x86_64 AppImage** is built with `scripts/build_appimage.sh`; it
bundles its user-space stack (glibc, Qt, FFmpeg, libplacebo, Mesa, the Vulkan loader, ...),
so it does not use the distribution's glibc/Qt/FFmpeg and needs no FUSE. Only the
kernel/modules/firmware, the NVIDIA proprietary driver, the desktop/audio services, and the
system CA trust store needed by the optional VFX download stay on the host; see
[wiki: Installation](https://github.com/zhangmq/vsr-player/wiki/Installation)
for the driver boundary. VFX is optional: the AppImage/GUI prompts to download the pinned
runtime at startup when it is missing (or later from the VFX panel), and `install.sh` asks
before downloading; non-interactive installs skip VFX unless `--accept-vfx-license` is passed.

## Requirements

| | Minimum | Notes |
|---|---|---|
| GPU | RTX 20-series | VSR needs RTX 20+; the default interpolation backend needs **Ada/Blackwell** |
| Vulkan | Hardware Vulkan 1.4 GPU | Software Vulkan (llvmpipe/lavapipe) is not supported |
| Driver | 570.190+, 580.82+ or 590.44+ (newer branches accepted) | Required by the pinned VFX SDK 1.3.1; Wayland works out of the box |
| VFX SDK | 1.3.1 (`nvidia-vfx` 0.2.1.0, pinned), optional | The GUI/AppImage offers the download on startup and in the VFX panel; `install.sh` asks first (non-interactive needs `--accept-vfx-license`). SHA-256 verified, never into a Python env; the GUI download needs a system CA store |
| Qt | 6.11+ for source builds; 6.12+ for the standard tarball | The AppImage and `full` tarball bundle Qt; build the `full` variant if your distro ships older Qt |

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
- [`docs/third-party-setup-en.md`](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup-en.md) — preparing `third_party/` (中文: [third-party-setup.md](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md))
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
