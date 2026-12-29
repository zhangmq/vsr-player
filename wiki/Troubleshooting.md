# Troubleshooting

> [中文](Troubleshooting-zh) · English

## Multiple GPUs (iGPU + dGPU, or two NVIDIA cards): black picture / no AI / no hardware decoding

The whole AI chain is **CUDA output → zero-copy Vulkan import**, so the **CUDA device and the
Vulkan device must be the same card**. Both symptoms below come from a cross-GPU mismatch:

- the picture goes **black** after enabling upscaling/interpolation (audio and controls keep
  working), or
- the log reports that AI processing is unavailable for the Vulkan device (no CUDA device
  with the same UUID) — that is the **explicit degraded mode**: no black screen, but neither
  AI nor hardware decoding.

**First check which card the player picked** (startup log):

```
[vsr] GPU: <device name> uuid=<first 4 bytes>…
[vsr] AI processing available: <same card> ↔ CUDA <same card>      # matched
```

**Make Vulkan and CUDA point at the same card** (both are needed; take the full `uuid` from
`nvidia-smi -L` or `vulkaninfo --summary`):

```bash
VK_DRIVER_FILES=/usr/share/vulkan/icd.d/nvidia_icd.json \
CUDA_VISIBLE_DEVICES=GPU-xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx \
vsr-player <video>
```

⚠️ With two NVIDIA cards there is no reliable per-device Vulkan environment variable on many
loaders (`VK_LOADER_DEVICE_SELECT` is ineffective in practice); take the `GPU:` line from the
log as the source of truth and pin `CUDA_VISIBLE_DEVICES` to that same card. `vf_hwup`
already selects its CUDA device by the Vulkan UUID (`cuda-uuid` option), so the
software-decode path cannot pick the wrong card either; if no match is found it logs a
warning and falls back to device 0.

## Won't start: `error while loading shared libraries: libXXX.so.NN`

**Cause**: a system library was upgraded and its **soname changed** (measured examples:
libcdio `.so.19 → .so.21`, libbluray `.so.3 → .so.4`), while the already-built binary still
links the old name. This is not an application bug — it is a binary/system-library version
mismatch that affects essentially every native Linux program. The whole point of the
source-build path is to make it disappear.

**Diagnose**:

```bash
./scripts/check-deps.sh
```

- `❌ … missing: libXXX.so.NN` → that soname no longer exists on the system (fatal — rebuild
  or switch packages)
- `⚠ libXXX was replaced since the build` → the library file was upgraded in place (a rebuild
  is advisable)
- Neither → something else; when filing an issue include
  `ldd ~/.local/bin/vsr-player | grep "not found"` plus the `check-deps.sh` output

**What to do, by install method**:

| Install method | Action |
|---|---|
| **Source build** | Re-run `./scripts/build-from-source.sh` — one command rebuilds binaries that match your current system libraries. **This is the main reason the source path is recommended** |
| **standard tarball** (thin package: system libraries + a checked dependency manifest; a self-built full variant instead carries FFmpeg, CUDA, Qt, the media stack, libplacebo and libsndio) | Its libraries come from your system, so a soname bump can still break it — but not silently: `install.sh` verifies `deps.manifest`, names the missing library and what needs it, and prints the distro-specific command that would install it (nothing is installed automatically). FFmpeg is the exception: majors are not interchangeable (per-major symbol versions), so a different FFmpeg major means the full tarball or a source build. For a player that is already installed, `ldd ~/.local/bin/vsr-player \| grep 'not found'` shows the culprit. In order: ① download a **newer tarball** ② switch to a source build ③ temporary workaround below |

**Temporary workaround (not for the long term)**: create compatibility symlinks for the
missing soname — **only safe when the old and new libraries are ABI-compatible**:

```bash
mkdir -p ~/.local/lib/compat
ln -sf /usr/lib/libcdio.so.21 ~/.local/lib/compat/libcdio.so.19   # use the library from the error
LD_LIBRARY_PATH=~/.local/lib/compat vsr-player <video-or-directory>
```

⚠️ A soname major bump usually means the ABI changed. The feature paths this project does not
use (CDDA, Blu-ray menus) are low risk, but **do not treat this as a permanent fix** — the
real fix is a rebuild (source path) or a newer package.

**Don't**: downgrade a single library on a rolling-release distro (partial upgrade) — it
creates more mismatches than it solves.

## Upscaling has no effect (playback looks fine, but nothing is upscaled)

When the VFX runtime is missing or fails to load, `vf_vsr` **passes through silently** (video
still plays, no error) — so "it looks fine" does not mean VSR is working. Check:

- The startup log for `VSR: nvVFX libraries loaded`; if it is absent, VFX never loaded
- `ls ~/.local/lib/vsr-player/libNVCVImage.so` and whether the **unversioned** symlinks
  (`libnppc.so`, `libcudnn.so`, …) are present — `vsr_proc.c` dlopens unversioned names, and
  a missing symlink breaks the whole VFX chain
- Re-fetch: run `./scripts/install.sh` (downloads from NVIDIA's official index), or place the
  files manually per [third-party setup](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup-en.md)
- An outdated driver also makes VFX fail to load: the **VFX version ↔ driver** pair must match
  (see [Installation](Installation))

## Frame interpolation inactive

Which backend a build uses is visible in the startup filter status line: `vfg-status:` for
VFG (default), `fruc-status:` for RIFE. The default **VFG** backend needs Ada/Blackwell; on
older GPUs the filter stays inactive.

**RIFE backend only** (`--fruc-backend=rife` source builds): a RIFE engine embeds the **exact
TensorRT version that built it**; after a TRT upgrade the old engine is refused at
deserialization (interpolation silently degrades to passthrough). Rebuild it with your
current system TRT:

```bash
bash tests/fruc/build_rife_full_engine.sh
```

## First run has to compile the AI kernels (10–15 s)

The **first** run in a HOME that has never run CUDA compute has to compile the
super-resolution/interpolation engine kernels; the cache lands in `$HOME/.nv/ComputeCache`.
It is a one-time cost per HOME (10–15 s), after which every size/multiplier loads in about
0.15 s. A **reboot does not** invalidate it; whether a **major driver upgrade** does is **not
verified**.

On a machine with an AI device (a CUDA device with the same UUID as the render device) the
client compiles that cache at startup with the bundled `mpv-vsr` helper and **defers loading
the media** until it exits — the wait happens before playback, and the window shows:

```
Opening…
First run: compiling AI kernels…
```

The log says:

```
first run on this HOME: engine kernel cache is empty — the first super-resolution engine
load compiles kernels and can take 10-15 s (one-time; later loads ~0.15 s)
```

**Without** an AI device there is nothing to compile: the pre-warm is skipped and playback
starts immediately:

```
engine kernel cache is empty (~/.nv/ComputeCache) but no AI device is available
— skipping prewarm, loading media immediately
```

If the bundled `mpv-vsr` is missing or not executable the load is not held either
(`prewarm failed to start → loading media now`).

## Blu-ray: no menu, or the Title panel stays on "Disc menu"

Two different things, both expected on some discs — details in
[Blu-ray and Playlists](Blu-ray-and-Playlists):

- **No menu appears at all.** BD-J discs need a Java VM plus libbluray's BD-J jar
  (`libbluray-j2se-<version>.jar`); the log says so and playback continues without menus.
  Titles are still in the Title panel. Turn off Preferences → Disc → *Boot into disc menu*
  to start the longest title directly instead.
- **The Title panel keeps showing `Disc menu` while the feature plays.** A Java menu starts
  playback from its own copy of a playlist (`01001.mpls` next to `00001.mpls`) that is not in
  the disc's title list, so mpv has no title to report and points at the synthetic
  `Disc menu` entry. The picture is correct and chapters still work.
- **`Ctrl+M` / the `Disc menu` row does nothing.** The disc masks the menu-call operation;
  mpv does not override the disc's own restriction.

## Playback stopped with an out-of-VRAM or driver-error card

The player refuses to silently degrade: a CUDA out-of-memory or driver failure stops
playback and shows a card.

- **"Out of video memory, playback stopped"** — the card names the two realistic causes:
  the VFX settings ask for more than the GPU has (drop the upscaling factor or the
  interpolation quality, or turn SDR→HDR10 off), or the application leaks VRAM (please
  report it with the log line). Free memory, then press play again.
- **"Playback stopped: graphics driver error"** — the log carries the details; a driver
  reset or a GPU hang usually explains it.

Both are preceded by a `vfx-error: node=… reason=… err=… free=…` line in the log, which is
what to attach to an issue.

## The 3D block is missing from the right-click menu

Preferences → Interface → **Show 3D menu**. It is remembered; the 3D state itself and the
`J`/`K`/`L` shortcuts are unaffected.

## 3D / single-eye oddities

- **Picture does not fill the glasses screen**: the OSD/log line `stereo map:` reports the
  per-eye viewport (`eye=`) and the actual content size (`content=`); a smaller `content` than
  `eye` means black bars, i.e. the source aspect does not match the eye aspect.
- **Eyes are swapped**: `K` (in 3D mode) swaps them; the setting is per session.
- **Wrong packing**: set **Source layout** to the actual packing (SBS/TAB, full/half). A TAB
  source interpreted as SBS looks squashed and doubled.
- **Aspect looks wrong in 2D output**: the aspect popup stores the *per-eye* aspect, so the
  value you picked while in 3D mode is also applied when only one eye is shown. Press `A`
  to cycle, or set `no` to fall back to the source aspect.
