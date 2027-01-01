# Installation

> [中文](Installation-zh) · English

Three paths, in order of preference.

## Requirements

| Component | Requirement | Applies to |
|-----------|-------------|------------|
| GPU | NVIDIA RTX 20-series or newer for VSR; frame interpolation needs **Ada/Blackwell** for the default VFG backend (the frozen RIFE source-build backend needs Ampere+ with FP16 Tensor Cores) | all |
| Vulkan | Hardware Vulkan 1.4 GPU with `VK_KHR_swapchain`, `VK_KHR_external_memory_fd` and `VK_KHR_external_semaphore_fd`; software Vulkan (llvmpipe/lavapipe) is not supported | all |
| Driver | 570.190+, 580.82+ or 590.44+ (newer branches accepted) for the pinned VFX SDK; requires CUDA. Wayland works out of the box — DRM modeset is enabled by default on modern drivers | all |
| VFX SDK | NVIDIA VFX SDK **1.3.1** (`nvidia-vfx` 0.2.1.0 wheel, pinned), **optional** — provides VSR, VFG **and** TrueHDR, including RGB10A2 input for 10-bit SDR. `install.sh` offers the pinned wheel from NVIDIA's official index (`pypi.nvidia.com`) and verifies its SHA-256, never into a Python environment; the GUI/AppImage prompts at startup when the runtime is missing, and the VFX panel has a download entry. Non-interactive `install.sh` downloads only with `--accept-vfx-license`. GUI downloads need a system CA trust store (e.g. `ca-certificates`) | all |
| Qt | 6.11+ for source builds; 6.12+ for the standard tarball (Quick, QuickControls, Vulkan) | source build / standard tarball (the prebuilt `full` tarball bundles Qt) |
| C++ compiler | GCC 13+ (C++20) | source build |
| Build | meson, ninja, CUDA Toolkit (auto-detected via `CUDA_HOME`/`CUDA_PATH`, `/opt/cuda`, `/usr/local/cuda`), **libplacebo ≥ 7.387.0**, Vulkan ≥ 1.4.309, Wayland ≥ 1.23, ffnvcodec ≥ 11.1.5.1, glslc, xxd, **libarchive ≥ 3.4**, Qt Network + its TLS plugin (mpv v0.42.0 / source-build requirements); TensorRT (`trtexec`) only to build the frozen RIFE backend | source build |

Third-party SDKs (NvVFX headers/runtime, MDI icon font, mpv source) are **not** bundled in
the repository — see
  [docs/third-party-setup-en.md](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup-en.md)
to prepare `third_party/` (needed for source builds).

The build helpers discover CUDA and Qt 6 paths from the environment and common
distribution layouts (`/opt/cuda`, `/usr/local/cuda`, `/usr/lib/qt6`,
`/usr/lib64/qt6`); no manual system symlinks are needed. Fedora 46 ships
libplacebo 7.387.0; Fedora 45 and Ubuntu 24.04 package older versions and
therefore need a newer libplacebo built from source. Ubuntu 24.04 also ships
Qt 6.4, Vulkan 1.3.275 and Wayland 1.22, all below the source-build minimums:
prepare Qt 6.11+, libplacebo 7.387+, Vulkan 1.4.309+ and Wayland 1.23+. FFmpeg
6.1.1, ffnvcodec (`libffmpeg-nvenc-dev`), glslc and xxd are available as system
packages. Source builds also need Qt's private development headers (`rhi/qrhi.h`,
and `qpa/qplatformwindow_p.h` for the Wayland idle-inhibit module): install
`qt6-qtbase-private-devel` on Fedora or `qt6-base-private-dev` on Debian/Ubuntu;
Arch's `qt6-base` already includes them.

Source builds have been tested with Qt 6.11.2 (Ubuntu 24.04) and Qt 6.12.1
(Fedora 46 / Arch). The standard tarball still requires Qt 6.12+ because it is
built against Qt 6.12.

## Option A (recommended): build from source

Build on your own machine: the resulting binaries **match your system libraries by
construction**, so a system upgrade is fixed by re-running the same command — no
"stale soname → won't start" class of breakage (which this project hit for real when
libcdio/libbluray were upgraded).

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# 1) prepare third_party/ per docs/third-party-setup-en.md
#    (MDI font, mpv source; VFX runtime can be fetched by install.sh;
#     RIFE ONNX only for -Dfruc_backend=rife)
./scripts/build-from-source.sh
```

One command does it all: dependency self-check → build libmpv + client → install to
`~/.local` (no sudo) → record a dependency snapshot. The VFX runtime is **optional**. If it
is missing, the installer shows NVIDIA's license notice and asks before downloading the
pinned wheel from **NVIDIA's official index** (~0.6 GB wheel, ~1.1 GB once extracted).
Unattended installs download it only with `--accept-vfx-license`; without it, or if you
refuse, the VFX runtime is skipped and the player install still succeeds. You can install
the same pinned runtime later from the app (startup prompt or VFX panel). Add `--no-vfx` to
skip it, plus `--no-install` / `--jobs N`.

Installer and build-script messages follow the system locale; set `VSR_LANG=en` or
`VSR_LANG=zh` to force English or Chinese.

**After a system upgrade** (Qt/FFmpeg/media-library soname changes break stale binaries):

```bash
./scripts/check-deps.sh              # shows drift (build-time snapshot vs current system libs)
./scripts/build-from-source.sh       # rebuild with one command
```

### Building libplacebo when the distro package is too old

Source builds require **libplacebo ≥ 7.387.0** (the mpv v0.42.0 requirement). Fedora 46
already ships a matching version; older distros such as Fedora 45 and Ubuntu 24.04 need a
local build.

First prepare the other source dependencies listed above (especially Vulkan ≥ 1.4.309,
libplacebo's shader-compiler dependency shaderc or glslang, and the lcms2 development
package). The libplacebo repository uses git submodules, so clone it recursively; a release
tarball alone lacks glad/jinja and Meson configuration will fail:

```bash
git clone --branch v7.387.0 --recurse-submodules https://github.com/haasn/libplacebo.git
cd libplacebo
meson setup build --prefix=/usr/local --buildtype=release \
  -Ddemos=false -Dtests=false
ninja -C build
sudo ninja -C build install
sudo ldconfig
pkg-config --modversion libplacebo
```

The last command must report ≥ 7.387.0. If `pkg-config` cannot find it, add the directory
containing its `*.pc` files to `PKG_CONFIG_PATH` (for example
`/usr/local/lib/x86_64-linux-gnu/pkgconfig`), then run `./scripts/build-from-source.sh`.
The repository's build/install scripts do **not** build libplacebo; install or build it
yourself when the distro package is older than required. Optional Dolby Vision support
needs libdovi ≥ 1.6.7; without it libplacebo still builds, but omits DV reshaping.

## Option B: prebuilt tarball

For when you would rather not compile, or your distro lacks FFmpeg 9.x development packages.

| | standard (thin, ~7 MB) | full (self-contained, ~86 MB) |
|---|---|---|
| What it ships | **thin (~7 MB)**: `vsr-player`, `mpv-vsr`, `libmpv.so.2`, `libdisplay-info.so.<N>` (EDID parser), the two Wayland helper modules (`libvsr-color-feedback`, `libvsr-idle-wayland`), `deps.manifest` (machine-readable list of what the system must provide), `dep-hints.sh` (distro-aware install guidance), `VSR-FFMPEG-MAJOR` (build-time FFmpeg major), icon font, translations, licenses, desktop assets, `COMPONENTS.md` | the same **+ everything that has actually broken on distro upgrades**: FFmpeg ×7, CUDA runtime, Qt6 (libraries / platform plugins / QML modules), the optical-media stack, libplacebo + its shader stack, libmujs, libsndio |
| Comes from the system | **everything else**: FFmpeg 9.x (`libav*`, exact sonames such as `libavcodec.so.63`, verified through `deps.manifest`), CUDA driver/runtime, Vulkan loader, Wayland/X11 client libs, the audio stack (PipeWire/Pulse/ALSA/JACK), the media stack (libcdio/libdvd/libbluray), libplacebo, libass, libarchive, …, plus **Qt ≥ 6.12** | only the ABI that cannot be carried: glibc/C++ runtime, NVIDIA driver, Vulkan loader, DRM/GBM, X11/Wayland client libs, the audio server libraries |
| VFX runtime | **never bundled** (NVIDIA's SLA forbids redistribution) — optional: `install.sh` offers the pinned NVIDIA wheel, and the app can download the same wheel at startup or from the VFX panel; or place it in `~/.local/lib/vsr-player/` yourself | same |
| For | rolling-release distros (Arch/CachyOS/Fedora…) with FFmpeg 9.x and Qt ≥ 6.12 | distros with Qt < 6.12, or when you want a self-contained Qt |

`standard` is thin by contract: system libraries stay on the system, and the package ships
`deps.manifest` — one line per required soname plus what needs it. `install.sh` verifies the
manifest and **refuses to install when something is missing**, printing the missing soname,
its owner, and the command that would install it for your distro (it queries `pacman -F`,
`dnf repoquery --whatprovides`, `zypper what-provides` or `apt-file`; **nothing is installed
automatically**). On pacman it prints `-Syu`, never `-S`, because a partial upgrade is unsafe. `full` flips the default and
carries every library that has actually broken on distro upgrades; only the system ABI
(glibc, NVIDIA driver, Vulkan loader, DRM/GBM, display/audio client libraries) stays
outside. FFmpeg is not bundled in `standard`: the binaries record the exact soname
(`libavcodec.so.63`), so the system must provide that ABI. A different major **cannot** be
bridged: FFmpeg versions every symbol per major (`LIBAVUTIL_61`), so the loader rejects a
foreign major outright (`version 'LIBAVUTIL_61' not found`) and installing the distro's
`ffmpeg` does not help. The package also records the build-time major version so the
installer can explain that mismatch instead of leaving a bare loader error:

- `lib/vsr-player/VSR-FFMPEG-MAJOR` records the FFmpeg major version the package was built
  against; the installer compares it with the target system and warns on mismatch.
- A missing soname is reported explicitly (with a compatibility-symlink fallback that is
  validated with `ldd -r` and rolled back if symbols are missing).
- `ldd` resolving `libmpv.so.2` to a system mpv instead of the bundled one is a hard error —
  that combination "runs" but silently loses every AI stage.
- `COMPONENTS.md` (generated at package time from the artifacts) lists what the package
  carries, what it expects from the system, and the mpv requirement per library.

What that means in practice: a `standard` tarball never breaks because a disc/placebo/sndio
library changed during `pacman -Syu`, but it still wants a reasonably current distro for
FFmpeg and Qt. If your FFmpeg/Qt is older — or you want zero exposure to system media
libraries — use the prebuilt `full` tarball, or build from source (identical trade-off,
compiled locally).

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                         # installs to ~/.local, no sudo
```

Check your Qt with `pkg-config --modversion Qt6Quick`: ≥ 6.12 → standard; otherwise use the
prebuilt `full` tarball (it carries Qt).

### AppImage (x86_64)

`./scripts/build_appimage.sh` (inside the project's Arch build container) produces
`build/vsr-player-<ver>-anylinux-x86_64.AppImage`. It is deployed with quick-sharun and
packed with uruntime, so FUSE is not required: without FUSE it falls back to user
namespaces or to extracting into a temporary directory. Make it executable and run it
directly; no installation and no root is needed.

**Command-line note.** The AppImage runtime consumes the first `--` in the command line as
its own separator. To pass options to mpv, use
`./vsr-player-<ver>-anylinux-x86_64.AppImage -- -- <mpv-opt ...> <video ...>`; a
non-AppImage launch uses a single `--`. The AppImage's `--help` also mentions this.

**Bundled.** glibc and its loader, gconv/NSS modules and all user-space libraries the
application needs: Qt 6.12.1 (official binary, with its ICU 73), FFmpeg 9.1, libplacebo
7.387, libxml2 2.15.4 with ICU 78, libmpv and the media/audio stacks, the Vulkan loader,
Mesa's user-space OpenGL/Vulkan/VA-API drivers, the VA-API/VDPAU client libraries, and the
CUDA runtime used by the AI filters (libnvrtc, its builtins and libcudart). The
distribution's own glibc, Qt, FFmpeg and Mesa are not used.

**Host boundary.** The following stay on the system: the kernel, its modules and firmware;
the NVIDIA proprietary driver (libcuda, NVIDIA's Vulkan/OpenGL/EGL drivers, NVDEC/NVENC,
...); the display server (Wayland compositor or X11); the audio server (PipeWire/PulseAudio)
and other system services (D-Bus, systemd, ...). On NVIDIA the driver must match the
installed kernel module. On AMD/Intel the bundled Mesa user-space driver needs a working
kernel driver and firmware from the system. This is the one boundary that prevents a single
file with zero host requirements: drivers and firmware are tied to the kernel.

**Requirements.** x86_64 Linux; a hardware Vulkan 1.4 GPU with
`VK_KHR_external_memory_fd` / `VK_KHR_external_semaphore_fd` (NVIDIA: the host driver;
AMD/Intel: the bundled Mesa on top of the host kernel driver/firmware; software Vulkan such
as llvmpipe/lavapipe is not supported); a system CA trust
store for the in-app NVIDIA VFX download (for example `ca-certificates`). The player itself
does not need an NVIDIA GPU. AI features require an NVIDIA Turing or newer GPU and driver
570.190+ / 580.82+ / 590.44+; with a working Vulkan driver but no compatible NVIDIA GPU or
driver the player still runs and only the AI features are unavailable.

**Build notes.** The build runs as root in a disposable standard Arch container (not
CachyOS: its glibc/start files require x86-64-v3 and would make the result unusable on older
CPUs). It needs the official Qt 6.12.1 tree at `QT_PREFIX`, a CUDA Toolkit, Arch's FFmpeg
9.x/libplacebo 7.387, an LLVM-free Mesa build, and libdvdread 7.1.1 (mpv v0.42.0 does not
build against 7.1.2). The header of `scripts/build_appimage.sh` lists the details. The
script statically checks the deployed AppDir for a complete NEEDED closure, absence of
NVIDIA driver/VFX libraries, the bundled glibc pieces and baseline x86-64 ISA requirements;
it does not run the application.

The AppImage is a normal player without VFX. When the runtime is missing, the GPU/driver
passes the VFX requirement, and a CA trust store is present, the app shows a
**"Download NVIDIA VFX runtime?"** dialog at startup; it does **not** download automatically.
Choose **Later** to keep using the player. The prompt returns on later launches while the
runtime is still missing unless **Don't show on next startup** is ticked in the dialog;
the VFX panel always exposes a download entry, and opening that dialog again allows
clearing the option. The download
uses the same pinned `nvidia-vfx 0.2.1.0` wheel and SHA-256 verification as `install.sh`;
NVIDIA's terms apply to the SDK, and the app does not accept those terms on your behalf. If
the GPU/driver is unsupported or the CA store is missing, the dialog explains why and
disables Download. Installation goes to `~/.local/lib/vsr-player/` and
`~/.local/nvidia_vfx.libs/`, with no sudo; the VFX libraries themselves are never part of
the AppImage. The AppImage bundles the Qt TLS backend used for the download; the system must
provide the CA certificates and the NVIDIA driver.

**Building without an NVIDIA GPU** — `bash scripts/build-from-source.sh --no-rtx`
(`-Dno_rtx=true` for the mpv build) leaves the CUDA/VFX part out entirely, so the binary
starts on a machine without an N card. The AI features are absent by construction; this is
meant for testing the player shell and for packaging checks. The floor is 6.12 because the package is built with **Qt
6.12.0**, and Qt 6 binary compatibility is **one-way** (a package built with 6.x runs on
6.x and newer 6.y, not on older ones).

**Prebuilt packages on machines without an NVIDIA GPU** — the distributed tarballs link
nothing from CUDA: `libmpv` resolves the driver and NVRTC at runtime (`cuda-dyn` in the
log), so they install and start on AMD/Intel hosts too. The AI filters fall back to
passthrough and the quality menu is disabled; `install.sh` only warns about the missing
driver instead of aborting. VFX is optional and can be installed later from the app on a
machine that gains a supported GPU; the startup prompt only appears when AI is available.

**The optional `-rife` package is discontinued** (as of 0.4.0): the RIFE backend is frozen
and no longer shipped as a prebuilt tarball. It remains available as a source-build option —
`./scripts/build-from-source.sh --fruc-backend=rife`, or
`./scripts/build_release.sh --fruc-backend=rife` to package it yourself — which matters for
Ampere and older GPUs, since the default VFG backend requires Ada/Blackwell.

The installer also sets up **desktop integration**: a **VSR Player** entry appears in the
application menu/launcher (pinnable to the taskbar, usable as the default handler for
video/audio files; `.iso` images show up in "Open with" as well — the entry only declares the
capability, it never takes the default handler over). The package carries the application icon in two forms — a scalable SVG
and a 512 px PNG — installed into `~/.local/share/icons/hicolor/{scalable,512x512}/apps/`,
which is what the launcher, taskbar and file manager show. `data/vsr-player.svg` is the
single source: `scripts/render-icon.sh` regenerates the PNG from it, and that same PNG is the
one embedded in the **About** dialog, so the two never diverge.

- The **VFX runtime** (~0.6 GB wheel, ~1.1 GB extracted) is **not** bundled (NVIDIA's SLA
  forbids redistribution): `install.sh` downloads and extracts it from **NVIDIA's official
  index `pypi.nvidia.com`** (plain curl, no pip, no system changes), or you can place it in
  `~/.local/lib/vsr-player/` manually.
- Packaging uses "explicit core set + auto-discovered media stack + **closure check at
  package time**": any dependency that is neither bundled nor on the system allowlist fails
  the build, so a broken tarball cannot ship silently.
- Both variants also rely on ordinary distro components: the Vulkan loader, Wayland/X11
  client libraries, and mpv/FFmpeg optional deps (libass, libplacebo, libmujs, liblcms2,
  libwebp, libopenjp2, the 1394 capture libs, …) — all validated by the closure check.

## Option C: manual build (development/debugging)

1. **Prepare `third_party/`** — NvVFX SDK headers/runtime, MDI icon font, mpv source,
   CUDA 12 archive; RIFE ONNX asset only for `-Dfruc_backend=rife`: follow
   [docs/third-party-setup-en.md](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup-en.md).
2. **Build and run:**

```bash
./scripts/build_mpv.sh          # merge src/mpv overlay → third_party/mpv, build libmpv + filters
ninja -C build                  # build the Qt client
./build/src/client/vsr-player <video-or-directory>
```

Notes / gotchas:

- **mpv patch scheme**: `third_party/mpv` is the pristine base; `src/mpv/` is the overlay
  (mirrors the mpv tree, only modified files). After editing anything under `src/mpv/` you
  **must** re-run `./scripts/build_mpv.sh` — `build/mpv` is a *merged copy*, and running
  `ninja` on it alone silently keeps the stale copy.
- **`build_mpv.sh` output is grep-filtered** — a failed compile can be hidden. Confirm the
  build finished by checking for the final "Done" line.
- **Don't `cd build` and then use `./build/...`** — relative paths break. Stay at the
  repository root or use absolute paths.
- **After system library upgrades** (FFmpeg, Qt, TensorRT, libcdio, … — pacman/apt) stale
  binaries link the old sonames and fail to start: run `./scripts/build-from-source.sh`, or
  manually `./scripts/build_mpv.sh` + `ninja -C build`. `./scripts/check-deps.sh` compares
  against the build-time snapshot and tells you whether a rebuild is needed.
- **RIFE engine** (frozen backend, source builds only): built with the system `trtexec` via
  `bash tests/fruc/build_rife_full_engine.sh` (dynamic-shape FP16, `--hardware-compat on`
  for cross-architecture). Requires the RIFE ONNX asset in `third_party/rife/`.
- **Development install**: `./scripts/install.sh` works from a repository checkout too (dev
  mode — picks up the build tree automatically, no tarball needed). Add `--dev` to force the
  dev tree when a stale `build/client-dist` exists.
- **Distributable build**: `./scripts/build_release.sh [--variant=standard|full]
  [--fruc-backend=vfg|rife]` — release build + `$ORIGIN`-relative RPATH + dependency
  collection + closure check + tarball. Both variants are distributed: `--variant=standard`
  is the thin package, `--variant=full` bundles Qt and the media stack for distros with
  Qt < 6.12.
  `build_mpv.sh`/client builds accept `MPV_BUILD_DIR`, `BUILDTYPE`, `DIST_RPATH` env
  overrides (used by the release scripts).

## Version compatibility

| Component | Binding | If mismatched |
|-----------|---------|---------------|
| **VFX SDK ↔ driver** | The pinned SDK (wheel 0.2.1.0) requires Linux driver 570.190+, 580.82+ or 590.44+; an old driver + this VFX → VSR fails to load | Upgrade the driver, or install an older VFX wheel manually (below) |
| **RIFE engine ↔ TensorRT** (frozen backend, source builds only) | Engine files embed the exact TRT version that built them — deserialization fails on version mismatch (verified in both directions) | Rebuild the engine with your system TRT (`bash tests/fruc/build_rife_full_engine.sh`), or install a matching TRT. The VFX SDK's own TRT 10 libs coexist with RIFE's TRT 11 in one process (RTLD_LOCAL isolation). Not applicable to the default VFG backend |
| **Qt** | Hard requirement ≥ 6.12 for the source build and the standard tarball | Upgrade the system Qt, or use the prebuilt `full` tarball (bundles Qt) |
| **GPU** | VSR needs RTX 20+; the default VFG interpolation backend needs **Ada/Blackwell**, the frozen RIFE source-build backend needs Ampere+ | Older GPUs: VSR works, interpolation is unavailable (passthrough) |
| **Driver** | 570+ for VFX | Upgrade, or pin an older VFX wheel |

### VFX SDK version and manual pinning

`install.sh` and the in-app downloader use the pinned `nvidia-vfx` **0.2.1.0** wheel (SDK
1.3.1.0, SHA-256 verified) when the VFX runtime is missing. Neither overwrites an existing
runtime, and neither follows newer upstream releases; updating the pin is an explicit
project change. Everything lives under `~/.local/lib/vsr-player/`, so manually replacing
those files is still the supported way to switch versions.

```bash
# 1) list available wheels (they live on NVIDIA's index, not pypi.org)
curl -s https://pypi.nvidia.com/nvidia-vfx/ | grep -oE 'nvidia_vfx-[0-9.]+-[^"#]*\.whl' | sort -u

# 2) download a specific version's wheel (pip download only fetches; no install)
#    example: the currently pinned version
pip download --no-deps --dest /tmp/vfx nvidia-vfx==0.2.1.0 --index-url https://pypi.nvidia.com

# 3) extract into the app's lib dir + the sibling dir the VFX libs' RPATH expects
cd /tmp/vfx && unzip -o nvidia_vfx-*.whl
cp nvvfx/libs/* ~/.local/lib/vsr-player/
mkdir -p ~/.local/nvidia_vfx.libs && cp nvidia_vfx.libs/* ~/.local/nvidia_vfx.libs/
```

After a manual replacement, recreate the unversioned symlinks if needed (see
[third-party setup](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup-en.md#symlinks);
`install.sh` does this automatically). The pinned SHA-256 is recorded in `scripts/install.sh`.

`wheel ≥ 0.2.0.0` also ships `nvidia_vfx.libs/` (`libcudart-<hash>.so.*`); the VFX
libraries carry `RPATH $ORIGIN/../../nvidia_vfx.libs`, so that directory must land next to
the app's lib dir (as above) or the VFX chain fails to load.
