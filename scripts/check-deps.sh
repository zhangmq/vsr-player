#!/usr/bin/env bash
# check-deps.sh — Verify build-time dependencies are present (current architecture:
# libmpv patch build + Qt6 client).
#
# 插帧后端（环境变量 FRUC_BACKEND=vfg|rife，默认 vfg；与 build_mpv.sh /
# build-from-source.sh / build_release.sh 同一约定）：
#   vfg ：VFX VideoFrameGeneration —— **不需要** TensorRT/trtexec，
#         既不检查也不置 MISSING（缺 TRT 不得中止 vfg 构建）。
#   rife：RIFE + TensorRT —— trtexec 必需（RIFE 引擎构建），缺则 MISSING=1。
#
# 用法: ./scripts/check-deps.sh [--record|--prebuild]
#   --record  记录当前已构建产物的依赖快照（build/.dep-snapshot.tsv）。
#             每次成功构建后运行一次，作为"依赖漂移"检测的基线。
#             快照首行记录 FRUC_BACKEND；后端与记录不一致时只提示重录，不判失败。
#   --prebuild 只检查构建前置（不因旧构建产物漂移失败）；供 build-from-source 在
#              系统升级后重建时使用。VFX 运行时由 install.sh 下载/校验，不在本检查内。
set -euo pipefail

# Lightweight UI localization. VSR_LANG=zh|en overrides the system locale;
# non-Chinese locales default to English. No gettext dependency.
_ui_locale="${VSR_LANG:-${LC_ALL:-${LC_MESSAGES:-${LANG:-}}}}"
case "$_ui_locale" in
    zh*|*_CN*|*_TW*|*_HK*|*_SG*) UI_LANG=zh ;;
    *) UI_LANG=en ;;
esac
ui_text() {  # ui_text <zh> <en> (no trailing newline)
    if [ "$UI_LANG" = zh ]; then printf '%s' "$1"; else printf '%s' "$2"; fi
}
ui_say() {  # ui_say <zh> <en>
    ui_text "$1" "$2"; printf '\n'
}

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
. "$ROOT/scripts/toolchain-paths.sh"
MISSING=0
DRIFT=0
RECORD=0
PREBUILD=0
BUILT=0
STAGING_STALE=0
# 插帧后端（默认 vfg，与另三个脚本同约定）；未知值直接报错，避免被当成 vfg 静默放行。
FRUC_BACKEND="${FRUC_BACKEND:-vfg}"
case "$FRUC_BACKEND" in
    vfg|rife) ;;
    *) ui_say "❌ 未知 FRUC_BACKEND: $FRUC_BACKEND（支持 vfg | rife）" "❌ Unknown FRUC_BACKEND: $FRUC_BACKEND (supported: vfg | rife)" >&2; exit 2 ;;
esac

case "${1:-}" in
    --record) RECORD=1 ;;
    --prebuild) PREBUILD=1 ;;
    "") ;;
    *) ui_say "用法: $0 [--record|--prebuild]" "usage: $0 [--record|--prebuild]"; exit 2 ;;
esac

check_file() {
    if [ -f "$TP/$1" ] || [ -L "$TP/$1" ]; then
        echo "  ✅ $1"
    else
        echo "  ❌ $1 — MISSING"
        MISSING=1
    fi
}

check_cmd() {
    if command -v "$1" >/dev/null 2>&1; then
        echo "  ✅ $1"
    else
        echo "  ❌ $1 — MISSING"
        MISSING=1
    fi
}

check_pc_version() {
    local pc="$1" min="$2" label="${3:-$1}" ver
    if ver="$(pkg-config --modversion "$pc" 2>/dev/null)" && \
       pkg-config --atleast-version="$min" "$pc" 2>/dev/null; then
        echo "  ✅ $label $ver (>= $min)"
    else
        echo "  ❌ $label — need >= $min, found ${ver:-not installed}"
        MISSING=1
    fi
}

# VFX runtime is not a build prerequisite: the filters dlopen it at runtime.
# install.sh verifies or downloads it after the build (and asks for NVIDIA
# license acceptance before downloading).

echo ""
ui_say "=== third_party/ (随仓库分发) ===" "=== third_party/ (required source assets) ==="
check_file "material-icons/materialdesignicons-webfont.ttf"
check_file "mpv/meson.build"

echo ""
ui_say "=== 构建工具 ===" "=== Build tools ==="
check_cmd meson
check_cmd ninja
# lrelease may live outside PATH (Arch: /usr/lib/qt6/bin, Fedora: /usr/lib64/qt6/bin).
LRELEASE="$(vsr_find_qt_tool lrelease || true)"
if [ -n "$LRELEASE" ]; then
    echo "  ✅ lrelease ($LRELEASE)"
else
    echo "  ❌ lrelease — MISSING"
    MISSING=1
fi
check_cmd glslc
check_cmd xxd
check_pc_version Qt6Quick 6.11 "Qt6"
check_pc_version Qt6Network 6.11 "Qt6Network"
check_pc_version libarchive 3.4 "libarchive"
# The optional VFX download in the GUI goes through QtNetwork over HTTPS.
QT_PLUGINS_DIR="$(vsr_find_qt_aux_dir plugins || true)"
if [ -n "$QT_PLUGINS_DIR" ] && [ -f "$QT_PLUGINS_DIR/tls/libqopensslbackend.so" ]; then
    echo "  ✅ Qt TLS plugin ($QT_PLUGINS_DIR/tls/libqopensslbackend.so)"
else
    ui_say "  ❌ Qt TLS plugin (tls/libqopensslbackend.so) — MISSING; the GUI VFX download needs OpenSSL support in QtNetwork" \
           "  ❌ Qt TLS plugin (tls/libqopensslbackend.so) — MISSING; the GUI VFX download needs OpenSSL support in QtNetwork"
    MISSING=1
fi
QT_QRHI="$(vsr_qt_private_header rhi/qrhi.h || true)"
QT_QPA="$(vsr_qt_private_header qpa/qplatformwindow_p.h || true)"
if [ -n "$QT_QRHI" ]; then
    echo "  ✅ Qt private headers ($QT_QRHI)"
else
    echo "  ❌ Qt private header rhi/qrhi.h — MISSING (install Qt private dev headers: Fedora qt6-qtbase-private-devel, Debian/Ubuntu qt6-base-private-dev; Arch qt6-base)"
    MISSING=1
fi
if [ -z "$QT_QPA" ]; then
    echo "  ⚠ Qt private header qpa/qplatformwindow_p.h — missing (Wayland idle-inhibit module will be skipped)"
fi
CUDA_ROOT="$(vsr_find_cuda_root || true)"
if [ "${NO_RTX:-0}" = 1 ]; then
    ui_say "  ⚠ CUDA headers 跳过（--no-rtx：不编 VFX/CUDA 滤镜，AI 不可用）" "  ⚠ CUDA headers skipped (--no-rtx: VFX/CUDA filters not built; AI unavailable)"
elif [ -n "$CUDA_ROOT" ]; then
    echo "  ✅ $CUDA_ROOT/include (CUDA headers)"
else
    echo "  ❌ CUDA headers — MISSING (CUDA Toolkit; tried CUDA_HOME/CUDA_PATH, /opt/cuda, /usr/local/cuda)"
    MISSING=1
fi
if [ "${NO_RTX:-0}" = 1 ]; then
    ui_say "  ⚠ CUDA NVRTC 跳过（--no-rtx：不编 VFX/CUDA 滤镜，AI 不可用）" "  ⚠ CUDA NVRTC skipped (--no-rtx: VFX/CUDA filters not built; AI unavailable)"
elif [ -n "$CUDA_ROOT" ]; then
    NVRTC_FOUND=0
    NVRTC_DIR=""
    while IFS= read -r _nvrtc_dir; do
        [ -n "$_nvrtc_dir" ] || continue
        if { [ -e "$_nvrtc_dir/libnvrtc.so.13" ] || [ -e "$_nvrtc_dir/libnvrtc.so" ]; } && \
           compgen -G "$_nvrtc_dir/libnvrtc-builtins.so.*" >/dev/null; then
            NVRTC_FOUND=1
            NVRTC_DIR="$_nvrtc_dir"
            break
        fi
    done < <(vsr_cuda_lib_dirs || true)
    if [ "$NVRTC_FOUND" -eq 1 ]; then
        echo "  ✅ CUDA NVRTC ($NVRTC_DIR)"
    else
        echo "  ❌ CUDA NVRTC — MISSING (need libnvrtc.so.13/so and libnvrtc-builtins.so.* under $CUDA_ROOT/lib64 or lib)"
        MISSING=1
    fi
else
    echo "  ❌ CUDA NVRTC — MISSING (CUDA Toolkit not found)"
    MISSING=1
fi
if [ "${NO_RTX:-0}" = 1 ]; then
    ui_say "  ⚠ ffnvcodec 跳过（--no-rtx：CUDA 硬解禁用）" "  ⚠ ffnvcodec skipped (--no-rtx: CUDA hwdec disabled)"
else
    check_pc_version ffnvcodec 11.1.5.1
fi
check_pc_version vulkan 1.4.309 "Vulkan"
check_pc_version wayland-client 1.23.0 "Wayland client"
check_pc_version wayland-scanner 1.23.0 "wayland-scanner"
check_pc_version wayland-protocols 1.38
PLACEBO_VER="$(pkg-config --modversion libplacebo 2>/dev/null || true)"
if [ -n "$PLACEBO_VER" ] && \
   [ "$(printf '%s\n7.387.0\n' "$PLACEBO_VER" | sort -V | head -1)" = "7.387.0" ]; then
    echo "  ✅ libplacebo $PLACEBO_VER (>= 7.387.0)"
else
    echo "  ❌ libplacebo >= 7.387.0 — found ${PLACEBO_VER:-not installed} (required by mpv v0.42.0)"
    MISSING=1
fi

echo ""
# TensorRT 检查只在 rife 后端有意义（RIFE 引擎由 trtexec 构建）；vfg（默认）用
# VFX SDK 的 VideoFrameGeneration，既不检查也不置 MISSING——否则"没装 TensorRT"
# 会变成 vfg 构建的静默/显式中止。
if [ "$FRUC_BACKEND" = rife ]; then
    ui_say "=== RIFE / TensorRT（引擎构建与插帧） ===" "=== RIFE / TensorRT (engine build and interpolation) ==="
    if command -v trtexec >/dev/null 2>&1; then
        echo "  ✅ trtexec ($(trtexec --version 2>/dev/null | head -1 | grep -oE 'v[0-9.]+' | head -1))"
    else
        ui_say "  ❌ trtexec — MISSING (TensorRT；RIFE 引擎构建用，插帧不可用)" "  ❌ trtexec — MISSING (TensorRT; needed to build the RIFE engine; interpolation unavailable)"
        MISSING=1
    fi
    if [ -f /usr/lib/libnvinfer.so.11 ] || ls /usr/lib/libnvinfer.so.11* >/dev/null 2>&1; then
        echo "  ✅ libnvinfer.so.11 (TensorRT runtime)"
    else
        ui_say "  ⚠ libnvinfer.so.11 — 系统 TRT 未检测到（分发 tarball 自带捆绑版，dev 运行需系统 TRT）" "  ⚠ libnvinfer.so.11 — system TensorRT not detected (release tarballs bundle it; dev runs need system TensorRT)"
    fi
else
    ui_say "=== RIFE / TensorRT（fruc_backend=vfg：跳过） ===" "=== RIFE / TensorRT (fruc_backend=vfg: skipped) ==="
    ui_say "  ℹ fruc_backend=vfg：RIFE/TensorRT 不需要（跳过检查）" "  ℹ fruc_backend=vfg: RIFE/TensorRT not needed (skipping checks)"
fi

if [ "$PREBUILD" -eq 1 ]; then
    echo ""
    ui_say "=== 已构建产物的依赖漂移（系统库升级检测） ===" "=== Dependency drift of built artifacts (system library upgrade check) ==="
    ui_say "  ⏭  --prebuild：跳过旧构建产物漂移检查（构建完成后由 --record 刷新快照）" "  ⏭  --prebuild: skipping stale build-artifact checks (a --record run after the rebuild refreshes the snapshot)"
else
echo ""
ui_say "=== 已构建产物的依赖漂移（系统库升级检测） ===" "=== Dependency drift of built artifacts (system library upgrade check) ==="
# 背景（2026-09-11 事故）：系统媒体库 soname 升级会让已构建的二进制启动即失败——
#   libcdio 2.3.0→2.4.0 (.so.19→.so.21)、libbluray 1.4.1→1.5.0 (.so.3→.so.4)
# 本检查做两件事：① 缺失 soname ② 已解析库文件被替换。
# dev 产物缺失 = 致命（当前构建已被系统升级破坏）；staging 缺失 = 打包树过期（提示，不判失败）。
SNAPSHOT="$ROOT/build/.dep-snapshot.tsv"
DEV_TARGETS=(
    "build/mpv/_build/libmpv.so.2"
    "build/mpv/_build/mpv"
    "build/src/client/vsr-player"
)
STAGE_TARGETS=(
    "build/release-staging/lib/vsr-player/libmpv.so.2"
    "build/release-staging/vsr-player"
    "build/release-staging/mpv-vsr"
    "build/release-staging-full/lib/vsr-player/libmpv.so.2"
    "build/release-staging-full/vsr-player"
    "build/release-staging-full/mpv-vsr"
)
DEP_TARGETS=("${DEV_TARGETS[@]}" "${STAGE_TARGETS[@]}")

# 输出 <target>\t<soname>\t<resolved-path>\t<mtime>\t<size>
# staging 目标：RPATH 是 $ORIGIN/../lib/vsr-player（安装后才成立），未安装态直接
# ldd 会落到系统库——用 LD_LIBRARY_PATH 指向捆绑目录，模拟安装后的解析结果。
ldd_of() {
    local t="$1"
    if [[ "$t" == build/release-staging* ]]; then
        local base="$ROOT/$(printf '%s' "$t" | cut -d/ -f1-2)"
        LD_LIBRARY_PATH="$base/lib/vsr-player:$base/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" \
            ldd "$ROOT/$t" 2>/dev/null
    else
        ldd "$ROOT/$t" 2>/dev/null
    fi
}

snapshot_deps() {
    local t soname path
    # 只对 dev 产物记录 mtime/size：staging 的捆绑库每次打包都会重写 mtime，
    # 纳入快照会产生"库被替换"的误报（staging 只做缺失 soname 检查）。
    for t in "${DEV_TARGETS[@]}"; do
        [ -f "$ROOT/$t" ] || continue
        while IFS= read -r line; do
            soname="$(printf '%s' "$line" | awk '{print $1}')"
            path="$(printf '%s' "$line" | awk '{print $3}')"
            [ -n "$path" ] || continue
            # 只记录**系统库**：仓库内自建产物（libmpv/捆绑库）每次重建都变
            # mtime，纳入比对会在每次构建后误报"库被替换"。
            case "$path" in "$ROOT"/*) continue ;; esac
            printf '%s\t%s\t%s\t%s\t%s\n' "$t" "$soname" "$path" \
                "$(stat -Lc %Y "$path" 2>/dev/null || echo -)" \
                "$(stat -Lc %s "$path" 2>/dev/null || echo -)"
        done < <(ldd_of "$t" | awk '/=>/ && $3 ~ /^\// {print $1, "=>", $3}')
    done
}

BUILT=0
STAGING_STALE=0
for t in "${DEP_TARGETS[@]}"; do
    [ -f "$ROOT/$t" ] || continue
    BUILT=1
    # ldd 本身失败（≠ 库缺失）绝不能静默中止：set -e + pipefail 下
    # `missing="$(ldd_of … | awk | tr)"` 会直接 exit 1 且不打印任何信息
    # （2026-10 实测：ldd 瞬时返回非 0 即可触发）。探测失败仍判失败（DRIFT=1），
    # 但必须把原因明确打出来；空结果不走下面的"缺失"判定，避免误报成缺库。
    ldd_raw="$(ldd_of "$t" || true)"
    if [ -z "$ldd_raw" ]; then
        ui_say "  ⚠ $t — ldd 探测失败（非库缺失，请重跑确认；本次判为依赖状态未知）" "  ⚠ $t — ldd probe failed (not necessarily missing libraries; run again to confirm; treating dependency state as unknown)"
        DRIFT=1
        continue
    fi
    missing="$(printf '%s\n' "$ldd_raw" | awk '/not found/ {print $1}' | tr '\n' ' ')"
    [ -n "$missing" ] || continue
    if [[ "$t" == build/release-staging/* ]]; then
        ui_say "  ⚠ $t — 缺失: $missing（打包树过期 → ./scripts/build_release.sh）" "  ⚠ $t — missing: $missing (stale staging tree → ./scripts/build_release.sh)"
        STAGING_STALE=1
    else
        ui_say "  ❌ $t — 缺失: $missing（系统库已升级 → ./scripts/build_mpv.sh && ninja -C build）" "  ❌ $t — missing: $missing (system libraries upgraded → ./scripts/build_mpv.sh && ninja -C build)"
        DRIFT=1
    fi
done

if [ "$BUILT" -eq 0 ]; then
    ui_say "  ⏭  未发现已构建产物（先构建再检查）" "  ⏭  no built artifacts found (build first, then check)"
elif [ "$RECORD" -eq 1 ]; then
    # 首行记录后端身份：rife/vfg 决定 libmpv 与客户端是否 NEEDED libnvinfer*，
    # 后端一旦切换，旧快照记录的"应解析库集合"就不再覆盖当前产物。
    { echo "# fruc_backend=$FRUC_BACKEND"; snapshot_deps; } > "$SNAPSHOT"
    ui_say "  ✅ 已记录依赖快照: build/.dep-snapshot.tsv（$(awk '!/^#/' "$SNAPSHOT" | wc -l) 条，fruc_backend=$FRUC_BACKEND）" "  ✅ recorded dependency snapshot: build/.dep-snapshot.tsv ($(awk '!/^#/' "$SNAPSHOT" | wc -l) entries, fruc_backend=$FRUC_BACKEND)"
elif [ -f "$SNAPSHOT" ]; then
    # 后端身份与记录不符 → 只提示重录（信息性）。**不**参与下面的漂移判定，
    # 也不改退出码：真实漂移（soname 缺失 / 已解析库被替换）照旧判失败。
    SNAP_BACKEND="$(sed -n 's/^# fruc_backend=//p' "$SNAPSHOT" | head -1 || true)"
    if [ -n "$SNAP_BACKEND" ] && [ "$SNAP_BACKEND" != "$FRUC_BACKEND" ]; then
        ui_say "  ℹ 快照记录于 fruc_backend=$SNAP_BACKEND，当前 $FRUC_BACKEND——后端已切换，请重跑 --record" "  ℹ snapshot recorded for fruc_backend=$SNAP_BACKEND, current is $FRUC_BACKEND — backend changed; re-run with --record"
    fi
    declare -A cur=()
    while IFS=$'\t' read -r tgt soname path mtime size; do
        cur["$tgt|$soname"]="$mtime|$size"
    done < <(snapshot_deps)
    CHANGED=0
    while IFS=$'\t' read -r tgt soname path mtime size; do
        case "$tgt" in \#*) continue ;; esac   # 快照头（`# fruc_backend=…`）不是数据行
        now="${cur["$tgt|$soname"]:-}"
        [ -n "$now" ] || continue          # 缺失情况已在上面报过
        if [ "$now" != "$mtime|$size" ]; then
            ui_say "  ⚠ $soname 自构建后被替换（$path）" "  ⚠ $soname was replaced since the build ($path)"
            CHANGED=1
        fi
    done < "$SNAPSHOT"
    if [ "$CHANGED" -eq 1 ]; then
        ui_say "     → 系统媒体库有变动，建议重建：./scripts/build_mpv.sh && ninja -C build" "     → system media libraries changed; rebuild recommended: ./scripts/build_mpv.sh && ninja -C build"
        DRIFT=1
    else
        ui_say "  ✅ 无漂移（与构建时快照一致）" "  ✅ no drift (matches the build-time snapshot)"
    fi
else
    ui_say "  ⏭  无快照基线——构建成功后运行 ./scripts/check-deps.sh --record 建立" "  ⏭  no snapshot baseline — run ./scripts/check-deps.sh --record after a successful build"
fi

fi

echo ""
if [ "$MISSING" -eq 1 ]; then
    echo ""
    ui_say "缺少依赖。安装方法见 docs/third-party-setup.md。" "Missing dependencies. See docs/third-party-setup-en.md for setup instructions."
    exit 1
elif [ "$DRIFT" -eq 1 ]; then
    ui_say "系统库与已构建产物不匹配（见上）。重建：./scripts/build_mpv.sh && ninja -C build" "System libraries do not match the built artifacts (see above). Rebuild: ./scripts/build_mpv.sh && ninja -C build"
    exit 1
fi

if [ "$STAGING_STALE" -eq 1 ]; then
    ui_say "⚠ 打包树 build/release-staging 已过期——发布前需重新打包：./scripts/build_release.sh" "⚠ build/release-staging is stale — repackage before release: ./scripts/build_release.sh"
fi
echo "All dependencies present."
echo "Build: ./scripts/build_mpv.sh && ninja -C build"
echo "Release: ./scripts/build_release.sh"
