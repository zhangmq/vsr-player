# Third-Party Dependency Setup

English | [中文](third-party-setup.md)

> **Copyright note**: The contents under `third_party/` are copyright-sensitive
> materials and are **not tracked in source control**. Developers prepare them
> locally as described below. `.gitignore` excludes the entire directory.

## CUDA Toolkit

Install from distribution packages:

```bash
# Arch Linux
sudo pacman -S cuda
```

Headers are at `<CUDA_ROOT>/include/`; runtime libraries are at
`<CUDA_ROOT>/lib64/` (or `lib/`). The build scripts check `CUDA_HOME`,
`CUDA_PATH` and `CUDA_DIR` in order, then try `/opt/cuda`, `/usr/local/cuda`
and `/usr`. Arch's `/opt/cuda` and Fedora's default `/usr/local/cuda` therefore
work directly, without an `/opt/cuda` symlink.

Source builds also require the CUDA Toolkit to provide `libnvrtc.so.13`
(or `libnvrtc.so`) and `libnvrtc-builtins.so.*`; `scripts/check-deps.sh`
checks for them and fails if they are missing. Development builds add the
detected CUDA lib directory to `libmpv`'s RPATH, so no manual
`LD_LIBRARY_PATH` is needed after installation and CUDA libraries are not
copied into `~/.local`.

CUDA hardware decoding also needs `ffnvcodec` (nv-codec-headers) >= 11.1.5.1.
On Ubuntu 24.04 the package is `libffmpeg-nvenc-dev`; on Fedora it is
`nv-codec-headers`. `--no-rtx` builds do not need it.

## libplacebo

Source builds require **libplacebo >= 7.387.0** (the minimum for
mpv v0.42.0). Check with `pkg-config --modversion libplacebo`. Fedora 46
already provides a matching version; Fedora 45 and Ubuntu 24.04 ship older
versions (Ubuntu 24.04 has 6.338.2) and require you to build 7.387.0 or newer
yourself.

## Other source-build dependencies

mpv v0.42.0 also requires **Vulkan >= 1.4.309**, **Wayland >= 1.23** and
`wayland-protocols >= 1.38`; the client build needs `glslc` (the shaderc
shader compiler) and `xxd` (to convert SPIR-V into C arrays). Ubuntu 24.04's
Vulkan 1.3.275 and Wayland 1.22 are below these requirements and must be
installed or built separately; `glslc` and `xxd` are available as
distribution packages. `scripts/check-deps.sh` checks all of these and reports
clear errors when they are missing.

The client source also uses Qt private headers: `HdrOutput.cpp` needs
`<rhi/qrhi.h>`, and the optional Wayland idle-inhibit module needs
`qpa/qplatformwindow_p.h`. These headers are not part of the public Qt
development packages; install the private development package separately:

- Fedora: `qt6-qtbase-private-devel`
- Debian / Ubuntu: `qt6-base-private-dev`
- Arch / CachyOS: included in `qt6-base`

`scripts/check-deps.sh` checks `rhi/qrhi.h`; when
`qpa/qplatformwindow_p.h` is missing, the Wayland idle-inhibit module is
skipped at configure time (this does not block the build).

## TensorRT

The RIFE engine is built with the system `trtexec`
(`bash tests/fruc/build_rife_full_engine.sh`).

⚠ **TensorRT installed from a pip wheel (`site-packages/tensorrt_libs/`)
needs an explicit `LD_LIBRARY_PATH`**: those
`libnvinfer_builder_resource_sm*.so.*` files carry a fake SONAME,
`do_not_link_against_nvinfer_builder_resource_smNN` (verified with
`readelf -d`), so `ldconfig` indexes them only under that fake name while the
TRT runtime **dlopens them by filename**. When the directory is in a default
distribution library directory (such as `/usr/lib`), lookup succeeds because
the loader falls back to the default search path. In a non-default path such
as `/usr/local/lib` or a venv's `site-packages/tensorrt_libs`, it fails with:

```
createInferBuilder: Error Code 6: Unable to load library:
  libnvinfer_builder_resource_sm86.so.11.3.0
```

Fixes (pick one): add that directory to `LD_LIBRARY_PATH`; or use the
distribution TensorRT package (on this machine, `pacman -S tensorrt`, which
installs under `/usr/lib` and needs no extra configuration).

## NVIDIA Video Effects SDK (NvVFX)

The VFX SDK is the core dependency for AI upscaling. It includes headers and
the NVIDIA runtime libraries (the VFX engines, cuDNN, NPP and their CUDA pieces).

### Obtaining it

**Headers** (MIT; **not distributed with the repository**; developers provide
them):

```bash
git clone https://github.com/joelvaneenwyk/nvidia-maxine-vfx
cp nvidia-maxine-vfx/nvvfx/include/nvCVImage.h      third_party/nvvfx/include/
cp nvidia-maxine-vfx/nvvfx/include/nvCVStatus.h      third_party/nvvfx/include/
cp nvidia-maxine-vfx/nvvfx/include/nvVideoEffects.h  third_party/nvvfx/include/
```

**Option A — pip (recommended):**

```bash
# manylinux wheels are only on NVIDIA's official index; on pypi.org the
# nvidia-vfx package is a few-KB sdist placeholder without a wheel
# (verified in 2026-09); pin the project-tested version (SDK 1.3.1.0)
pip install nvidia-vfx==0.2.1.0 --extra-index-url https://pypi.nvidia.com
```

**Option B — NGC (requires an NVIDIA account):**

Download the Linux VFX SDK from
[NVIDIA NGC](https://catalog.ngc.nvidia.com/orgs/nvidia/teams/maxine/collections/maxine_linux_vfx_sdk_collection_ea).

> **End-user distribution (non-dev machines)**: The standalone tarball and the
> AppImage do **not** include the VFX runtime. It is optional and is downloaded
> by the user directly from NVIDIA. When the runtime is missing,
> `scripts/install.sh` (the end-user installer) offers the pinned
> `nvidia-vfx 0.2.1.0` manylinux x86_64 wheel (SHA-256 verified) from
> **NVIDIA's official index
> `https://pypi.nvidia.com/nvidia-vfx/`**, fetches it with curl and extracts
> `nvvfx/libs/*` into `~/.local/lib/vsr-player/` (keeping the environment
> clean: no pip install, no sudo). Wheel libraries have versioned names, and
> the script creates unversioned symlinks (`vsr_proc.c` dlopens unversioned
> names). The app can download the same pinned wheel at startup when the
> runtime is missing (GPU/driver preflight passes) or from the VFX panel; it
> uses the same NVIDIA source and SHA-256 verification. The AppImage never
> bundles the runtime either.
> Newer upstream releases are not followed automatically; updating the pin is
> an explicit change to the installer.
> Before downloading, the script shows NVIDIA's license notice (Software
> License Agreement, AI Product-Specific Terms, Open Model License and
> third-party notices); the default is not to download, and it continues only
> after `y`. The GUI shows the same notice and downloads only after an explicit
> Download click; it does not accept NVIDIA's terms on the user's behalf.
> Non-interactive installs download only with `--accept-vfx-license`;
> otherwise VFX is skipped and the player install still succeeds (it can be
> installed later from the app). The GUI needs a system CA trust store and
> OpenSSL/TLS support; the GPU/driver preflight follows the NVIDIA VFX 0.2.1.0
> requirements (Turing or newer; Linux driver 570.190+, 580.82+ or 590.44+).
> License files bundled in the
> wheel are saved to
> `~/.local/share/vsr-player/licenses/nvidia-vfx/`. The project does not
> redistribute the runtime; any future bundling would require a separate
> license review.

### Installation location

Place the headers and .so files under `third_party/nvvfx/` (not committed to
git):

```
third_party/nvvfx/
├── include/
│   ├── nvCVImage.h
│   ├── nvCVStatus.h
│   └── nvVideoEffects.h
└── lib/
    ├── libnvVFXVideoSuperRes.so
    ├── libVideoFX.so
    ├── libVideoFXLocal.so
    ├── libNVCVImage.so
    ├── libnvngxruntime.so
    ├── libnvidia-ngx-vsr.so
    ├── libnvidia-ngx-truehdr.so
    ├── libnvVFXVideoFrameGeneration.so
    ├── libnvVFXTrueHDR.so
    ├── libcudnn.so.9
    └── libnpp*.so.12 (9 files)
```

### nvidia_vfx.libs/ (required since wheel 0.2.0.0)

The wheel's `libcudart-<hash>.so.12.9.79` is **not** under `nvvfx/libs/`, but
under the sibling `nvidia_vfx.libs/`. VFX libraries have RPATH
`$ORIGIN/../../nvidia_vfx.libs`, so this directory must remain a sibling of
`nvvfx/`; copying its files flat into `nvvfx/lib/` will not resolve.

```bash
# after extracting the wheel
mkdir -p third_party/nvidia_vfx.libs
cp nvidia_vfx.libs/*.so* third_party/nvidia_vfx.libs/
```

When it is missing, `libVideoFXLocal.so` fails to load with
`VSR: core libs failed`, and VSR silently passes through (video still plays,
but there is no upscaling).

### Symlinks

After copying the .so files, create unversioned symlinks:

```bash
cd third_party/nvvfx/lib
for lib in libnvidia-ngx-vsr libnvidia-ngx-truehdr \
           libnppc libnppial libnppicc libnppidei \
           libnppif libnppig libnppim libnppist libnppitc \
           libcudnn; do
    ln -sf $(ls ${lib}.so.* | head -1) ${lib}.so
done
```

## mpv source

Full mpv source (used to build libmpv and vf_vsr):

```bash
git clone https://github.com/mpv-player/mpv.git third_party/mpv
git -C third_party/mpv checkout b0841e8c4d156b8403dc1876c4cbd9011eb583f3   # v0.42.0, 2026-11-05
```

**You must check out exactly the pinned commit above**—the `src/mpv/` overlay
consists of **whole-file copies**, not patches. A mismatched base revision
shows up as obscure compile/link errors (issue #12 defect 2: using the then
current master, 266 commits ahead of the base, produced
`struct MPOpts has no member named 'playlist_inherit_options'`,
`undefined reference to stream_info_env` / `stream_bstr_open2`).

- `b0841e8c…` is the **v0.42.0 release tag** (the previous base was a
  2026-07-02 master snapshot `a3d4b591` taken after 0.41; 605 commits
  separate that base from 0.42). We chose the tag over master because after
  0.42, master has an ongoing vo/present_sync presentation-timing refactor
  (`vo.c`, `wayland_common.c`) that sits directly on our `report_swap`
  integration point.
- The overlay was redone for 0.42.0 and has three structural differences from
  the old base:
  1. **`video/out/placebo/ra_pl.c` was removed from the overlay**—our
     `rgb10a2 → IMGFMT_X2BGR10` patch was adopted upstream (0.42 additionally
     maps `bgr10a2` to `IMGFMT_X2RGB10`).
  2. **Private Vulkan render parameters are now `23/24`**
     (`MPV_RENDER_PARAM_VULKAN_INIT_PARAMS` / `_VULKAN_IMAGE`): the D3D11
     libmpv backend added in 0.42 took the old `21/22`. The numbering in
     `include/mpv/render.h` must match `src/client` (same overlay header).
  3. **Discs are no longer expanded by us**: 0.42 lets `stream_info_bdmv_dir`
     (which registers the `file`/`""` protocols) claim `.iso` at the stream
     layer and open it with libbluray as **one disc stream**. Disc titles
     become `demux_disc` editions (including a synthetic `Disc Menu` edition),
     and in-disc menus (HDMV/BD-J) also use this path. Our old `parse_bluray`
     (which split an ISO into one `bd://mpls/N//dev` per title) conflicted
     with it—the disc's own lavf slave was rejected by our "yield" patch, so
     ISO files would not open at all. **On 2026-11-26 we decided to follow
     upstream**: we removed `parse_bluray`, `bluray_image.h`, the `demux_lavf`
     yield, and the `demux_playlist` "promote local `bd://` entries to DIRECT"
     patches. `demux_playlist.c` is now byte-identical to upstream v0.42.0 and
     was removed from the overlay. Local m3u entries of the form
     `bd://mpls/N//dev` are therefore rejected (UNSAFE origin) according to
     mpv's default behavior; this is the expected state (decided by the user
     on 2026-11-26). `iso` stays in `playlist_exts`, but only so directory
     expansion can list disc images. See the "Discs" section of `AGENTS.md`
     for the corresponding client changes.
- The version correspondence is a **fixed commit/tag**, not "the upstream
  master development line."
- If you derive a different base yourself, candidate commits must satisfy all
  of: ① their `meson.build` source file list is a subset of the overlay's
  (`meson.build` changes frequently; it is a tighter anchor than `options.h`),
  ② `options.h` / `options.c` match the overlay, and ③ they compile
  standalone.
- `scripts/build_mpv.sh` performs a base precheck before building and prints a
  warning on mismatch (it does not abort—using a different base is allowed).

## Icon font (Material Design Icons, Pictogrammers)

QML UI icons use the MDI font, loaded at runtime from
`third_party/material-icons/` (the `VSR_ICON_FONT` compile macro points to
the path; see `src/client/meson.build`). The font is v7.4.47; glyphs are in
supplementary plane PUA-B (`U+F0000`–`U+F1FFF`).

```bash
mkdir -p third_party/material-icons
# official npm package @mdi/font (jsDelivr CDN, no sudo)
curl -sL -o third_party/material-icons/materialdesignicons-webfont.ttf \
  "https://cdn.jsdelivr.net/npm/@mdi/font@7.4.47/fonts/materialdesignicons-webfont.ttf"
# check: file is ~1.3 MB, family name "Material Design Icons"
# see docs/icon-cheatsheet.html to search glyphs and codepoints by name
```

Icon selection and codepoint table: `docs/icon-cheatsheet.html` (generated
locally from the font actually bundled). Official online catalog:
<https://pictogrammers.com/library/mdi/>.

## Removed components (no longer needed)

- **imgui / fontawesome**: used by the early client prototype; the current Qt
  Quick client no longer needs them; removed.
- **client-glfw / qt-test-client / test-client**: early prototype clients
  replaced by the current Qt Quick client; removed (traceable in git history).

## Licenses

| Component | License | Redistribution |
|---|---|---|
| CUDA Toolkit | NVIDIA proprietary | Permitted (Linux) |
| NvVFX headers | MIT | Permitted |
| NvVFX runtime | NVIDIA proprietary | **Not included in our packages**; download directly from NVIDIA |
| MDI (Pictogrammers) | Apache 2.0 | Permitted |
