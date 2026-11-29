#!/bin/bash
# Distro-specific guidance for missing system libraries. Never installs anything.
#
# stdin: one line per missing library: "<soname> <needed-by> [<needed-by> ...]"
#        (install.sh collects these from ldd and deps.manifest)
# env:   VSR_PM=pacman|apt|dnf|zypper   force the package manager (tests)
#        VSR_QUERY=0                    skip provider queries (offline / tests)
#
# Why a separate script: package names are not sonames (Debian ships
# libavcodec60/61, Fedora splits ffmpeg-free, CachyOS replaces zlib with
# zlib-ng-compat), so the only reliable source is the package manager itself.
# We ask it "which package provides this file?", fall back to a small table for
# pacman (where we can test it), and say plainly when nothing provides the exact
# soname -- in that case the standard tarball cannot work and the full tarball
# (bundles FFmpeg/Qt) or a source build is the answer.
set -uo pipefail

PM="${VSR_PM:-}"
DISTRO=""
if [ -r /etc/os-release ]; then
    # shellcheck disable=SC1091
    . /etc/os-release 2>/dev/null || true
    DISTRO="${PRETTY_NAME:-${NAME:-unknown}}"
fi
if [ -z "$PM" ]; then
    for c in pacman apt dnf zypper; do
        if command -v "$c" >/dev/null 2>&1; then PM="$c"; break; fi
    done
fi

declare -A WHO=()
ORDER=()
while read -r son who; do
    [ -n "${son:-}" ] || continue
    [ -n "${WHO[$son]+x}" ] || ORDER+=("$son")
    case " ${WHO[$son]:-} " in
        *" ${who:-} "*) ;;
        *) WHO[$son]="${WHO[$son]:-}${who:+ $who}" ;;
    esac
done
[ "${#ORDER[@]}" -gt 0 ] || exit 0

# Fallback table for pacman only: we can verify these names on our own machines
# (`pacman -Qo`). Other distros answer through the provider query below; a
# hand-written table for them would be wrong more often than right.
arch_pkg_for() {
    case "$1" in
        libavcodec.so.*|libavdevice.so.*|libavfilter.so.*|libavformat.so.*|libavutil.so.*|libswresample.so.*|libswscale.so.*) echo ffmpeg ;;
        libQt6Core.so.*|libQt6DBus.so.*|libQt6Gui.so.*) echo qt6-base ;;
        libQt6Qml.so.*|libQt6Quick.so.*|libQt6QuickControls2.so.*) echo qt6-declarative ;;
        libasound.so.*) echo alsa-lib ;;
        libass.so.*) echo libass ;;
        libarchive.so.*) echo libarchive ;;
        libbluray.so.*) echo libbluray ;;
        libcaca.so.*) echo libcaca ;;
        libcdio.so.*) echo libcdio ;;
        libcdio_cdda.so.*|libcdio_paranoia.so.*) echo libcdio-paranoia ;;
        libcurl.so.*) echo curl ;;
        libdisplay-info.so.*) echo libdisplay-info ;;
        libdrm.so.*) echo libdrm ;;
        libdvdnav.so.*) echo libdvdnav ;;
        libdvdread.so.*) echo libdvdread ;;
        libEGL.so.*|libgbm.so.*) echo libglvnd ;;
        libjack.so.*) echo jack2 ;;
        libjpeg.so.*) echo libjpeg-turbo ;;
        liblcms2.so.*) echo lcms2 ;;
        libluajit-5.1.so.*) echo luajit ;;
        libmujs.so*) echo mujs ;;
        libpipewire-0.3.so.*) echo libpipewire ;;
        libplacebo.so.*) echo libplacebo ;;
        libpulse.so.*) echo libpulse ;;
        librubberband.so.*) echo rubberband ;;
        libsixel.so.*) echo libsixel ;;
        libsndio.so.*) echo sndio ;;
        libuchardet.so.*) echo uchardet ;;
        libva.so.*|libva-drm.so.*|libva-wayland.so.*|libva-x11.so.*) echo libva ;;
        libvdpau.so.*) echo libvdpau ;;
        libvulkan.so.*) echo vulkan-icd-loader ;;
        libwayland-client.so.*|libwayland-cursor.so.*|libwayland-egl.so.*) echo wayland ;;
        libxkbcommon.so.*) echo libxkbcommon ;;
        libX11.so.*) echo libx11 ;;
        libXext.so.*) echo libxext ;;
        libXfixes.so.*) echo libxfixes ;;
        libXpresent.so.*) echo libxpresent ;;
        libXrandr.so.*) echo libxrandr ;;
        libXss.so.*) echo libxss ;;
        libXv.so.*) echo libxv ;;
        libzimg.so.*) echo zimg ;;
        *) ;;
    esac
}

query_pkg() {  # query_pkg <soname> -> package name or nothing
    [ "${VSR_QUERY:-1}" = "0" ] && return 0
    case "$PM" in
        pacman)
            command -v pacman >/dev/null 2>&1 || return 0
            timeout 15 pacman -F --machinereadable "$1" 2>/dev/null \
                | awk 'NF >= 3 { print $2; exit }' ;;
        dnf)
            command -v dnf >/dev/null 2>&1 || return 0
            timeout 20 dnf -q repoquery --whatprovides "*/$1" 2>/dev/null | head -1 ;;
        zypper)
            command -v zypper >/dev/null 2>&1 || return 0
            timeout 20 zypper -q what-provides "$1" 2>/dev/null \
                | awk '$1 == "S" || $1 == "i" { print $3; exit }' ;;
        apt)
            command -v apt-file >/dev/null 2>&1 || return 0
            timeout 20 apt-file -l search "$1" 2>/dev/null | head -1 ;;
        *) ;;
    esac
}

# FFmpeg is special: every major has its own symbol-version namespace, so a
# different major is rejected by the loader ("version `LIBAVUTIL_61' not found")
# and no package install can bridge it.
ffmpeg_family() {
    case "$1" in
        libavcodec.so.*|libavformat.so.*|libavutil.so.*|libavfilter.so.*|libavdevice.so.*|libswscale.so.*|libswresample.so.*) return 0 ;;
    esac
    return 1
}
ffmpeg_alt() {  # an installed soname of the same library with a DIFFERENT major
    local base="${1%%.so.*}"
    ldconfig -p 2>/dev/null \
        | awk -v b="$base" -v self="$1" '$1 ~ ("^" b "\\.so\\.[0-9]+$") && $1 != self { print $1; exit }'
}

declare -A PKG=()
PKGS=()
UNRESOLVED=()
for son in "${ORDER[@]}"; do
    if ffmpeg_family "$son" && [ -n "$(ffmpeg_alt "$son")" ]; then
        # The exact major is missing but another one is installed: `pacman -S
        # ffmpeg` would install the wrong ABI again, so this is unresolved by
        # construction (the dedicated message below explains why).
        UNRESOLVED+=("$son")
        continue
    fi
    pkg="$(query_pkg "$son")"
    if [ -z "$pkg" ] && [ "$PM" = "pacman" ]; then
        pkg="$(arch_pkg_for "$son")"
    fi
    if [ -z "$pkg" ]; then
        UNRESOLVED+=("$son")
        continue
    fi
    [ -n "${PKG[$pkg]+x}" ] || PKGS+=("$pkg")
    PKG[$pkg]=1
done

echo "  missing system libraries:"
for son in "${ORDER[@]}"; do
    printf '    %-28s %s\n' "$son" "(${WHO[$son]# })"
done
echo "  detected: ${DISTRO:-unknown} (${PM:-no package manager})"

if [ "${#PKGS[@]}" -gt 0 ]; then
    case "$PM" in
        pacman) echo "  install:  sudo pacman -Syu ${PKGS[*]}" ;;
        apt)    echo "  install:  sudo apt install ${PKGS[*]}" ;;
        dnf)    echo "  install:  sudo dnf install ${PKGS[*]}" ;;
        zypper) echo "  install:  sudo zypper install ${PKGS[*]}" ;;
        *)      echo "  install:  (unknown package manager) packages: ${PKGS[*]}" ;;
    esac
    if [ "$PM" = "pacman" ]; then
        echo "  note:     pacman -S <pkg> alone is a partial upgrade; use -Syu"
    fi
fi

FFMPEG_UNRESOLVED=()
OTHER_UNRESOLVED=()
for son in "${UNRESOLVED[@]}"; do
    case "$son" in
        libavcodec.so.*|libavformat.so.*|libavutil.so.*|libavfilter.so.*|libavdevice.so.*|libswscale.so.*|libswresample.so.*)
            FFMPEG_UNRESOLVED+=("$son") ;;
        *) OTHER_UNRESOLVED+=("$son") ;;
    esac
done

if [ "${#FFMPEG_UNRESOLVED[@]}" -gt 0 ]; then
    echo "  ❗ FFmpeg majors are not interchangeable:"
    for son in "${FFMPEG_UNRESOLVED[@]}"; do
        alt="$(ffmpeg_alt "$son")"
        if [ -n "$alt" ]; then
            printf '     %-26s this system provides %s (a different major)\n' "$son" "$alt"
        else
            printf '     %-26s no FFmpeg runtime of this generation on the system\n' "$son"
        fi
    done
    echo "     FFmpeg gives each major its own symbol-version namespace, so the loader"
    echo "     rejects a different one (\"version 'LIBAVUTIL_61' not found\") — installing"
    echo "     the distro's ffmpeg cannot bridge that. Use the full tarball (bundles"
    echo "     FFmpeg) or build from source."
fi

if [ "${#OTHER_UNRESOLVED[@]}" -gt 0 ]; then
    case "$PM" in
        dnf) echo "  query:    dnf provides '*/${OTHER_UNRESOLVED[0]}'" ;;
        zypper) echo "  query:    zypper what-provides ${OTHER_UNRESOLVED[0]}" ;;
        apt) echo "  query:    sudo apt install apt-file && sudo apt-file update && apt-file search ${OTHER_UNRESOLVED[0]}" ;;
        pacman) echo "  query:    pacman -Fy && pacman -F ${OTHER_UNRESOLVED[0]}" ;;
        *) echo "  query:    ask your package manager which package provides ${OTHER_UNRESOLVED[0]}" ;;
    esac
    echo "  ❗ unresolved: ${OTHER_UNRESOLVED[*]}"
    if [ "$PM" = "apt" ] && ! command -v apt-file >/dev/null 2>&1; then
        echo "     (apt-file is not installed, so nothing was queried — install it and"
        echo "      search the soname above; Debian package names carry the ABI version)"
    else
        echo "     nothing provides those exact ABIs (stale metadata? refresh it with the"
        echo "     query above). The standard tarball needs them: use the full tarball"
        echo "     (bundles FFmpeg/Qt) or build from source."
    fi
fi
