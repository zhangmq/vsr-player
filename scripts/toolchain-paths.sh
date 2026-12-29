#!/bin/bash
# Host toolchain path discovery shared by the shell build helpers.
#
# Linux distributions disagree on where CUDA Toolkits and Qt 6 tools live
# (Arch: /opt/cuda + /usr/lib/qt6; Fedora: /usr/local/cuda + /usr/lib64/qt6).
# Discover these paths instead of hardcoding either layout. This file is
# sourced; it must not change shell options or produce output on import.

vsr_cuda_roots() {
    local d
    for d in "${CUDA_HOME:-}" "${CUDA_PATH:-}" "${CUDA_DIR:-}" \
             /opt/cuda /usr/local/cuda /usr; do
        [ -n "$d" ] || continue
        printf '%s\n' "$d"
    done
}

vsr_find_cuda_root() {
    local d
    while IFS= read -r d; do
        if [ -f "$d/include/cuda.h" ] && [ -f "$d/include/nvrtc.h" ]; then
            printf '%s\n' "$d"
            return 0
        fi
    done < <(vsr_cuda_roots)
    return 1
}

vsr_cuda_lib_dirs() {
    local root sub
    root="$(vsr_find_cuda_root)" || return 1
    for sub in lib64 lib; do
        [ -d "$root/$sub" ] && printf '%s\n' "$root/$sub"
    done
}

vsr_qt_query() {
    local key="$1" q out
    for q in qmake6 qmake6-qt6; do
        command -v "$q" >/dev/null 2>&1 || continue
        out="$("$q" -query "$key" 2>/dev/null | head -n 1 || true)"
        if [ -n "$out" ] && [ -d "$out" ]; then
            printf '%s\n' "$out"
        fi
    done
}

# Locate a Qt private header (e.g. rhi/qrhi.h or qpa/qplatformwindow_p.h) from
# the include roots reported by pkg-config and qmake. Distros may install the
# versioned private layout (<include>/QtGui/<ver>/QtGui/...) or a flatter one.
vsr_qt_private_header() {
    local rel="$1" inc d
    while IFS= read -r inc; do
        [ -n "$inc" ] && [ -d "$inc" ] || continue
        for d in "$inc"/QtGui/*/QtGui "$inc"/QtGui; do
            if [ -f "$d/$rel" ]; then
                printf '%s\n' "$d/$rel"
                return 0
            fi
        done
    done < <({
        pkg-config --variable=includedir Qt6Gui 2>/dev/null || true
        vsr_qt_query QT_INSTALL_HEADERS || true
    } | awk 'NF && !seen[$0]++')
    return 1
}

vsr_qt_tool_dirs() {
    {
        vsr_qt_query QT_INSTALL_BINS
        vsr_qt_query QT_HOST_BINS
        vsr_qt_query QT_INSTALL_LIBEXECS
        vsr_qt_query QT_HOST_LIBEXECS
        printf '%s\n' \
            /usr/lib/qt6/bin /usr/lib64/qt6/bin \
            /usr/lib/qt6/libexec /usr/lib64/qt6/libexec /usr/libexec/qt6
    } | awk 'NF && !seen[$0]++'
}

vsr_find_qt_tool() {
    local name="$1" dir cand
    while IFS= read -r dir; do
        for cand in "$name" "$name-qt6"; do
            if [ -x "$dir/$cand" ]; then
                printf '%s\n' "$dir/$cand"
                return 0
            fi
        done
    done < <(vsr_qt_tool_dirs)
    for cand in "$name" "$name-qt6"; do
        if command -v "$cand" >/dev/null 2>&1; then
            command -v "$cand"
            return 0
        fi
    done
    return 1
}

vsr_find_qt_aux_dir() {
    local kind="$1" key d
    case "$kind" in
        plugins) key=QT_INSTALL_PLUGINS ;;
        qml)     key=QT_INSTALL_QML ;;
        *) return 1 ;;
    esac
    while IFS= read -r d; do
        if [ -n "$d" ] && [ -d "$d" ]; then
            printf '%s\n' "$d"
            return 0
        fi
    done < <(vsr_qt_query "$key")
    for d in "/usr/lib/qt6/$kind" "/usr/lib64/qt6/$kind"; do
        if [ -d "$d" ]; then
            printf '%s\n' "$d"
            return 0
        fi
    done
    return 1
}
