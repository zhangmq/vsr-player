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
- **3D on XR glasses** (headline feature) — play 3D videos (side-by-side or top-and-bottom) on XR glasses in 3D mode: fullscreen picture on the glasses, controls stay on the desktop
- **2D output** — watch one eye of a 3D source as a normal full-frame picture, with VSR applied per eye (`vf_eye`)
- **Blu-ray discs** — an `.iso` (or a BDMV directory) is **one playlist entry**; the disc's titles live
  in the right-click **Title** panel (`Title 2 · 1:48:26`, plus a synthetic `Disc menu` row), and the
  disc boots into its own menu by default (Preferences → Disc → Boot into disc menu). HDMV and BD-J
  menus are navigable with the arrow keys, Enter/Esc, the mouse, `Ctrl+M` (root) and `Ctrl+Shift+M`
  (pop-up). BD-J menus need a Java VM plus libbluray's BD-J jar — see
  [the wiki](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists) for what does and does
  not work. 3D Blu-ray (MVC) is out of scope: convert to SBS offline first
- **Hover thumbnails** — the progress bar previews the frame under the pointer, with the time and the chapter name; works for local files and for network streams
- **Everyday player** — NVDEC decode, Vulkan rendering, auto-hide QML UI, playlist, tracks and delay control, loop modes, speed, screenshots, JSON IPC, standalone `mpv-vsr` CLI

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

**0.8.0**

- **Rebased onto mpv 0.42.0 and adopted upstream's title model for discs** — a disc is now
  a **single** playlist entry, and the titles on it live in the menu's "Title" panel (they
  are mpv editions), including the disc's own navigation menu. ⚠ Upgrading: playlists that
  listed one `bd://` entry per title no longer work; just open the ISO again.
- **Fixed: VRAM was eaten up over a long session** (measured 13.2 GB, after which the AI
  engines could no longer load and everything silently bypassed) — TrueHDR rebuilt its
  engine on every size change and on every seek, never returning the memory. Size changes
  now swap images in place and seeks keep the engine: 8 fullscreen round trips stay flat at
  4258–4262 MiB, 20 seeks go 1221→1205 MiB.
- **Fixed: interpolation, upscaling and SDR→HDR10 were all dead** — a build change left the
  VFX filters compiled but unregistered, so mpv dropped the whole filter chain while playback
  looked normal. Filters register again, and a rejected chain now logs an error instead of
  failing silently.
- **Fixed: deinterlace "force → auto" did not switch off** — a progressive source kept being
  delivered at the field rate after going back to auto, so a ×2 interpolation stayed above the
  60 fps cap forever.
- **Quality shortcuts** — `Ctrl+1/2/3/4` = upscaling off/2×/3×/4×, `Ctrl+0` = auto;
  `Ctrl+Shift+1/2/3/4` = interpolation off/2×/3×/4×, `Ctrl+Shift+0` cycles the interpolation
  output cap (48/60/120); `Ctrl+H` toggles SDR→HDR10. Each change shows a short toast at the
  bottom (one per eye in 3D). ⚠ **`Ctrl+0` used to reset the subtitle delay — that moved to
  `Ctrl+Alt+Z`.**
- **OSD reorganised** — `Source` carries the content-side HDR state (content peak, whether
  upconversion runs), `Output` the real output mode (`HDR10 · BT.2020/PQ · display 380nit`),
  and a new `TrueHDR` row; the VSR/FRUC/TrueHDR status segments now always carry the cost
  (`mode=active cost=…`) and show just `off` when the stage is off.
- **A leaner, scrollable context menu** — Preferences → Interface gained "Show 3D menu"; a
  menu taller than the window scrolls (▲/▼, wheel and keyboard) instead of being cropped;
  slider knobs no longer shift under the Basic style.
- **Explicit out-of-VRAM / driver failures** — playback stops and shows a card: the VRAM card
  names the two likely causes (VFX settings too high / a VRAM leak in the app), the driver
  card points at the log. No more silent bypassing.
- **Builds without an NVIDIA GPU** — source builds accept `--no-rtx` (`-Dno_rtx=true`): the
  CUDA/VFX part is not compiled, so the player starts on a machine without an N card (the AI
  features are unavailable). Meant for testing and packaging checks.

**0.7.3**

- **Fixed: dragging the volume slider stuttered the video** — the slider saved the
  setting on every movement, and each settings write rewrites the whole configuration
  file synchronously on the GUI thread (which is also the render thread): measured
  19 ms per write with the 1.5 MB file, ~6 ms with the 7 KB one, and now nothing is
  written while dragging. Volume (and the TrueHDR sliders) persist when the interaction
  ends.
- **Configuration file shrank from 1.5 MB to 7 KB** — track memory (1.2 MB) moved to its
  own `track-memory.json`; the legacy `playlist` key (300 KB) was migrated to the
  existing m3u8 snapshot; temporary `edl://` / `memory://` subtitle URLs are no longer
  stored (a single bilibili entry was 281 KB on its own).
- **Fixed: the "cannot play" card stayed on screen after the playlist moved on** — an
  empty folder or an unreadable file used to set a sticky failure state; the next entry
  could not clear it because the handler that would have done so sat behind an
  unreachable duplicate branch. Any successful load now clears it.
- **Playlist failures no longer interrupt playback** — entries mpv could not open are
  marked in the list (`(unplayable)` / `(empty folder)`, dimmed) and mpv decides whether
  to continue. The card is shown only when the failed item is the only entry, and its
  text comes from our own translation of the mpv error code, not from mpv's English
  string.
- **Volume OSD no longer shifts or flickers** — the percentage label keeps a fixed width,
  so `5%` → `100%` no longer moves the icon and the bar; and the UI now observes mpv's
  volume directly instead of keeping its own copy, so holding the volume keys no longer
  replays older values (measured: 31 backwards steps in a 5 s hold before, 0 after).

**0.7.2**

- **Fixed: the player would not start after a system update** — sndio 1.11.0 renamed its
  library (`libsndio.so.7` → `libsndio.so.9`), so the dynamic loader aborted before the
  player could run. The `full` package now carries `libsndio`.
- **Clearer dependency failures** — alongside the existing `COMPONENTS.md` table, the
  package now ships `lib/vsr-player/deps.manifest` (one line per required SONAME, which
  binary needs it, and the build-machine path). `install.sh` verifies it and lists *every*
  missing entry with its owner, instead of the previous five raw loader lines whose text
  only mentioned FFmpeg/CUDA/Qt.

**0.7.1**

- **Fixed: picture freezes on the first fullscreen switch** — video and audio keep
  running but the picture stops updating until the window is resized or fullscreen
  is left. Caused by a Qt 6.12.0 defect on the Vulkan + Wayland path (upstream
  QTBUG-151831, fixed in 6.12.1); this package ships the fixed Qt library and
  enables it only when your host Qt needs it.
- **Fixed: closing the player leaves the process (and the terminal) behind** —
  same driver trigger, a second Qt 6.12.0 defect (upstream QTBUG-150279, fixed in
  6.12.1). This package ships that fix as well.

**0.7.0**

- **Hover thumbnails** — hovering the progress bar shows a thumbnail of that position, 192
  logical pixels wide and rendered at the display scale, so it stays sharp on HiDPI. Local
  files and network streams alike (the address and headers already resolved are reused, so
  no second extraction); a failed fetch is retried on the next hover. Switch it off in the
  menu: **Interface → Thumbnails**.
- **About** — the right-click menu ends with **About**: icon, program name, version, licence
  and a clickable repository link.
- **New application icon** — transparent background, pixel tiles fading into a sharp
  triangle; it is the launcher/taskbar icon and the one the About dialog shows.

**0.6.0**

- **The right-click menu is the control centre** — video/audio/subtitle tracks, network
  stream selection, subtitle and audio delay, alongside the picture-processing and 3D
  blocks; fully keyboard-driven.
- **One key map** — every shortcut lives in a single table, so 2D playback, 3D presentation
  and menu navigation cannot drift apart.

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
