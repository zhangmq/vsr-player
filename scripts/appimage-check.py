#!/usr/bin/env python3
"""Static checks for a vsr-player quick-sharun AppDir.

The AppImage is meant to run on any x86_64 Linux host: glibc, the dynamic
loader and every user-space dependency are shipped in the AppDir.  The only
host components are the kernel (with its modules and firmware), the NVIDIA
driver stack and the desktop/audio services.

This script inspects the deployed AppDir without executing the application:

* every DT_NEEDED entry of every ELF must resolve to a file or symlink that is
  itself shipped in the AppDir;
* the glibc pieces needed by the bundled loader/NSS stack must be present;
* no NVIDIA driver or NVIDIA VFX runtime library that has to come from the host
  (or from the app-managed VFX runtime) may be bundled;
* no bundled ELF may declare a hard x86-64-v2/v3/v4 ISA requirement, so the
  image stays usable on baseline x86-64 CPUs;
* `.env` exports LC_NUMERIC=C for the bundled mpv CLI (mpv requires it);
* the xdg-desktop-portal platform theme is bundled and selected (.env), so Qt
  Quick Dialogs use the desktop's native file/folder chooser;
* the Qt.labs.folderlistmodel QML module required by Qt Quick FileDialog and
  FolderDialog is present as the non-portal fallback.

Exit status is non-zero when any check fails.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

NEEDED_RE = re.compile(r"\(NEEDED\).*\[([^\]]+)\]")
ISA_NEEDED_RE = re.compile(r"^\s*x86 ISA needed:\s*(.*)$")

# glibc and the C++ runtime must all be carried; the loader and NSS modules are
# especially easy to miss when only the app's direct dependencies are copied.
REQUIRED_NAMES = (
    "libc.so.6",
    "ld-linux-x86-64.so.2",
    "libm.so.6",
    "libpthread.so.0",
    "libdl.so.2",
    "librt.so.1",
    "libutil.so.1",
    "libanl.so.1",
    "libresolv.so.2",
    "libnss_files.so.2",
    "libnss_dns.so.2",
    "libstdc++.so.6",
    "libgcc_s.so.1",
)

REQUIRED_QML_FILES = (
    "lib/qt6/qml/Qt/labs/folderlistmodel/qmldir",
    "lib/qt6/qml/Qt/labs/folderlistmodel/libqmlfolderlistmodelplugin.so",
)

REQUIRED_NATIVE_DIALOG_FILES = (
    "lib/qt6/plugins/platformthemes/libqxdgdesktopportal.so",
)

# Libraries that belong to the host GPU driver or to the optional NVIDIA VFX
# runtime.  The CUDA toolkit libraries (libcudart, libnvrtc and its builtins)
# are intentionally allowed: they are redistributable user-space code and are
# bundled so hosts do not need a CUDA toolkit.
FORBIDDEN_PREFIXES = (
    "libnvidia",
    "libnvcuvid",
    "libnvinfer",
    "libnvonnxparser",
    "libcudnn",
    "libnpp",
    "libnvngxruntime",
    "libVideoFX",
    "libnvVFX",
    "libNVCVImage",
)


def is_forbidden(name: str) -> bool:
    # libcuda.so.* is the driver API.  Avoid matching libcudart.so.*.
    if name == "libcuda.so" or name.startswith("libcuda.so."):
        return True
    return name.startswith(FORBIDDEN_PREFIXES)


def canonical_elf(path: Path) -> bool:
    try:
        with path.open("rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def inspect_elf(path: Path) -> tuple[list[str], list[str]]:
    """Return (NEEDED names, offending ISA-needed note lines)."""
    proc = subprocess.run(
        ["readelf", "-d", "-n", str(path)],
        capture_output=True,
        text=True,
        errors="replace",
    )
    if proc.returncode != 0:
        # readelf can fail on unusual ELF variants; such files cannot be
        # checked statically, so make that visible instead of silently skipping.
        raise RuntimeError(proc.stderr.strip() or f"readelf failed for {path}")
    needed: list[str] = []
    isa_bad: list[str] = []
    for line in proc.stdout.splitlines():
        m = NEEDED_RE.search(line)
        if m:
            needed.append(m.group(1))
            continue
        m = ISA_NEEDED_RE.match(line)
        if m and re.search(r"x86-64-v[234]\b", m.group(1)):
            isa_bad.append(line.strip())
    return needed, isa_bad


def main() -> int:
    parser = argparse.ArgumentParser(
        description="verify the quick-sharun AppDir's closure and host boundary"
    )
    parser.add_argument("appdir", type=Path)
    args = parser.parse_args()

    app = args.appdir.resolve()
    if not app.is_dir():
        print(f"not a directory: {app}", file=sys.stderr)
        return 2

    names: set[str] = set()
    elves: list[Path] = []
    for dirpath, _dirnames, filenames in os.walk(app):
        for filename in filenames:
            path = Path(dirpath) / filename
            names.add(filename)
            if path.is_symlink():
                continue
            if canonical_elf(path):
                elves.append(path)

    problems: list[str] = []

    for required in REQUIRED_NAMES:
        if required not in names:
            problems.append(f"missing required glibc/C++ component: {required}")

    env_path = app / ".env"
    env_text = env_path.read_text(encoding="utf-8", errors="replace") if env_path.is_file() else ""
    if not re.search(r"(?m)^\s*LC_NUMERIC=C\s*$", env_text):
        problems.append("AppDir/.env must export LC_NUMERIC=C for the bundled mpv CLI")
    if not re.search(r"(?m)^\s*QT_QPA_PLATFORMTHEME=xdgdesktopportal\s*$", env_text):
        problems.append("AppDir/.env must select QT_QPA_PLATFORMTHEME=xdgdesktopportal")

    for rel in REQUIRED_QML_FILES:
        if not (app / rel).is_file():
            problems.append(f"missing required QML module file: {rel}")

    for rel in REQUIRED_NATIVE_DIALOG_FILES:
        if not (app / rel).is_file():
            problems.append(f"missing required file-dialog plugin: {rel}")

    for name in sorted(n for n in names if is_forbidden(n)):
        problems.append(f"forbidden host/driver or VFX library bundled: {name}")

    missing: dict[str, set[str]] = {}
    isa_bad: dict[str, list[str]] = {}
    for path in elves:
        try:
            needed, isa = inspect_elf(path)
        except RuntimeError as exc:
            problems.append(str(exc))
            continue
        for name in needed:
            if name not in names:
                missing.setdefault(name, set()).add(str(path.relative_to(app)))
        if isa:
            isa_bad[str(path.relative_to(app))] = isa

    for name in sorted(missing):
        users = sorted(missing[name])
        sample = ", ".join(users[:4]) + (" ..." if len(users) > 4 else "")
        problems.append(f"unresolved NEEDED {name} (needed by {sample})")

    for path, notes in sorted(isa_bad.items()):
        problems.append(f"{path}: hard ISA requirement ({'; '.join(notes)})")

    print(f"AppDir: {app}")
    print(f"ELF files scanned: {len(elves)}")
    if problems:
        print(f"FAILED ({len(problems)} problem(s)):")
        for problem in problems:
            print(f"  - {problem}")
        return 1

    print("OK: NEEDED closure is complete inside the AppDir")
    print("OK: glibc loader/NSS pieces are bundled")
    print("OK: no NVIDIA driver or VFX-runtime libraries are bundled")
    print("OK: no ELF requires more than baseline x86-64")
    print("OK: LC_NUMERIC=C is exported via .env")
    print("OK: Qt.labs.folderlistmodel is bundled")
    print("OK: xdg-desktop-portal platform theme is bundled and selected")
    return 0


if __name__ == "__main__":
    sys.exit(main())
