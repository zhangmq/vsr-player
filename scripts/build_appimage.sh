#!/usr/bin/env bash
# Build a cross-distro AppImage from the full release staging tree.
#
# Usage: ./scripts/build_appimage.sh [OUTPUT.AppImage]
#
# Run this inside the Ubuntu 24.04 build environment that produced the staging
# tree (scripts/build_release.sh --variant=full).  That environment supplies
# the target glibc baseline (2.39), the official Qt 6.12.x tree, Wayland 1.23,
# Vulkan 1.4, libplacebo 7.387 and the CUDA runtime.  The script packages only
# what is already in build/release-staging-full plus the missing Qt private
# dependencies resolved from QT_LIB_DIR; it does not build the project.
# The full staging tree must contain Qt's TLS backend
# (lib/qt6/plugins/tls/libqopensslbackend.so) for the in-app VFX download.
#
# Environment:
#   STAGE          release staging directory (default: build/release-staging-full)
#   BUILD_DIR      AppDir work directory      (default: build/appimage)
#   APPIMAGETOOL   appimagetool executable    (default: appimagetool in PATH)
#   QT_LIB_DIR     Qt library directory       (default: qmake6 -query QT_INSTALL_LIBS)
#   QT_VERSION     Qt version                 (default: qmake6 -query QT_VERSION)
#   CUDA_DIR       CUDA toolkit root          (default: $CUDA_HOME or /opt/cuda)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

fail() { echo "❌ $*" >&2; exit 1; }

STAGE="${STAGE:-$ROOT/build/release-staging-full}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/appimage}"
APP="$BUILD_DIR/AppDir"
VERSION="$(grep -oP "version: '\K[^']+" meson.build | head -1)"
OUT="${1:-$ROOT/build/vsr-player-$VERSION-ubuntu2404-x86_64.AppImage}"
APPIMAGETOOL="${APPIMAGETOOL:-}"
QT_LIB_DIR="${QT_LIB_DIR:-}"
QT_VERSION="${QT_VERSION:-}"
CUDA_DIR="${CUDA_DIR:-${CUDA_HOME:-/opt/cuda}}"

if [ -z "$APPIMAGETOOL" ]; then
    APPIMAGETOOL="$(command -v appimagetool || true)"
fi
[ -n "$APPIMAGETOOL" ] || fail "appimagetool not found (set APPIMAGETOOL=/path/to/appimagetool)"
[ -x "$APPIMAGETOOL" ] || fail "appimagetool is not executable: $APPIMAGETOOL"

if [ -z "$QT_LIB_DIR" ]; then
    QT_LIB_DIR="$(qmake6 -query QT_INSTALL_LIBS 2>/dev/null || true)"
fi
[ -n "$QT_LIB_DIR" ] && [ -d "$QT_LIB_DIR" ] || \
    fail "Qt library directory not found (install qmake6 or set QT_LIB_DIR)"
if [ -z "$QT_VERSION" ]; then
    QT_VERSION="$(qmake6 -query QT_VERSION 2>/dev/null || \
                  pkg-config --modversion Qt6Core 2>/dev/null || true)"
fi
[ -n "$QT_VERSION" ] || fail "cannot determine the Qt version"

for tool in python3 patchelf; do
    command -v "$tool" >/dev/null 2>&1 || fail "$tool is required"
done

for f in \
    "$STAGE/vsr-player" \
    "$STAGE/mpv-vsr" \
    "$STAGE/lib/vsr-player/libmpv.so.2" \
    "$STAGE/lib/qt6/plugins/platforms/libqwayland.so"; do
    [ -e "$f" ] || fail "missing $f — run scripts/build_release.sh --variant=full first"
done

echo "==> assembling AppDir"
rm -rf "$APP"
mkdir -p "$APP/usr/bin" "$APP/usr/lib" \
         "$APP/usr/share/vsr-player/fonts" "$APP/usr/share/doc/vsr-player"

install -m755 "$STAGE/vsr-player" "$APP/usr/bin/vsr-player"
install -m755 "$STAGE/mpv-vsr" "$APP/usr/bin/mpv-vsr"
cp -a "$STAGE/translations" "$APP/usr/bin/translations"

cp -a "$STAGE/lib/vsr-player" "$APP/usr/lib/vsr-player"
find "$STAGE/lib" -maxdepth 1 \( -type f -o -type l \) -name '*.so*' \
    -exec cp -a {} "$APP/usr/lib/" \;
cp -a "$STAGE/lib/qt6" "$APP/usr/lib/qt6"

cp -a "$STAGE/fonts/." "$APP/usr/share/vsr-player/fonts/"
cp -a "$STAGE/licenses" "$APP/usr/share/doc/vsr-player/licenses"
for doc in COMPONENTS.md README.md; do
    [ -f "$STAGE/$doc" ] && cp -a "$STAGE/$doc" "$APP/usr/share/doc/vsr-player/$doc"
done

echo "==> Qt runtime metadata"
# Official Qt plugins/QML modules use RUNPATHs relative to Qt's own layout.
# The AppImage uses <prefix>/lib/qt6/{plugins,qml} with libs in <prefix>/lib;
# this symlink makes those relative paths resolve without patching Qt itself.
ln -s .. "$APP/usr/lib/qt6/lib"

# The stage carries the Qt 6.12.0 modification notice.  An official unmodified
# Qt 6.12.1+ does not need the two backported fixes, so that notice would be
# incorrect here.  Keep the LGPL/GPL texts and add a factual Qt notice.
rm -f "$APP/usr/share/doc/vsr-player/licenses/QT-MODIFICATION-NOTICE.md"
QT_SERIES="$(printf '%s' "$QT_VERSION" | cut -d. -f1,2)"
cat > "$APP/usr/share/doc/vsr-player/licenses/QT-NOTICE.md" <<EOF
# Qt $QT_VERSION

This AppImage bundles unmodified Qt $QT_VERSION shared libraries from the
official upstream binary distribution.  Qt 6.12.1 already contains the fixes
tracked as QTBUG-151831 and QTBUG-150279; the project's Qt 6.12.0 patches are
not applied to this package.

License: LGPL-3.0-only (Qt is also offered under GPL-3.0-only and a commercial
license).  The applicable license texts are LGPL-3.0-only.txt and
GPL-3.0-only.txt in this directory.

Upstream source code:
https://download.qt.io/official_releases/qt/${QT_SERIES}/${QT_VERSION}/

The Qt libraries are dynamically linked.  They can be replaced in an extracted
AppDir with compatible builds of the same Qt version.
EOF

echo "==> CUDA licenses"
if [ -f "$CUDA_DIR/EULA.txt" ] && [ -f "$CUDA_DIR/LICENSE" ]; then
    cp "$CUDA_DIR/EULA.txt" "$APP/usr/share/doc/vsr-player/licenses/NVIDIA-CUDA-EULA.txt"
    cp "$CUDA_DIR/LICENSE" "$APP/usr/share/doc/vsr-player/licenses/NVIDIA-CUDA-LICENSE.txt"
    echo "  ✓ NVIDIA CUDA EULA/license"
else
    fail "CUDA license files not found under $CUDA_DIR (the AppImage bundles libcudart/libnvrtc; set CUDA_DIR to a CUDA toolkit root with EULA.txt and LICENSE)"
fi

echo "==> desktop entry and runtime"
sed 's|@EXEC@|vsr-player|g' data/vsr-player.desktop.in > "$APP/vsr-player.desktop"
install -m644 data/vsr-player.png "$APP/vsr-player.png"
ln -s vsr-player.png "$APP/.DirIcon"
install -m755 scripts/appimage/AppRun "$APP/AppRun"

# Remove build-machine absolute RUNPATHs from the project's own binaries.
# Everything they need is next to the AppImage or provided by the host's
# GPU/display/audio stack (the bundler below keeps that boundary).
patchelf --set-rpath '$ORIGIN:$ORIGIN/../lib/vsr-player:$ORIGIN/../lib' \
    "$APP/usr/bin/vsr-player"
patchelf --set-rpath '$ORIGIN:$ORIGIN/../lib/vsr-player:$ORIGIN/../lib' \
    "$APP/usr/bin/mpv-vsr"
patchelf --set-rpath '$ORIGIN:$ORIGIN/../lib/vsr-player:$ORIGIN/../lib' \
    "$APP/usr/lib/vsr-player/libmpv.so.2"
for module in libvsr-idle-wayland.so libvsr-color-feedback.so; do
    if [ -f "$APP/usr/lib/vsr-player/$module" ]; then
        patchelf --set-rpath '$ORIGIN:$ORIGIN/..' "$APP/usr/lib/vsr-player/$module"
    fi
done

echo "==> bundling non-system libraries"
LD_LIBRARY_PATH="$QT_LIB_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
    python3 scripts/appimage-bundle-deps.py "$APP"

echo "==> ELF ABI gate (Ubuntu 24.04 baseline)"
python3 scripts/check-elf-abi.py "$APP"

echo "==> building AppImage"
mkdir -p "$(dirname "$OUT")"
rm -f "$OUT"
chmod -R a+rX "$APP"
APPIMAGE_EXTRACT_AND_RUN=1 ARCH=x86_64 \
    "$APPIMAGETOOL" --no-appstream "$APP" "$OUT"

echo ""
echo "=== Done: $OUT ($(du -h "$OUT" | cut -f1)) ==="
sha256sum "$OUT"
