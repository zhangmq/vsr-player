#!/usr/bin/env python3
"""Close an AppDir's shared-library dependency set from the build machine.

This AppImage is a development artifact, not an official release.  It is
exercised in the project's Ubuntu 24.04 / Debian 13 / Fedora 46 containers and
the CachyOS development host with their host runtime packages installed; it is
not validated on factory-fresh systems.  See wiki/Installation.md for the
disclaimer and host requirements.

The AppImage keeps the host's NVIDIA driver and the desktop/audio/service
stack that is coupled to it (glibc/libstdc++, EGL/GL, X11/xcb, xkbcommon,
DRM/GBM, OpenCL, VA/VDPAU/VPL, ALSA/PulseAudio/PipeWire/JACK, systemd, ...).
It also leaves the official excludelist base/font libraries to the host:
fontconfig, freetype, harfbuzz, fribidi, zlib, expat, gpg-error, gmp, com_err
and libusb-1.0.  Every other shared-library dependency is copied from the
build machine into AppDir/usr/lib so the image does not depend on the target
distro's versions of those libraries.

The project requires Vulkan >= 1.4.309 and Wayland >= 1.23, which Ubuntu 24.04
does not provide, so the Vulkan loader and Wayland client libraries are
bundled; the host still supplies the NVIDIA Vulkan ICD and the Wayland
compositor.  libwayland-client is the one active excludelist entry we keep
bundled on purpose (mpv needs >= 1.23); the excludelist warns about Mesa
interaction, so Wayland is exercised under headless Weston in the containers
and real desktops remain a known gap.

libselinux is bundled as well: the bundled libgio/libmount need it and some
otherwise compatible hosts (for example the CachyOS development host) do not
install the separate package.  libpcre2 stays on the host: it is a core host
library used by the bundled libselinux and GLib.  Keeping the distro's copy
avoids mixing a bundled pcre2 with other host libraries (Fedora warned about
missing symbol version information when the AppImage shipped its own pcre2).

Run this inside the target-baseline build environment (Ubuntu 24.04 for the
current matrix) after assembling AppDir.  Any directories in LD_LIBRARY_PATH
are used as additional resolution roots (for example the official Qt prefix
whose bundled ICU libraries have to be carried along).
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from pathlib import Path


# Located in the shared object's runtime search path on the target, not bundled.
# Keep this list in sync with the system boundary documented in the build
# script and the AppImage investigation note.
BLOCK = re.compile(
    r"^(?:ld-linux|libc\.so|libm\.so|libdl\.so|librt\.so|libpthread|libresolv|"
    r"libutil|libnsl|libmvec|libgcc_s|libstdc\+\+|libgomp|"
    r"libcuda|libnvidia|libEGL|libGLX|libOpenGL|libGL\.|libGLES|"
    r"libGLdispatch|libgbm|libdrm|libva|libvdpau|libvpl|libOpenCL|"
    r"libX|libxcb|libxkbcommon|"
    r"libasound|libpulse|libpipewire|libjack|libsystemd|libudev|"
    r"libcap\.so|libpcre2|"
    # Official excludelist base/font libraries left to the target system.
    r"libcom_err|libexpat|libfontconfig|libfreetype|libfribidi|libgmp\.so|"
    r"libgpg-error|libharfbuzz|libusb-1\.0|libz\.so)"
)

ELF_MAGIC = b"\x7fELF"
LINE = re.compile(r"^\s*(\S+)\s+=>\s+(/\S+|not found)\s+\(0x")


def is_elf(path: Path) -> bool:
    try:
        with path.open("rb") as fh:
            return fh.read(4) == ELF_MAGIC
    except OSError:
        return False


def elf_files(app: Path) -> list[Path]:
    files: list[Path] = []
    for dirpath, _dirnames, filenames in os.walk(app):
        for name in filenames:
            path = Path(dirpath) / name
            if path.is_symlink() or not path.is_file():
                continue
            if is_elf(path):
                files.append(path)
    return sorted(files)


def ldd_deps(target: Path, env: dict[str, str]) -> tuple[list[tuple[str, str]], list[str]]:
    proc = subprocess.run(
        ["ldd", str(target)],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if proc.returncode != 0:
        # Static binaries and non-dynamic ELF objects have no runtime closure.
        if any(
            marker in proc.stderr
            for marker in ("not a dynamic executable", "statically linked", "not a dynamic object")
        ):
            return [], []
        raise SystemExit(f"ldd failed for {target}: {proc.stderr.strip()}")

    resolved: list[tuple[str, str]] = []
    missing: list[str] = []
    for line in proc.stdout.splitlines():
        match = LINE.match(line)
        if not match:
            continue
        soname, path = match.groups()
        if path == "not found":
            if not BLOCK.match(soname):
                missing.append(soname)
            continue
        resolved.append((soname, path))
    return resolved, missing


def existing(app: Path, soname: str) -> bool:
    return any(
        (app / rel / soname).exists()
        for rel in ("usr/lib", "usr/lib/vsr-player")
    )


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {Path(sys.argv[0]).name} APPDIR", file=sys.stderr)
        return 2

    app = Path(sys.argv[1]).resolve()
    if not app.is_dir():
        print(f"not an AppDir: {app}", file=sys.stderr)
        return 2

    env = os.environ.copy()
    search_dirs = [app / "usr/lib/vsr-player", app / "usr/lib"]
    current = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = ":".join(str(p) for p in search_dirs) + (
        f":{current}" if current else ""
    )

    added = 0
    kept: set[str] = set()
    while True:
        todo: dict[str, str] = {}
        missing: set[str] = set()
        for target in elf_files(app):
            resolved, unresolved = ldd_deps(target, env)
            missing.update(unresolved)
            for soname, path in resolved:
                if path.startswith(str(app) + "/"):
                    continue
                if BLOCK.match(soname):
                    kept.add(soname)
                    continue
                todo[soname] = path

        new = {name: path for name, path in todo.items() if not existing(app, name)}
        if not new:
            if missing:
                print("unresolved dependencies (not copied):", file=sys.stderr)
                for name in sorted(missing):
                    print(f"  {name}", file=sys.stderr)
                return 1
            break

        for name, path in sorted(new.items()):
            src = Path(path).resolve()
            dst = app / "usr/lib" / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dst)
            print(f"+ {name} <- {path}")
            added += 1

    print(f"added {added} libraries")
    print(f"kept system ABI ({len(kept)}): " + " ".join(sorted(kept)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
