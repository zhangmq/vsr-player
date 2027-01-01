#!/usr/bin/env bash
# gen-components.sh — 生成发布包的「组件版本表」(COMPONENTS.md)。
#
# 用户 2026-10-26 定的发版规则：
#   - **完整版（full）**：携带所有依赖 → 表里逐条列出"本包自带"的库与版本；
#   - **标准版（standard）**：不携带第三方依赖 → 表里逐条列出"要求系统提供"的
#     SONAME 与构建机上的实际版本，用户/排障时一眼能对上。
# 表由产物本身推导（readelf NEEDED + 构建机解析结果），不是手写清单，因此不会过期。
#
# 用法: gen-components.sh <stage-dir> <variant> [<tarball>]
set -euo pipefail

STAGE="${1:?stage dir}"
VARIANT="${2:?variant}"
[ -d "$STAGE" ] || { echo "no such stage: $STAGE" >&2; exit 2; }

OUT="$STAGE/COMPONENTS.md"
BIN="$STAGE/vsr-player"
LIB="$STAGE/lib/vsr-player"
VER="$(grep -oP "version: '\\K[^']+" "$(dirname "$0")/../meson.build" 2>/dev/null | head -1)"

needed_of() { readelf -d "$1" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
soname_of() { readelf -d "$1" 2>/dev/null | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p' | head -1; }
resolve() {  # resolve <soname> -> 构建机上解析到的真实路径
    local so="$1" p qtlib="${QT_LIB_DIR:-}"
    [ -n "$qtlib" ] || [ -z "${QT_PREFIX:-}" ] || qtlib="$QT_PREFIX/lib"
    # `exit` in awk closes the pipe early; with `set -o pipefail` ldd can
    # then fail with SIGPIPE and abort the whole build.  Read both outputs to
    # EOF and tolerate ldd's status (a staged binary may intentionally miss
    # its bundled libmpv or the official Qt tree is outside ldconfig).
    p="$(ldd "$BIN" 2>/dev/null | awk -v n="$so" '$1==n{print $3}')" || true
    if [ -n "$p" ] && [ -e "$p" ]; then
        printf '%s' "$p"
        return 0
    fi
    p="$(ldd "$LIB/libmpv.so.2" 2>/dev/null | awk -v n="$so" '$1==n{print $3}')" || true
    if [ -n "$p" ] && [ -e "$p" ]; then
        printf '%s' "$p"
        return 0
    fi
    if [ -n "$qtlib" ] && [ -e "$qtlib/$so" ]; then
        printf '%s' "$qtlib/$so"
    fi
    return 0
}
human() { numfmt --to=iec --suffix=B "$1" 2>/dev/null || echo "$1 B"; }

# ── mpv 自己声明的最低版本（**从 meson.build 解析，不硬编码**）─────────────
# mpv 的 `dependencies = [libass, libav*, libplacebo]` 是硬性依赖，且带 version floor；
# 这些 floor 才是"系统够不够"的判据（比"我们构建机用了哪版"更有指导性）。
declare -A MINVER=()
MPV_MESON="$(dirname "$0")/../third_party/mpv/meson.build"
if [ -f "$MPV_MESON" ]; then
    while read -r name ver; do
        [ -n "$name" ] && MINVER["$name"]="$ver"
    done < <(grep -E "dependency\('[^']+', *version" "$MPV_MESON" \
             | sed -nE "s/.*dependency\('([^']+)', *version: *'>= *([0-9.]+)'.*/\1 \2/p")
fi
# pkg-config 名 ↔ SONAME 基名不一致的少数几个（其余按"去 lib 前缀 + 小写"兜底）
declare -A ALIAS=(
    [libasound]=alsa [libEGL]=egl [libgbm]=gbm [libvdpau]=vdpau
    [libdvdnav]=dvdnav [libmujs]=mujs [liblcms2]=lcms2 [libzimg]=zimg
    [librubberband]=rubberband [libxkbcommon]=xkbcommon [libvulkan]=vulkan
    [libX11]=x11 [libXext]=xext [libXfixes]=xfixes [libXrandr]=xrandr
    [libXpresent]=xpresent [libXss]=xscrnsaver
)
minver_of() {  # minver_of <soname> -> mpv 要求的最低版本（没有则空）
    local base="${1%.so*}" key
    if [ -n "${ALIAS[$base]:-}" ]; then
        printf '%s' "${MINVER[${ALIAS[$base]}]:-}"; return
    fi
    local v="${MINVER[$base]:-}"
    if [ -n "$v" ]; then printf '%s' "$v"; return; fi
    key="${base#lib}"; key="${key,,}"
    printf '%s' "${MINVER[$key]:-}"
}

# 本包自带的库：full 把 Qt 放在 <stage>/lib/（不是 lib/vsr-player/），
# 所以两个目录都要扫——否则表里会把 Qt 误报成"系统提供"（2026-10-26 实测踩到）。
mapfile -t BUNDLED < <( { find "$LIB" -maxdepth 1 -name '*.so*' -type f
                          [ -d "$STAGE/lib" ] && find "$STAGE/lib" -maxdepth 1 -name 'lib*.so*' -type f; } \
                        | sort -u)

# 所有 NEEDED（去掉 glibc 家族：那不是"组件"，是操作系统底座）
mapfile -t NEEDED < <( { needed_of "$BIN"; needed_of "$LIB/libmpv.so.2"; } \
    | grep -vE '^(libc|libm|libpthread|libdl|librt|libgcc_s|libmvec|libresolv|libutil|libnsl)\.so' \
    | sort -u)

is_bundled() { local n="$1" f; for f in "${BUNDLED[@]}"; do [ "$(basename "$f")" = "$n" ] && { printf '%s' "$f"; return 0; }; done; return 1; }

{
    echo "# 组件版本表 — vsr-player${VER:+ $VER}（$VARIANT）"
    echo
    echo "> 本文件由 \`scripts/gen-components.sh\` 从产物本身推导（readelf NEEDED + 构建机解析结果），"
    echo "> 每次打包自动重新生成，不是手写清单。"
    echo
    echo "- 构建时间：$(date -Iseconds)"
    echo "- 变体：**$VARIANT**"
    if [ "$VARIANT" = full ]; then
        echo "- 自带依赖：**是**（第三方库随包携带，目标机不需要装）"
    else
        echo "- 自带依赖：**否**（第三方库由系统提供；缺失会在安装自检里明确报错，不会静默）"
    fi
    echo "- 构建机：$(uname -srm)"
    for p in /etc/os-release; do
        [ -f "$p" ] && echo "- 构建机发行版：$(. "$p" && echo "${PRETTY_NAME:-?}")"
    done
    echo
    echo "## 本包携带的库（${#BUNDLED[@]} 个）"
    if [ -d "$STAGE/lib/qt6" ]; then
        echo
        echo "另有 Qt 运行时：\`lib/qt6/plugins\`（$(find "$STAGE/lib/qt6/plugins" -name '*.so' 2>/dev/null | wc -l) 个插件）"
        echo "与 \`lib/qt6/qml\`（$(find "$STAGE/lib/qt6/qml" -name '*.so' 2>/dev/null | wc -l) 个 QML 模块）。"
    fi
    echo
    echo "| 文件 | SONAME | 大小 |"
    echo "|---|---|---|"
    for f in "${BUNDLED[@]}"; do
        printf '| `%s` | %s | %s |\n' "$(basename "$f")" "$(soname_of "$f" || echo "（无 SONAME）")" \
            "$(human "$(stat -c %s "$f")")"
    done
    echo
    if [ "$VARIANT" = full ]; then
        echo "## 目标机额外要求"
    else
        echo "## 要求系统提供（本包未携带；构建机上的版本见右列）"
    fi
    echo
    echo "| SONAME | 构建机版本 | mpv 要求 | 说明 |"
    echo "|---|---|---|---|"
    for n in "${NEEDED[@]}"; do
        if bf="$(is_bundled "$n")"; then
            printf '| `%s` | （本包自带） | — | %s |\n' "$n" "$(basename "$bf")"
            continue
        fi
        p="$(resolve "$n")"
        if [ -n "$p" ] && [ -e "$p" ]; then
            real="$(basename "$(readlink -f "$p")")"
            note="系统提供"
        else
            real="?"
            note="⚠ 构建机上未解析到（请核对）"
        fi
        mv="$(minver_of "$n")"
        mvcol="—"; [ -n "$mv" ] && mvcol="≥ $mv"
        printf '| `%s` | `%s` | %s | %s |\n' "$n" "$real" "$mvcol" "$note"
    done
    echo
    echo "## 外部组件 / 环境要求"
    echo
    echo '| 组件 | 要求 |'
    echo '|---|---|'
    echo '| NVIDIA 驱动 | 支持 VFX SDK 1.3.1（要求 570.190+ / 580.82+ / 590.44+；含 `libcuda.so.1`） |'
    echo '| VideoFX (VFX) SDK | **不随包分发**；可选组件：`install.sh` 首次安装时会询问，同意后从 pypi.nvidia.com 取固定版本 0.2.1.0（SHA-256 校验；SDK 1.3.1.0，含 VideoFrameGeneration / TrueHDR / ngx-vsr 1.8.3）；跳过或失败不影响安装，之后可在应用内下载 |'
    echo '| Vulkan loader | `libvulkan.so.1`（Qt Quick 渲染必需）；**构建期**还需 Vulkan 头 ≥ 1.3（FFmpeg/libplacebo 公共头依赖） |'
    echo '| mpv 的构建期依赖 | wayland-protocols ≥ 1.38 与 wayland-scanner ≥ 1.23.0（因我们传 `-Dwayland=enabled`）；只在构建机需要，目标机不需要 |'
    if [ "$VARIANT" = full ]; then
        echo '| Qt | **已随包捆绑**（`lib/libQt6*.so.6` + `lib/qt6/{plugins,qml}`），目标机不需要系统 Qt |'
    else
        echo '| Qt | 系统 Qt **≥ 6.12**（GUI；`mpv-vsr` 命令行版不需要） |'
    fi
    echo '| FFmpeg ABI | 见上表各 `libav*/libsw*.so.*`（本包按这些 SONAME 构建） |'
    if [ -e "$STAGE/lib/vsr-player/libQt6Quick.so.6" ] || [ -e "$STAGE/lib/libQt6Quick.so.6" ]; then
        echo '| Qt (patched) | This package ships `libQt6Quick` = Qt 6.12.0 + **QTBUG-151831** (swapchain not recreated after an out-of-date frame -> picture freezes) and `libQt6Gui` + **QTBUG-150279** (missing Wayland endFrame -> deadlock when closing the window). Whether they take effect is decided by the host Qt version at install time; see `licenses/QT-MODIFICATION-NOTICE.md` |'
    fi
    echo
    echo "## 排障速查"
    echo
    echo '```'
    echo 'vsr-player --help                      # 版本/用法'
    echo 'mpv-vsr --version                      # 内含的 mpv / libplacebo / FFmpeg 运行时版本'
    echo 'readelf -d ~/.local/lib/vsr-player/libmpv.so.2 | grep NEEDED'
    echo 'ldd ~/.local/bin/vsr-player | grep "not found"'
    echo '```'
} > "$OUT"

echo "  ✓ 组件版本表: $OUT（自带 ${#BUNDLED[@]} 个库 / NEEDED ${#NEEDED[@]} 条）"
