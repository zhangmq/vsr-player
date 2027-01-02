#!/usr/bin/env bash
# Build the x86_64 vsr-player AppImage with pkgforge AnyLinux's quick-sharun.
#
# The AppImage is a public end-user package: it carries its own glibc, loader,
# Qt, FFmpeg, libplacebo, Mesa user-space drivers, Vulkan loader and all other
# user-space dependencies.  The host supplies only what must match its kernel:
# the kernel/modules/firmware, the NVIDIA proprietary driver stack, and the
# desktop/audio services.  quick-sharun turns the prepared /usr install into an
# AppDir; appimagetool then packs it with uruntime (DwarFS), so FUSE is not
# required at runtime.
#
# Usage (inside a disposable Arch Linux container, as root):
#
#   ./scripts/build_appimage.sh
#
# The container must contain the Arch build dependencies and:
#   * an official Qt 6.12.1+ binary tree at QT_PREFIX
#     (default /opt/qt-6.12.1/gcc_64; Qt 6.12.1 is built with ICU 73)
#   * CUDA Toolkit headers/libraries at CUDA_DIR (default /opt/cuda)
#   * libdvdread 7.1.1.  mpv v0.42.0's DVDA code uses fields that 7.1.2 removed
#     (asv_ns/asvu_sa).  Use the Arch Linux Archive package or another 7.1.1
#     build; the script fails rather than silently building a broken package.
#   * Arch's FFmpeg 9.x/libplacebo 7.387.x, Wayland >= 1.23, Vulkan headers,
#     ncurses/glslc/xxd/meson/ninja, and the media/audio development packages.
#     Mesa must be the debloated LLVM-free build (quick-sharun rejects
#     libgallium linked against libLLVM), e.g. from
#     pkgforge-dev/archlinux-pkgs-debloated.
#
# This script installs app-owned files into /usr of the container, so it
# refuses to run on a host unless APPIMAGE_ALLOW_HOST_INSTALL=1 is set.  It
# never runs the built AppImage or any GUI/runtime test.
#
# Environment overrides:
#   QT_PREFIX, CUDA_DIR, MPV_BUILD_DIR, CLIENT_BUILD_DIR, BUILD_DIR, QUICK_SHARUN,
#   SKIP_MPV_BUILD=1, SKIP_CLIENT_BUILD=1, APPIMAGE_CHOWN=0
set -euo pipefail
umask 022

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

fail() { printf '❌ %s\n' "$*" >&2; exit 1; }
note() { printf '\n==> %s\n' "$*"; }

# Checked-in pin: the same quick-sharun revision was used to validate the
# packaging.  Update both constants deliberately when upgrading.
QUICK_SHARUN_COMMIT=441fd2fb3b2b330e9b21ac7f0d380716337e5d44
QUICK_SHARUN_SHA256=ed20825d55e1521d7e353a364603dbc70dc762ef205b614de328f4fe595ce31d
QUICK_SHARUN_URL="https://raw.githubusercontent.com/pkgforge-dev/Anylinux-AppImages/${QUICK_SHARUN_COMMIT}/useful-tools/quick-sharun.sh"

VERSION="$(grep -oP "version: '\K[^']+" meson.build | head -n1)"
[ -n "$VERSION" ] || fail "cannot read the project version from meson.build"
ARCH=x86_64

QT_PREFIX="${QT_PREFIX:-/opt/qt-6.12.1/gcc_64}"
CUDA_DIR="${CUDA_DIR:-${CUDA_HOME:-/opt/cuda}}"
MPV_BUILD_DIR="${MPV_BUILD_DIR:-$ROOT/build/mpv-arch}"
CLIENT_BUILD_DIR="${CLIENT_BUILD_DIR:-$ROOT/build/client-arch}"
BUILD_DIR="${BUILD_DIR:-$ROOT/build/appimage-anylinux}"
APPDIR="$BUILD_DIR/AppDir"
OUTDIR="$BUILD_DIR/out"
FINAL="$ROOT/build/vsr-player-${VERSION}-anylinux-${ARCH}.AppImage"
DIST_RPATH='$ORIGIN:$ORIGIN/../lib/vsr-player:$ORIGIN/../lib'

# ── environment guards ────────────────────────────────────────────────────
[ "$(uname -m)" = "$ARCH" ] || fail "this build produces an x86_64 AppImage (host is $(uname -m))"
[ -r /etc/os-release ] || fail "cannot read /etc/os-release"
# shellcheck disable=SC1091
. /etc/os-release
[ "${ID:-}" = arch ] || fail "run inside a standard Arch Linux container (found ID=${ID:-unknown}); CachyOS/Fedora/Ubuntu are not supported for the final bundle because their glibc/startup objects may require x86-64-v2/v3"
[ "$(id -u)" = 0 ] || fail "run as root inside the disposable Arch build container (the script installs app-owned files into /usr)"
if [ ! -e /.dockerenv ] && [ ! -e /run/.containerenv ] && [ "${APPIMAGE_ALLOW_HOST_INSTALL:-0}" != 1 ]; then
    fail "refusing to install into /usr on a host; run inside the Arch build container or set APPIMAGE_ALLOW_HOST_INSTALL=1"
fi

# The script wipes only these dedicated build directories, never build/ itself.
for _dir in "$MPV_BUILD_DIR" "$CLIENT_BUILD_DIR" "$BUILD_DIR"; do
    case "$(realpath -m "$_dir")" in
        "$ROOT"/build/*) ;;
        *) fail "refusing to use $_dir: build directories must live under $ROOT/build/" ;;
    esac
    [ "$(realpath -m "$_dir")" != "$(realpath -m "$ROOT/build")" ] || \
        fail "refusing to use build/ itself as a build directory"
done

for tool in meson ninja pkg-config patchelf readelf python3 xxd glslc tar sed grep sha256sum; do
    command -v "$tool" >/dev/null 2>&1 || fail "missing build tool: $tool"
done
command -v curl >/dev/null 2>&1 || command -v wget >/dev/null 2>&1 || \
    fail "need curl or wget to download quick-sharun and its helper tools"

# ── Qt installation ───────────────────────────────────────────────────────
[ -d "$QT_PREFIX" ] || fail "QT_PREFIX not found: $QT_PREFIX"
case "$(realpath -m "$QT_PREFIX")" in
    /usr|/usr/local) fail "QT_PREFIX must point at the official Qt binary tree, not at the system prefix" ;;
esac
[ -x "$QT_PREFIX/bin/qmake6" ] || fail "qmake6 not found under $QT_PREFIX/bin"
if command -v pacman >/dev/null 2>&1 && pacman -Q qt6-base >/dev/null 2>&1; then
    fail "distro qt6-base is installed; this build uses the official Qt tree. Use a clean Arch container without Arch Qt packages."
fi
export PATH="$QT_PREFIX/bin:$PATH"
export PKG_CONFIG_PATH="$QT_PREFIX/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
QT_VERSION="$("$QT_PREFIX/bin/qmake6" -query QT_VERSION 2>/dev/null | head -n1)"
[ -n "$QT_VERSION" ] || fail "cannot determine the Qt version"
if [ "$(printf '%s\n%s\n' '6.12.1' "$QT_VERSION" | sort -V | head -n1)" != '6.12.1' ]; then
    fail "Qt >= 6.12.1 is required (found $QT_VERSION)"
fi

# Runtime Qt libraries this application needs, including the ICU 73 shipped by
# the official Qt 6.12.1 binary distribution.  These are copied to /usr/lib so
# quick-sharun sees the same layout as a system Qt; the qml/plugin trees are
# copied to /usr/lib/qt6.
QT_LIBS=(
    libicudata.so.73 libicui18n.so.73 libicuuc.so.73
    libQt6Core.so.6 libQt6DBus.so.6 libQt6Gui.so.6 libQt6Network.so.6
    libQt6OpenGL.so.6 libQt6QmlDesignSupport.so.6 libQt6QmlLocalStorage.so.6
    libQt6QmlMeta.so.6 libQt6QmlModels.so.6 libQt6Qml.so.6
    libQt6QmlWorkerScript.so.6 libQt6QmlXmlListModel.so.6
    libQt6LabsFolderListModel.so.6
    libQt6QuickControls2Basic.so.6 libQt6QuickControls2BasicStyleImpl.so.6
    libQt6QuickControls2FluentWinUI3.so.6 libQt6QuickControls2FluentWinUI3StyleImpl.so.6
    libQt6QuickControls2Fusion.so.6 libQt6QuickControls2FusionStyleImpl.so.6
    libQt6QuickControls2Imagine.so.6 libQt6QuickControls2ImagineStyleImpl.so.6
    libQt6QuickControls2Impl.so.6 libQt6QuickControls2Material.so.6
    libQt6QuickControls2MaterialStyleImpl.so.6 libQt6QuickControls2Native.so.6
    libQt6QuickControls2.so.6 libQt6QuickControls2Universal.so.6
    libQt6QuickControls2UniversalStyleImpl.so.6 libQt6QuickDialogs2QuickImpl.so.6
    libQt6QuickDialogs2.so.6 libQt6QuickDialogs2Utils.so.6
    libQt6QuickEffects.so.6 libQt6QuickLayouts.so.6 libQt6QuickParticles.so.6
    libQt6QuickShapesDesignHelpers.so.6 libQt6QuickShapes.so.6 libQt6Quick.so.6
    libQt6QuickTemplates2.so.6 libQt6QuickVectorImageGenerator.so.6
    libQt6QuickVectorImageHelpers.so.6 libQt6QuickVectorImage.so.6
    libQt6Sql.so.6 libQt6Svg.so.6 libQt6WaylandClient.so.6
    libQt6WlShellIntegration.so.6 libQt6XcbQpa.so.6
)
for _lib in "${QT_LIBS[@]}"; do
    [ -e "$QT_PREFIX/lib/$_lib" ] || fail "missing Qt runtime library: $QT_PREFIX/lib/$_lib"
done
for _p in "plugins/platforms/libqwayland.so" "plugins/platforms/libqxcb.so" \
          "plugins/platforms/libqoffscreen.so" "plugins/tls/libqopensslbackend.so" \
          "plugins/platformthemes/libqxdgdesktopportal.so" \
          "plugins/wayland-shell-integration" "plugins/wayland-decoration-client" \
          "plugins/wayland-graphics-integration-client" \
          "qml/QtQuick" "qml/QtQml" "qml/Qt/labs/folderlistmodel"; do
    [ -e "$QT_PREFIX/$_p" ] || fail "missing Qt runtime asset: $QT_PREFIX/$_p"
done

# ── build prerequisite checks ─────────────────────────────────────────────
# shellcheck disable=SC1091
. "$ROOT/scripts/toolchain-paths.sh"
CUDA_ROOT="$(vsr_find_cuda_root)" || fail "CUDA headers not found (set CUDA_DIR to a CUDA Toolkit root)"
export CUDA_HOME="$CUDA_ROOT"
CUDA_LIBDIR=""
for _d in "$CUDA_ROOT/lib64" "$CUDA_ROOT/lib"; do
    if [ -e "$_d/libnvrtc.so.13" ] && [ -e "$_d/libcudart.so.13" ]; then
        CUDA_LIBDIR="$_d"
        break
    fi
done
[ -n "$CUDA_LIBDIR" ] || fail "CUDA runtime libraries not found under $CUDA_ROOT (need libnvrtc.so.13 and libcudart.so.13)"
CUDA_BUILTINS=""
for _f in "$CUDA_LIBDIR"/libnvrtc-builtins.so.13.*; do
    [ -e "$_f" ] || continue
    if [ -L "$_f" ]; then
        CUDA_BUILTINS="$(basename "$_f")"
        break
    fi
done
if [ -z "$CUDA_BUILTINS" ]; then
    for _f in "$CUDA_LIBDIR"/libnvrtc-builtins.so.13.*; do
        [ -e "$_f" ] || continue
        CUDA_BUILTINS="$(basename "$_f")"
        break
    done
fi
[ -n "$CUDA_BUILTINS" ] || fail "libnvrtc-builtins.so.13.* not found under $CUDA_LIBDIR"
[ -f "$CUDA_ROOT/EULA.txt" ] && [ -f "$CUDA_ROOT/LICENSE" ] || \
    fail "CUDA EULA.txt/LICENSE not found under $CUDA_ROOT"

for pc in libavcodec libavformat libavutil libplacebo vulkan wayland-client \
          wayland-protocols libarchive libbluray Qt6Core Qt6Quick Qt6Network \
          Qt6Gui Qt6WaylandClient dvdread ffnvcodec; do
    pkg-config --exists "$pc" || fail "pkg-config cannot find $pc (missing Arch build dependency?)"
done
echo "FFmpeg libavcodec:    $(pkg-config --modversion libavcodec)"
echo "libplacebo:          $(pkg-config --modversion libplacebo)"
echo "Qt (official):       $QT_VERSION"
echo "CUDA:                $CUDA_ROOT ($CUDA_LIBDIR)"

DVDREAD_VERSION="$(pkg-config --modversion dvdread 2>/dev/null || true)"
case "$DVDREAD_VERSION" in
    7.1.1*) ;;
    *) fail "libdvdread 7.1.1 is required by mpv v0.42.0's DVDA code (found ${DVDREAD_VERSION:-none}); 7.1.2 removed the asv_ns/asvu_sa fields. Install the 7.1.1 Arch package (e.g. from the Arch Linux Archive) before building." ;;
esac

# ── source builds ─────────────────────────────────────────────────────────
mkdir -p "$BUILD_DIR"

if [ "${SKIP_MPV_BUILD:-0}" != 1 ]; then
    note "Building mpv/libmpv with the project overlay"
    MPV_BUILD_DIR="$MPV_BUILD_DIR" BUILDTYPE=release FRUC_BACKEND=vfg \
        DIST_RPATH="$DIST_RPATH" CUDA_HOME="$CUDA_ROOT" \
        bash scripts/build_mpv.sh 2>&1 | tee "$BUILD_DIR/mpv-build.log"
fi
[ -x "$MPV_BUILD_DIR/_build/mpv" ] || fail "missing $MPV_BUILD_DIR/_build/mpv"
[ -e "$MPV_BUILD_DIR/_build/libmpv.so.2" ] || fail "missing $MPV_BUILD_DIR/_build/libmpv.so.2"

if [ "${SKIP_CLIENT_BUILD:-0}" != 1 ]; then
    note "Building the client against official Qt"
    rm -rf "$CLIENT_BUILD_DIR"
    CUDA_HOME="$CUDA_ROOT" meson setup "$CLIENT_BUILD_DIR" --buildtype=release \
        -Ddist-rpath="$DIST_RPATH" \
        -Dmpv-build-dir="$MPV_BUILD_DIR/_build" \
        -Dfruc_backend=vfg 2>&1 | tee "$BUILD_DIR/client-setup.log"
    ninja -C "$CLIENT_BUILD_DIR" 2>&1 | tee "$BUILD_DIR/client-build.log"
fi
[ -x "$CLIENT_BUILD_DIR/src/client/vsr-player" ] || fail "missing $CLIENT_BUILD_DIR/src/client/vsr-player"
for _m in libvsr-idle-wayland.so libvsr-color-feedback.so; do
    [ -e "$CLIENT_BUILD_DIR/src/client/$_m" ] || fail "missing $CLIENT_BUILD_DIR/src/client/$_m"
done

# The very failure we hit on the CachyOS host: its glibc start files carry
# x86-64-v3 in the ELF GNU property note, and glibc refuses to start such a
# BINARY on older CPUs.  Postpone the exhaustive AppDir scan to
# appimage-check.py; this quick gate catches our own executables early.
check_x86_baseline() {
    local f note
    for f in "$@"; do
        [ -e "$f" ] || fail "missing built file: $f"
        note="$(readelf -n "$f" 2>/dev/null | grep -E 'x86 ISA needed:.*x86-64-v[234]' || true)"
        [ -z "$note" ] || fail "$f requires a newer x86-64 ISA ($note); build in a standard Arch container (baseline x86-64), not CachyOS"
    done
}
check_x86_baseline \
    "$CLIENT_BUILD_DIR/src/client/vsr-player" \
    "$CLIENT_BUILD_DIR/src/client/libvsr-idle-wayland.so" \
    "$CLIENT_BUILD_DIR/src/client/libvsr-color-feedback.so" \
    "$MPV_BUILD_DIR/_build/mpv" \
    "$(readlink -f "$MPV_BUILD_DIR/_build/libmpv.so.2")"

# ── install into the build container's /usr ───────────────────────────────
note "Installing the app, official Qt runtime, CUDA toolkit and data into /usr"
rm -rf /usr/lib/vsr-player /usr/share/vsr-player /usr/share/doc/vsr-player
rm -rf /usr/lib/qt6/plugins /usr/lib/qt6/qml
rm -f /usr/lib/qt6/lib  # never let quick-sharun dereference this symlink

for _lib in "${QT_LIBS[@]}"; do
    cp -Lf "$QT_PREFIX/lib/$_lib" "/usr/lib/$_lib"
done
mkdir -p /usr/lib/qt6/plugins/platforms /usr/lib/qt6/plugins/tls /usr/lib/qt6/qml
for _p in libqwayland.so libqxcb.so libqoffscreen.so; do
    cp -Lf "$QT_PREFIX/plugins/platforms/$_p" "/usr/lib/qt6/plugins/platforms/$_p"
done
for _d in wayland-shell-integration wayland-decoration-client wayland-graphics-integration-client; do
    cp -a "$QT_PREFIX/plugins/$_d" "/usr/lib/qt6/plugins/$_d"
done
cp -Lf "$QT_PREFIX/plugins/tls/libqopensslbackend.so" /usr/lib/qt6/plugins/tls/libqopensslbackend.so
cp -a "$QT_PREFIX/qml/QtQuick" "$QT_PREFIX/qml/QtQml" /usr/lib/qt6/qml/
mkdir -p /usr/lib/qt6/qml/Qt/labs
cp -a "$QT_PREFIX/qml/Qt/labs/folderlistmodel" /usr/lib/qt6/qml/Qt/labs/
# Unused modules that pull extra Qt libraries (and one GPLv3-only module).
rm -rf /usr/lib/qt6/qml/QtQuick/Pdf /usr/lib/qt6/qml/QtQuick/VirtualKeyboard

install -Dm755 "$CLIENT_BUILD_DIR/src/client/vsr-player" /usr/bin/vsr-player
install -Dm755 "$MPV_BUILD_DIR/_build/mpv" /usr/bin/mpv-vsr
install -d /usr/lib/vsr-player
install -m755 "$MPV_BUILD_DIR/_build/libmpv.so.2" /usr/lib/vsr-player/libmpv.so.2
install -m755 "$CLIENT_BUILD_DIR/src/client/libvsr-idle-wayland.so" /usr/lib/vsr-player/libvsr-idle-wayland.so
install -m755 "$CLIENT_BUILD_DIR/src/client/libvsr-color-feedback.so" /usr/lib/vsr-player/libvsr-color-feedback.so

# Remove the build-time /opt Qt RPATH and use the post-deploy layout.
patchelf --set-rpath "$DIST_RPATH" /usr/bin/vsr-player
patchelf --set-rpath "$DIST_RPATH" /usr/bin/mpv-vsr
patchelf --set-rpath "$DIST_RPATH" /usr/lib/vsr-player/libmpv.so.2
patchelf --set-rpath '$ORIGIN:$ORIGIN/..' /usr/lib/vsr-player/libvsr-idle-wayland.so
patchelf --set-rpath '$ORIGIN:$ORIGIN/..' /usr/lib/vsr-player/libvsr-color-feedback.so

cp -Lf "$CUDA_LIBDIR/libnvrtc.so.13" /usr/lib/libnvrtc.so.13
cp -Lf "$CUDA_LIBDIR/libcudart.so.13" /usr/lib/libcudart.so.13
cp -Lf "$CUDA_LIBDIR/$CUDA_BUILTINS" "/usr/lib/$CUDA_BUILTINS"

mkdir -p /usr/share/vsr-player/fonts /usr/share/vsr-player/translations \
         /usr/share/doc/vsr-player/licenses
install -m644 third_party/material-icons/materialdesignicons-webfont.ttf \
    /usr/share/vsr-player/fonts/materialdesignicons-webfont.ttf
install -m644 "$CLIENT_BUILD_DIR/src/client/vsr-player_en.qm" \
    /usr/share/vsr-player/translations/vsr-player_en.qm
install -m644 "$CLIENT_BUILD_DIR/src/client/vsr-player_zh_CN.qm" \
    /usr/share/vsr-player/translations/vsr-player_zh_CN.qm

install -m644 LICENSE /usr/share/doc/vsr-player/licenses/LICENSE
for _l in GPL-3.0-only.txt LGPL-3.0-only.txt; do
    [ -f "licenses/$_l" ] && install -m644 "licenses/$_l" "/usr/share/doc/vsr-player/licenses/$_l"
done
install -m644 third_party/material-icons/LICENSE.txt /usr/share/doc/vsr-player/licenses/MaterialDesignIcons-LICENSE.txt
install -m644 third_party/mpv/LICENSE.GPL /usr/share/doc/vsr-player/licenses/mpv-LICENSE.GPL
install -m644 third_party/mpv/LICENSE.LGPL /usr/share/doc/vsr-player/licenses/mpv-LICENSE.LGPL
install -m644 "$CUDA_ROOT/EULA.txt" /usr/share/doc/vsr-player/licenses/NVIDIA-CUDA-EULA.txt
install -m644 "$CUDA_ROOT/LICENSE" /usr/share/doc/vsr-player/licenses/NVIDIA-CUDA-LICENSE.txt
for _d in README.md README_zh.md; do
    [ -f "$_d" ] && install -m644 "$_d" "/usr/share/doc/vsr-player/$_d"
done

QT_SERIES="${QT_VERSION%.*}"
cat > /usr/share/doc/vsr-player/licenses/QT-NOTICE.md <<EOF
# Qt ${QT_VERSION}

This AppImage bundles unmodified Qt ${QT_VERSION} shared libraries from the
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

# ── quick-sharun ──────────────────────────────────────────────────────────
QUICK_SHARUN="${QUICK_SHARUN:-$BUILD_DIR/quick-sharun.sh}"
if [ ! -f "$QUICK_SHARUN" ]; then
    mkdir -p "$(dirname "$QUICK_SHARUN")"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL --retry 5 -o "$QUICK_SHARUN" "$QUICK_SHARUN_URL"
    else
        wget -q --tries=5 -O "$QUICK_SHARUN" "$QUICK_SHARUN_URL"
    fi
fi
[ "$(sha256sum "$QUICK_SHARUN" | awk '{print $1}')" = "$QUICK_SHARUN_SHA256" ] || \
    fail "quick-sharun does not match the pinned revision $QUICK_SHARUN_COMMIT; refusing to build with an unverified helper"
chmod +x "$QUICK_SHARUN"

sed 's|@EXEC@|vsr-player|g' data/vsr-player.desktop.in > "$BUILD_DIR/vsr-player.desktop"
rm -rf "$APPDIR" "$OUTDIR"
mkdir -p "$OUTDIR"

# quick-sharun and appimagetool download/extract into $TMPDIR.  Use a private
# directory: a shared /tmp may contain files owned by another uid, and Linux's
# protected_regular rule then makes O_CREAT|O_TRUNC fail for the new user.
export TMPDIR="$BUILD_DIR/tmp"
rm -rf "$TMPDIR"
mkdir -p "$TMPDIR"

# Known dlopen-only inputs.  STRACE_MODE=0 is intentional: this script must not
# run the application.  If a new dlopen dependency is added to the player,
# list its library here (or run quick-sharun with STRACE_MODE=1 separately).
export APPDIR OUTPATH="$OUTDIR" VERSION ARCH MAIN_BIN=vsr-player
export DESKTOP="$BUILD_DIR/vsr-player.desktop" ICON="$ROOT/data/vsr-player.png"
export DEPLOY_QT=1 DEPLOY_QML=1 DEPLOY_QT_WEB_ENGINE=0
export DEPLOY_OPENGL=1 DEPLOY_VULKAN=1 DEPLOY_PIPEWIRE=1 DEPLOY_PULSE=1
export DEPLOY_GLIBC=1 DEPLOY_COMMON_LIBS=1
export STRACE_MODE=0
unset QT_LOCATION USE_HOST_DRIVERS || true

note "Deploying the AppDir with quick-sharun"
"$QUICK_SHARUN" \
    /usr/bin/vsr-player /usr/bin/mpv-vsr \
    /usr/lib/vsr-player/libmpv.so.2 \
    /usr/lib/vsr-player/libvsr-idle-wayland.so \
    /usr/lib/vsr-player/libvsr-color-feedback.so \
    /usr/lib/libnvrtc.so.13 "/usr/lib/$CUDA_BUILTINS" /usr/lib/libcudart.so.13 \
    /usr/share/vsr-player /usr/share/doc/vsr-player \
    2>&1 | tee "$BUILD_DIR/quick-sharun.log"

# QtQuick.Dialogs uses the platform theme for native file dialogs.  The host's
# KDE theme is not part of the official Qt bundle, so ship Qt's portal theme and
# select it explicitly; KDE and GNOME then show their real file choosers through
# xdg-desktop-portal.  The Qt.labs.folderlistmodel module above remains only as
# a fallback for desktops without a portal.
install -d "$APPDIR/lib/qt6/plugins/platformthemes"
install -m755 "$QT_PREFIX/plugins/platformthemes/libqxdgdesktopportal.so" \
    "$APPDIR/lib/qt6/plugins/platformthemes/libqxdgdesktopportal.so"
grep -qxF 'QT_QPA_PLATFORMTHEME=xdgdesktopportal' "$APPDIR/.env" 2>/dev/null || \
    printf 'QT_QPA_PLATFORMTHEME=xdgdesktopportal\n' >> "$APPDIR/.env"

# mpv's API requires LC_NUMERIC=C.  The GUI sets it in-process, but the bundled
# mpv-vsr CLI (also used for the AI prewarm child) starts in the user's locale,
# and a bundled library can call setlocale(LC_ALL, "") before mpv_create().
# Export it through sharun's .env so AppRun and every child process get it.
grep -qxF 'LC_NUMERIC=C' "$APPDIR/.env" 2>/dev/null || \
    printf 'LC_NUMERIC=C\n' >> "$APPDIR/.env"

# App-specific data/search paths that are fixed after quick-sharun has laid
# out the AppDir.  The Qt plugins/QML use relative RPATHs through qt6/lib.
ln -sfn ../share/vsr-player/translations "$APPDIR/bin/translations"
ln -sfn .. "$APPDIR/lib/qt6/lib"
[ -f "$APPDIR/share/vsr-player/fonts/materialdesignicons-webfont.ttf" ] || fail "icon font missing from AppDir"
[ -f "$APPDIR/share/vsr-player/translations/vsr-player_zh_CN.qm" ] || fail "translations missing from AppDir"
[ -f "$APPDIR/share/doc/vsr-player/README.md" ] || fail "README missing from AppDir"

note "Checking the AppDir statically (no execution)"
python3 scripts/appimage-check.py "$APPDIR"

note "Packing the AppImage"
"$QUICK_SHARUN" --make-appimage 2>&1 | tee "$BUILD_DIR/quick-sharun-make.log"

mapfile -t _images < <(find "$OUTDIR" -maxdepth 1 -type f -name '*.AppImage' -print)
[ "${#_images[@]}" -eq 1 ] || fail "expected exactly one AppImage in $OUTDIR, found ${#_images[@]}"
install -m755 "${_images[0]}" "$FINAL"
chmod +x "$FINAL"

if [ "${APPIMAGE_CHOWN:-1}" = 1 ] && [ "$(id -u)" = 0 ]; then
    _owner="$(stat -c '%u:%g' "$ROOT")"
    if [ "$_owner" != "0:0" ]; then
        for _p in "$BUILD_DIR" "$FINAL" "$MPV_BUILD_DIR" "$CLIENT_BUILD_DIR"; do
            [ -e "$_p" ] && chown -R "$_owner" "$_p"
        done
    fi
fi

echo ""
echo "=== Done: $FINAL (no runtime tests were run) ==="
ls -lh "$FINAL"
sha256sum "$FINAL"
