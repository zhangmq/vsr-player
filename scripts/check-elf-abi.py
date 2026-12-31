#!/usr/bin/env python3
"""Fail if ELF files below a path need a newer runtime than the target baseline.

The AppImage is built on Ubuntu 24.04 (glibc 2.39, libstdc++ GLIBCXX 3.4.33,
CXXABI 1.3.15) and must also run on Debian 13 and Fedora 46.  This gate scans
the string tables of every real ELF file in the packaged tree for the highest
GLIBC, GLIBCXX and CXXABI symbol versions and compares them with that baseline.
It is intentionally independent from the host that runs it, so it can be used
both in the build container and on the resulting AppDir.

Symlinks are skipped (the regular file they point to is scanned in its own
right).  Version definitions in a bundled libc/libstdc++ are not expected; the
AppImage leaves those runtime libraries to the host.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
from pathlib import Path


PATTERNS = {
    "GLIBC": re.compile(rb"GLIBC_([0-9]+(?:\.[0-9]+)+)"),
    "GLIBCXX": re.compile(rb"GLIBCXX_([0-9]+(?:\.[0-9]+)+)"),
    "CXXABI": re.compile(rb"CXXABI_([0-9]+(?:\.[0-9]+)+)"),
}


def parse_version(text: str) -> tuple[int, ...]:
    return tuple(int(piece) for piece in text.split("."))


def find_elf_files(roots: list[str]) -> list[Path]:
    files: list[Path] = []
    for root in roots:
        path = Path(root)
        if path.is_symlink():
            continue
        if path.is_file():
            files.append(path)
            continue
        for dirpath, _dirnames, filenames in os.walk(path):
            for name in filenames:
                candidate = Path(dirpath) / name
                if candidate.is_symlink():
                    continue
                if candidate.is_file():
                    files.append(candidate)
    return sorted(set(files))


def is_elf(path: Path) -> bool:
    try:
        with path.open("rb") as fh:
            return fh.read(4) == b"\x7fELF"
    except OSError:
        return False


def version_strings(path: Path) -> bytes:
    proc = subprocess.run(
        ["strings", "-a", str(path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        check=True,
    )
    return proc.stdout


def maxima(files: list[Path]) -> tuple[dict[str, tuple[tuple[int, ...], list[Path]]], int]:
    result = {key: ((0,), []) for key in PATTERNS}
    scanned = 0
    for path in files:
        if not is_elf(path):
            continue
        scanned += 1
        data = version_strings(path)
        for key, pattern in PATTERNS.items():
            current, owners = result[key]
            for match in pattern.finditer(data):
                version = parse_version(match.group(1).decode("ascii"))
                if version > current:
                    current, owners = version, [path]
                elif version == current and path not in owners:
                    owners.append(path)
            result[key] = (current, owners)
    return result, scanned


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--glibc", default="2.39", help="maximum GLIBC version (default: 2.39)")
    parser.add_argument("--glibcxx", default="3.4.33", help="maximum GLIBCXX version (default: 3.4.33)")
    parser.add_argument("--cxxabi", default="1.3.15", help="maximum CXXABI version (default: 1.3.15)")
    parser.add_argument("paths", nargs="+", metavar="PATH", help="files or directories to scan")
    args = parser.parse_args()

    limits = {
        "GLIBC": parse_version(args.glibc),
        "GLIBCXX": parse_version(args.glibcxx),
        "CXXABI": parse_version(args.cxxabi),
    }

    files = find_elf_files(args.paths)
    if not files:
        print("ABI check: no files found", file=sys.stderr)
        return 2

    try:
        result, scanned = maxima(files)
    except FileNotFoundError:
        print("ABI check: 'strings' is required (install binutils)", file=sys.stderr)
        return 2

    if scanned == 0:
        print("ABI check: no ELF files found", file=sys.stderr)
        return 2

    failed = False
    print(f"ELF ABI check: {scanned} ELF files")
    for key in ("GLIBC", "GLIBCXX", "CXXABI"):
        version, owners = result[key]
        version_text = ".".join(str(n) for n in version) if version != (0,) else "none"
        status = "ok" if version <= limits[key] else "FAIL"
        limit_text = ".".join(str(n) for n in limits[key])
        print(f"  {key:<8} max {version_text:<10} <= {limit_text:<10} {status}")
        if status == "FAIL":
            failed = True
            for owner in owners:
                print(f"    {owner}")

    if failed:
        print("ABI check FAILED: packaged ELF files need a newer runtime than the target baseline",
              file=sys.stderr)
        return 1
    print("ABI check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
