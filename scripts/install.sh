#!/usr/bin/env bash
# install.sh — 用户端安装 vsr-player（GUI + CLI + 捆绑依赖）。
#
# 环境纯净原则：
#   - 只复制文件到应用自属目录（~/.local/bin + ~/.local/lib/vsr-player/）
#   - 系统依赖（Qt/driver）只检测提示，绝不自动安装
#   - VFX 获取：下载前显示 NVIDIA 许可提示并要求输入 y 同意；同意后 curl 从 NVIDIA
#     官方索引（pypi.nvidia.com）wheel 纯下载 + 解压（不调用 pip 安装器，不碰 Python
#     环境）。VFX 是**可选组件**：拒绝/跳过/下载失败都不中止应用安装，之后可在应用
#     GUI 中补装（--accept-vfx-license 仍可供非交互安装显式接受，--no-vfx 仍表示跳过
#     并清理已有 VFX）。
#   - PATH 只提示，不修改 shell 配置
#   - VFX acquisition is pinned to nvidia-vfx 0.2.1.0 (SDK 1.3.1.0) and
#     SHA-256 verified; upgrading it is an explicit change to the constants below.
#
# 无 NVIDIA 机器（测试/开发用，不做发布包）：
#   NO_RTX=1 构建 + ./scripts/install.sh --dev --no-rtx
#   --no-rtx 只做两件事：不因缺 libcuda 中止；不装 VFX（等价 --no-vfx）——
#   既不下��� wheel，也**不复制** dev 树里已有的 third_party/nvvfx/lib（那里是
#   NPP/cuDNN/cudart，共 ~900 MB，无 N 卡机器上装进去纯属负担：实测 957 MB → 32 MB）。
#   **前提是 libmpv 本身不带 CUDA**（scripts/build_mpv.sh 的 NO_RTX=1 会打
#   -Dno_rtx=true，滤镜不编、无 libcuda/libnvrtc NEEDED），否则装完起不来。
#
# 双场景：
#   - tarball 内（分发）：源 = 脚本所在目录（vsr-player + lib/vsr-player/）
#   - 仓库内（dev）：源 = build 树（build/src/client + build/mpv-dist）
#
# 安装目标：
#   ~/.local/bin/vsr-player、mpv-vsr        # RPATH=$ORIGIN/../lib/vsr-player
#   ~/.local/lib/vsr-player/                # 捆绑库 + engine + VFX（共用）
#   ~/.local/share/vsr-player/fonts/        # 图标字体（main.cpp fallback）
#   ~/.local/share/vsr-player/licenses/nvidia-vfx/ # 自动下载的 NVIDIA 许可文本
#   ~/.local/share/applications/            # 桌面入口（应用菜单/启动器可见）
#   ~/.local/share/icons/hicolor/…/apps/    # 桌面图标（svg + 512 PNG）
#   ~/.local/bin/translations/              # 翻译（main.cpp fallback）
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

NO_VFX=0
NO_RTX=0
FORCE_DEV=0
ACCEPT_VFX_LICENSE=0
for arg in "$@"; do
    case "$arg" in
        --no-vfx) NO_VFX=1 ;;
        --no-rtx) NO_RTX=1; NO_VFX=1 ;;   # 无 NVIDIA 显卡的测试安装（libmpv 必须也是 no-rtx 构建）
        --dev)    FORCE_DEV=1 ;;   # 强制用 build/ dev 树（忽略可能过期的 dist 树）
        --accept-vfx-license) ACCEPT_VFX_LICENSE=1 ;;
        *) ui_say "未知参数: $arg" "Unknown argument: $arg" >&2; exit 2 ;;
    esac
done

if [ -z "${HOME:-}" ]; then
    echo "❌ HOME is not set: the installer targets ~/.local (bin/lib/share)" >&2
    exit 1
fi
HERE="$(cd "$(dirname "$0")" && pwd)"
BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib/vsr-player"
# VFX wheel ≥0.2.0.0 把 libcudart-<hash>.so.* 放在 nvidia_vfx.libs/（nvvfx/ 的兄弟
# 目录）；VFX 库的 RPATH 是 $ORIGIN/../../nvidia_vfx.libs，从 $LIB_DIR 出发唯一能
# 解析的位置就是 <$LIB_DIR 的父目录的父目录>/nvidia_vfx.libs（多处共用，单一事实源）。
VFX_SIBLING="$(dirname "$(dirname "$LIB_DIR")")/nvidia_vfx.libs"
FONT_DIR="$HOME/.local/share/vsr-player/fonts"
LIC_DIR="$HOME/.local/share/vsr-player/licenses/nvidia-vfx"

# Pinned VFX runtime. Upstream releases can change ABI/behavior, so this is
# intentionally not "latest"; upgrade through an explicit PR that updates the
# wheel, hash, and SDK version together.
VFX_WHEEL_VERSION="0.2.1.0"
VFX_SDK_VERSION="1.3.1.0"
VFX_WHEEL_FILE="nvidia_vfx-${VFX_WHEEL_VERSION}-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl"
VFX_WHEEL_SHA256="ade6f9191d43cf9d94d9e950cc11e38c3a790788f85b4565df8ceb578baf37e8"
VFX_VERSION_FILE="$LIB_DIR/VSR-VFX-WHEEL"

# dev：libmpv 只认这三个位置（VSR_MPV_BUILD 显式指定 > build/mpv > build/mpv-dist）。
# build/mpv 自 2026-11-27 起是指向 mpv-dist 的软链；build/mpv-nortx 是
# build_from_source.sh --no-rtx 的产物。⚠ 不回退 build/mpv042 之类旧基座目录：
# 装上去的 libmpv 没有新滤镜/新补丁，而且**没有任何报错**。
find_mpv_tree() {
    local c
    for c in "${VSR_MPV_BUILD:-}" "$SRC/build/mpv" "$SRC/build/mpv-dist"; do
        [ -n "$c" ] || continue
        if [ -f "$c/_build/libmpv.so.2" ] && [ -x "$c/_build/mpv" ]; then
            printf '%s' "$c/_build"
            return 0
        fi
    done
    return 1
}

# ── 源定位：tarball 场景（旁边有 vsr-player）优先，否则 dev 构建树 ──
SRC="$HERE"
if [ ! -x "$SRC/vsr-player" ] && [ ! -f "$SRC/lib/vsr-player/libmpv.so.2" ]; then
    SRC="$(cd "$HERE/.." && pwd)"   # 仓库根
    MODE=dev
    # dist 构建树（build_release.sh 产物）优先，dev 树（build/）兜底；
    # --dev 强制忽略 dist（发布树可能是很久以前建的 → 装回旧版本）
    if [ "$FORCE_DEV" -eq 0 ] && [ -x "$SRC/build/client-dist/src/client/vsr-player" ]; then
        GUI_BIN="$SRC/build/client-dist/src/client/vsr-player"
        CLI_BIN="$SRC/build/mpv-dist/_build/mpv"
        LIB_SRC="$SRC/build/release-staging/lib/vsr-player"
        ENG_SRC="$SRC/build/release-staging/engines"
    elif [ -x "$SRC/build/src/client/vsr-player" ]; then
        GUI_BIN="$SRC/build/src/client/vsr-player"
        if ! MPV_BUILD="$(find_mpv_tree)"; then
            echo "❌ no mpv build tree found (VSR_MPV_BUILD / build/mpv / build/mpv-dist lack libmpv.so.2 + mpv)" >&2
            echo "   usual: cp -a src/mpv/. build/mpv-dist/ && ninja -C build/mpv-dist/_build" >&2
            echo "   no-rtx: NO_RTX=1 MPV_BUILD_DIR=build/mpv-nortx bash scripts/build_mpv.sh" >&2
            exit 1
        fi
        CLI_BIN="$MPV_BUILD/mpv"
        LIB_SRC="$SRC/third_party/nvvfx/lib"     # dev：VFX 目录即库源
        # dev：libmpv 来自 mpv 构建树 —— 必须一起装，否则装出来的播放器用的
        # 还是旧 libmpv（新滤镜/补丁全部不生效，且没有任何报错）。
        MPV_LIB_SRC="$MPV_BUILD"
        ENG_SRC="$SRC/build/tests/fruc"          # dev：engine 构建目录
        DEV_VFX_COPY=1                            # dev：VFX 一并复制
    else
        echo "❌ no build artifacts: neither a tarball directory nor a build tree (run ./scripts/build_release.sh or a dev build first)" >&2
        exit 1
    fi
else
    MODE=tarball
    GUI_BIN="$SRC/vsr-player"
    CLI_BIN="$SRC/mpv-vsr"
    LIB_SRC="$SRC/lib/vsr-player"
    ENG_SRC="$SRC/engines"
fi
echo "=== vsr-player install (mode=$MODE, src=$SRC) ==="
if [ -r "$SRC/scripts/toolchain-paths.sh" ]; then
    # shellcheck disable=SC1091
    . "$SRC/scripts/toolchain-paths.sh"
fi

# ── 1. 系统依赖检查（只检测提示，不安装）────────────────────────────
echo "--- [1/6] system check ---"
OK=1
if ldconfig -p 2>/dev/null | grep -q "libcuda\.so\.1" || \
   find /usr/lib* -name "libcuda.so.1" 2>/dev/null | grep -q .; then
    echo "  ✅ NVIDIA driver (libcuda.so.1)"
elif [ "$NO_RTX" -eq 1 ]; then
    echo "  ⚠ no libcuda.so.1 — --no-rtx: not checked (libmpv must be a no-rtx build)"
else
    # libcuda/libnvrtc are loaded at runtime (video/filter/cuda_dyn.c), so the
    # package installs and starts without a driver — only the AI filters are
    # unavailable. Do NOT skip the VFX download below: install time is the only
    # chance to fetch it (the dGPU may be parked/disabled right now, and the
    # user should not have to reinstall later).
    echo "  ⚠ no NVIDIA driver found (libcuda.so.1) — AI features unavailable, everything else works"
    echo "     re-run this script once the driver is in place to enable AI (VFX runtime is checked/downloaded below)"
fi
# Soft check only: the manifest no longer lists libnvrtc (nothing links it any
# more), but the VSR yuv->rgba kernel is compiled by NVRTC at runtime, so its
# absence means "no AI" rather than "cannot install". Source builds already
# have the CUDA lib dir in libmpv's RPATH; this is just an accurate status
# check for both source and release installs.
CUDA_ROOT=""
if command -v vsr_find_cuda_root >/dev/null 2>&1; then
    CUDA_ROOT="$(vsr_find_cuda_root || true)"
fi
NVRTC_OK=0
if ldconfig -p 2>/dev/null | grep -q 'libnvrtc\.so'; then
    NVRTC_OK=1
elif { [ -f "${LIB_SRC:-}/libnvrtc.so.13" ] || [ -f "${LIB_DIR}/libnvrtc.so.13" ]; }; then
    NVRTC_OK=1
elif [ -n "$CUDA_ROOT" ]; then
    while IFS= read -r _nvrtc_dir; do
        [ -n "$_nvrtc_dir" ] || continue
        if { [ -e "$_nvrtc_dir/libnvrtc.so.13" ] || [ -e "$_nvrtc_dir/libnvrtc.so" ]; } && \
           compgen -G "$_nvrtc_dir/libnvrtc-builtins.so.*" >/dev/null; then
            NVRTC_OK=1
            break
        fi
    done < <(vsr_cuda_lib_dirs || true)
elif find /usr/lib* /opt/cuda/lib64 /usr/local/cuda/lib64 -maxdepth 2 -name 'libnvrtc.so*' 2>/dev/null | grep -q .; then
    NVRTC_OK=1
fi
if [ "$NVRTC_OK" -eq 1 ]; then
    echo "  ✅ CUDA NVRTC (libnvrtc.so)"
else
    echo "  ⚠ no libnvrtc found (CUDA Toolkit) — super-resolution unavailable (its kernel is compiled at runtime)"
fi
# 注意：`set -e` + `pipefail` 下，探测类命令失败必须显式兜底（`|| true`），
# 否则"未检测到"会变成"安装中止"——例如全依赖版的目标系统本就没有 Qt，
# 或无 GPU/驱动不可访问时 nvidia-smi 返回非 0（实测 exit 9）。
QT_VER="$(pkg-config --modversion Qt6Quick 2>/dev/null || true)"
QT_MAJOR="${QT_VER%%.*}"
QT_MINOR="$(printf '%s' "$QT_VER" | cut -d. -f2)"
QT_MIN_MINOR=12
[ "${MODE:-}" = dev ] && QT_MIN_MINOR=11
if [ -d "$SRC/lib/qt6" ]; then
    echo "  ✅ bundled Qt present (full variant) — system Qt not needed"
elif [ -n "$QT_VER" ] && [ "${QT_MAJOR:-0}" -ge 6 ] && [ "${QT_MINOR:-0}" -ge "$QT_MIN_MINOR" ]; then
    echo "  ✅ Qt $QT_VER (≥6.$QT_MIN_MINOR)"
else
    if [ "${MODE:-}" = dev ]; then
        echo "  ⚠ Qt not found or <6.11 (source builds require Qt >= 6.11; the GUI may not start)"
    else
        echo "  ⚠ Qt not found or <6.12 (the standard tarball requires Qt >= 6.12; the GUI may not start)"
        echo "     → use the full tarball from the releases page, which bundles Qt: vsr-player-<ver>-linux-x86_64-full.tar.xz"
    fi
fi
GPU_INFO="$(nvidia-smi --query-gpu=name,compute_cap --format=csv,noheader 2>/dev/null | head -1 || true)"
# nvidia-smi 失败时把错误文本打到 stdout（非 stderr），只接受正常 CSV（含逗号）
case "$GPU_INFO" in
    *,*) ;;
    *) GPU_INFO="" ;;
esac
if [ -n "$GPU_INFO" ]; then
    CC="${GPU_INFO##*, }"
    if [ -n "$CC" ] && LC_ALL=C awk -v cc="$CC" 'BEGIN { exit !(cc + 0 >= 8.9) }'; then
        ui_say "  ✅ GPU: $GPU_INFO（Ada/Blackwell → 可插帧）" "  ✅ GPU: $GPU_INFO (Ada/Blackwell → interpolation available)"
    elif [ -n "$CC" ] && LC_ALL=C awk -v cc="$CC" 'BEGIN { exit !(cc + 0 >= 8.0) }'; then
        ui_say "  ⚠ GPU: $GPU_INFO（VSR 可用；VFG 插帧需要 Ada/Blackwell；RIFE 源码构建需要 Ampere+）" "  ⚠ GPU: $GPU_INFO (VSR available; VFG interpolation needs Ada/Blackwell; RIFE source builds need Ampere+)"
    else
        ui_say "  ⚠ GPU: $GPU_INFO（Turing 或更早 → 插帧直通，VSR 不受影响）" "  ⚠ GPU: $GPU_INFO (Turing or older → interpolation passes through, VSR unaffected)"
    fi
else
    echo "  ⚠ nvidia-smi unavailable (no NVIDIA GPU? interpolation/VSR need one)"
fi
if [ "$OK" -eq 0 ]; then
    echo "required dependencies missing, install aborted (see ❌ above)" >&2
    exit 1
fi

# 覆盖**正在运行**的二进制：`cp` 会 ETXTBSY（Text file busy）失败且不报错退出，
# 之前的症状 = 安装输出全绿但 md5 没变（2026-10-26 连踩两次）。
# 修法：写临时文件再 rename（rename 只换目录项，不动被执行的 inode）。
# 原子复制到目录：写临时文件再 rename（见下面 [2/6] 的 SIGBUS 说明）
copy_into() {  # copy_into <dstdir> <src...>
    local dstdir="$1"; shift
    local f tmp rc=0
    for f in "$@"; do
        [ -e "$f" ] || continue
        tmp="$dstdir/.$(basename "$f").new.$$"
        if cp -L "$f" "$tmp" 2>/dev/null; then
            mv -f "$tmp" "$dstdir/$(basename "$f")"
        else
            rm -f "$tmp"; rc=1
        fi
    done
    return $rc
}

install_bin() {  # install_bin <src> <dst>
    local src="$1" dst="$2" tmp="$2.new.$$"
    if cp "$src" "$tmp"; then
        chmod +x "$tmp" && mv -f "$tmp" "$dst"
    else
        echo "  ❌ cannot write $dst (source $src)" >&2
        rm -f "$tmp"
        return 1
    fi
}

# 旧版本/旧 dev 安装可能留下 libmpv.so.2.6.0、libmpv.so.2.5.0 这类文件：SONAME 是
# libmpv.so.2，它们不会被加载，但会让"到底装的哪一版"难以判断（用 md5 抽查时踩过）。
# 只删本包/本次构建树不再提供的名字，正在运行的实例不受影响（rename/unlink 语义）。
prune_stale_libmpv() {  # prune_stale_libmpv <source dir>
    local srcdir="$1" f base
    for f in "$LIB_DIR"/libmpv.so "$LIB_DIR"/libmpv.so.*; do
        [ -e "$f" ] || continue
        base="$(basename "$f")"
        [ -e "$srcdir/$base" ] && continue
        rm -f "$f" && echo "  - removing stale libmpv: $base (no longer provided)"
    done
}

# ── 2. 复制自建部分 ──────────────────────────────────────────────────
echo "--- [2/6] install binaries + bundled libs ---"
mkdir -p "$BIN_DIR" "$LIB_DIR" "$FONT_DIR" "$BIN_DIR/translations"
install_bin "$GUI_BIN" "$BIN_DIR/vsr-player"
echo "  ✅ $BIN_DIR/vsr-player"
if [ -x "$CLI_BIN" ]; then
    install_bin "$CLI_BIN" "$BIN_DIR/mpv-vsr"
    echo "  ✅ $BIN_DIR/mpv-vsr"
fi
if [ -n "${MPV_LIB_SRC:-}" ] && [ -d "$MPV_LIB_SRC" ]; then
    # dev 树：libmpv.so / .so.2 / .so.2.5.0（copy_into 内部 -L 跟随软链并原子替换）。
    # ⚠ 只能用 -f 过滤：glob 还会匹配 meson 的构建子目录 libmpv.so.2.5.0.p/，
    # `cp -L` 拷目录会失败（set -e 直接中止安装，实测）。
    mpv_libs=()
    for f in "$MPV_LIB_SRC"/libmpv.so "$MPV_LIB_SRC"/libmpv.so.*; do
        [ -f "$f" ] && mpv_libs+=("$f")
    done
    [ ${#mpv_libs[@]} -gt 0 ] && copy_into "$LIB_DIR" "${mpv_libs[@]}"
    echo "  ✅ libmpv (dev build tree, ${#mpv_libs[@]} files) → $LIB_DIR/"
    prune_stale_libmpv "$MPV_LIB_SRC"
    # deps.manifest 是**发布包**的契约（构建期按 NEEDED 生成）。dev 安装不重建它，
    # 留着上一次发布包的清单只会在缺少 libcuda/libnvrtc（已改为运行时加载）的机器上
    # 报假失败。
    if [ -f "$LIB_DIR/deps.manifest" ]; then
        rm -f "$LIB_DIR/deps.manifest"
        echo "  - removed the old deps.manifest (only release packages generate one)"
    fi
fi
# ── Version gate for the Qt fix libraries (QTBUG-151831, QTBUG-150279) ────────────
# The bundled libQt6Quick.so.6 / libQt6Gui.so.6 are "Qt 6.12.0 + upstream fix"
# (QTBUG-151831: the swapchain is not recreated after an out-of-date frame, so the
# picture freezes on fullscreen; QTBUG-150279: a missing Wayland endFrame leaks the
# surface read lock, so closing the window deadlocks). They only match a host Qt
# that is exactly 6.12.0: older versions are ABI-incompatible (mixing them
# crashes), and 6.12.1+ already contains the fixes, where installing ours would
# shadow a newer official library. Hence install/skip by host Qt version, and drop
# stale copies when skipping.
sys_qt_version() {
    local v=""
    if command -v qmake6 >/dev/null 2>&1; then
        v="$(qmake6 -query QT_VERSION 2>/dev/null || true)"
    fi
    if [ -z "$v" ]; then
        local f
        for f in /usr/lib/libQt6Core.so.6.* /usr/lib64/libQt6Core.so.6.* \
                 /usr/lib/x86_64-linux-gnu/libQt6Core.so.6.*; do
            [ -e "$f" ] || continue
            v="${f##*.so.}"
            break
        done
    fi
    printf '%s' "$v"
}
SYS_QT="$(sys_qt_version)"
QT_FIX_ALLOW=0
QT_FIX_REASON=""
if [ -d "$SRC/lib/qt6" ]; then
    # The full variant bundles the whole Qt (6.12.0 at build time, the same source the
    # fix libraries come from), so it is independent of the host Qt and always gets
    # them. Checking the host Qt here would wrongly skip machines with Qt 6.11 and
    # leave them freezing on fullscreen.
    QT_FIX_ALLOW=1
    QT_FIX_REASON="bundled Qt"
elif [ "$SYS_QT" = "6.12.0" ]; then
    QT_FIX_ALLOW=1
    QT_FIX_REASON="host Qt $SYS_QT"
fi

# dev 模式的 LIB_SRC 就是 VFX 目录（third_party/nvvfx/lib）：--no-vfx/--no-rtx 时
# 绝不能拷 —— 那是 NPP/cuDNN/cudart 共 ~900 MB，无 N 卡机器上纯属负担（"不下载 VFX"
# 的承诺应当同样覆盖"不复制开发树里已有的 VFX"）。libmpv / Wayland 伙伴模块另走
# MPV_LIB_SRC 与下面的 partner 循环，不受影响。
if [ -d "$LIB_SRC" ] && [ "$MODE" = dev ] && [ "$NO_VFX" -eq 1 ]; then
    echo "  - skipping the VFX directory (--no-vfx/--no-rtx): $LIB_SRC"
    LIB_SRC=""
fi
if [ -d "$LIB_SRC" ]; then
    # ⚠ 必须**原子替换**（临时文件 + rename）：`cp` 直接覆盖会被
    # **正在运行的播放器** mmap 着——截断的瞬间进程收到 SIGBUS（实测 2026-10-26：
    # vo 线程在 libmpv.so.2 里 BUS_ADRERR，core dumped），等于安装把用户正在看的
    # 播放器打崩。rename 只换目录项，运行中的实例继续用旧 inode，下次启动才换新。
    # The Qt fix libraries are handled separately (version gate); everything else
    # is copied as one batch.
    lib_files=()
    for f in "$LIB_SRC"/*; do
        case "$(basename "$f")" in
            libQt6Quick.so.6*) continue ;;
        esac
        lib_files+=("$f")
    done
    [ ${#lib_files[@]} -gt 0 ] && copy_into "$LIB_DIR" "${lib_files[@]}"
    echo "  ✅ bundled libraries (libmpv + optical-media stack) → $LIB_DIR/"
    # dev 模式的 LIB_SRC 是 VFX 目录（没有 libmpv），绝不能拿它当"本包提供哪些
    # libmpv"的判据 —— dev 的清理已经在上面按 MPV_LIB_SRC 做过。
    [ "$MODE" = dev ] || prune_stale_libmpv "$LIB_SRC"
    for pair in "libQt6Quick.so.6:QTBUG-151831 (freeze on fullscreen)" \
                "libQt6Gui.so.6:QTBUG-150279 (deadlock on window close)"; do
        f="${pair%%:*}"; why="${pair#*:}"
        [ -e "$LIB_SRC/$f" ] || continue
        if [ "$QT_FIX_ALLOW" = "1" ]; then
            copy_into "$LIB_DIR" "$LIB_SRC/$f"
            echo "  ok Qt fix library $f -> $LIB_DIR/ ($QT_FIX_REASON, $why)"
        else
            rm -f "$LIB_DIR/$f"
            echo "  - skipping Qt fix library $f ($why): host Qt ${SYS_QT:-unknown} (>= 6.12.1 has it upstream)"
        fi
    done
fi
# A package built on a host with Qt >= 6.12.1 does not carry the fix libraries at all,
# so the loop above cannot see them -- drop copies installed by an older release, or the
# binary keeps loading a 6.12.0 libQt6Gui against a 6.12.1 libQt6Core and dies with
# "undefined symbol: _ZN14QObjectPrivateC2E16QtPrivate_6_12_0, version Qt_6_PRIVATE_API".
# Deliberately not gated on $LIB_SRC: `--dev --no-vfx` empties it above, and the stale
# libraries still have to go.
if [ "$QT_FIX_ALLOW" = "0" ]; then
    for f in libQt6Quick.so.6 libQt6Gui.so.6; do
        if [ -e "$LIB_DIR/$f" ]; then
            rm -f "$LIB_DIR/$f"
            echo "  - removed stale Qt fix library $f (host Qt ${SYS_QT:-unknown} has the fixes upstream)"
        fi
    done
fi
# dev 模式：按 docs 把 wheel 的 nvidia_vfx.libs 放在 third_party/nvidia_vfx.libs，
# 安装时必须落到上面 RPATH 期望的位置——否则装出来的库加载失败 → VSR 静默直通。
if [ "$MODE" = dev ] && [ "$NO_VFX" -eq 0 ] && [ -d "$SRC/third_party/nvidia_vfx.libs" ]; then
    mkdir -p "$VFX_SIBLING"
    # copy_into (temp + rename): libcudart is mmap'd by VFX in a running player, and a
    # plain cp truncates it in place (SIGBUS).
    copy_into "$VFX_SIBLING" "$SRC"/third_party/nvidia_vfx.libs/*.so* || true
    echo "  ✅ VFX cudart sibling (third_party/nvidia_vfx.libs) → $VFX_SIBLING/"
fi
# Wayland 伙伴模块（主程序运行时 dlopen，缺失只降级）：
#   libvsr-idle-wayland.so    空闲抑制（缺失 → 回退 D-Bus ScreenSaver）
#   libvsr-color-feedback.so  合成器给本窗口的表面色彩偏好（HDR 能力/峰值）；
#                             缺失会让 HDR 自动上屏**静默**退 SDR（#31 修过一次），
#                             tarball 里缺它属于打包缺陷 → 直接失败。
for mod in libvsr-idle-wayland.so libvsr-color-feedback.so; do
    src_mod=""
    for cand in "$SRC/build/src/client/$mod" "$LIB_SRC/$mod" "$SRC/lib/vsr-player/$mod"; do
        [ -f "$cand" ] && src_mod="$cand" && break
    done
    if [ -n "$src_mod" ]; then
        copy_into "$LIB_DIR" "$src_mod"
        echo "  ✅ $mod → $LIB_DIR/"
    elif [ "$mod" = "libvsr-color-feedback.so" ] && [ "$MODE" = tarball ]; then
        echo "  ❌ $mod missing from the package — HDR output would silently fall back to SDR (check the build_release.sh staging)" >&2
        exit 1
    else
        echo "  ⚠ $mod not built (idle inhibit falls back to D-Bus / HDR capability unreadable → SDR)"
    fi
done
# 全依赖版：捆绑的 Qt（库在 lib/，插件/QML 在 lib/qt6/）——镜像发行版布局，
# 使 Qt 插件自带的相对 RUNPATH（$ORIGIN/../../../）能解析到 <prefix>/lib。
QT_SRC="$SRC/lib/qt6"
PREFIX_DIR="$(dirname "$LIB_DIR")"              # ~/.local/lib
if [ -d "$QT_SRC" ]; then
    mkdir -p "$PREFIX_DIR"
    # Build the plugin/QML tree aside and swap directories: overwriting plugin .so files
    # that a running player has mapped is the same SIGBUS hazard as the libraries below.
    # Plugins are only dlopen'd during startup, so the short window without qt6/ is safe.
    rm -rf "$PREFIX_DIR/qt6.new"
    cp -a "$QT_SRC/." "$PREFIX_DIR/qt6.new/"
    if [ -d "$PREFIX_DIR/qt6" ]; then
        rm -rf "$PREFIX_DIR/qt6.old"
        mv "$PREFIX_DIR/qt6" "$PREFIX_DIR/qt6.old"
    fi
    mv "$PREFIX_DIR/qt6.new" "$PREFIX_DIR/qt6"
    rm -rf "$PREFIX_DIR/qt6.old"
    libs=0
    for so in "$SRC"/lib/libQt6*.so.*; do
        [ -e "$so" ] || continue
        copy_into "$PREFIX_DIR" "$so" && libs=$((libs+1))
    done
    echo "  ✅ bundled Qt ($libs libraries + plugins/QML) → $PREFIX_DIR/ (system Qt not needed)"
else
    # 本包/本次构建不自带 Qt（standard、dev）：清掉上一次 full 安装留下的捆绑 Qt。
    # 否则 $PREFIX_DIR/libQt6* 会经 RUNPATH 顶替系统 Qt；跨 6.12.x 混装（例如捆绑
    # 6.12.0 + 系统 6.12.1）正是 "undefined symbol: QObjectPrivate…private API"
    # 那一类启动崩溃的来源。删文件对正在运行的进程是安全的（inode 仍在）。
    if [ -d "$PREFIX_DIR/qt6" ] || ls "$PREFIX_DIR"/libQt6*.so.* >/dev/null 2>&1; then
        rm -rf "$PREFIX_DIR/qt6"
        rm -f "$PREFIX_DIR"/libQt6*.so.*
        echo "  - removed the bundled Qt of a previous full install (this package uses system Qt)"
    fi
fi

# ── 3. engine + 字体 + 翻译 ─────────────────────────────────────────
echo "--- [3/6] engine + fonts + translations ---"
# 后端推断（**推断，不是元数据**）：没有 backend 标记文件，用已有信号判断——
# 捆绑了 libnvinfer.so.11 ⇒ 该包具备 RIFE/TensorRT 能力（rife 源码构建或 rife
# tarball），此时缺 engine 才是真问题；没有 TRT 库 ⇒ VFG-only 包（发行默认），
# 本来就不带 RIFE engine，不该告警。
# 判据必须看**本包**（$SRC/lib/vsr-player/libnvinfer* 或 $SRC/engines/）是否为 rife 后端，
# 不能看已安装目录：~/.local/lib/vsr-player/ 会累积上一版安装的残留（先装 rife 包、
# 再装 vfg 包时，旧 TRT 库还在，会把 VFG 包误判成"rife 包缺引擎"并误报告警）。
HAS_TRT=0
[ -f "$LIB_DIR/libnvinfer.so.11" ] && HAS_TRT=1
HAS_TRT_IN_PKG=0
[ -f "$SRC/lib/vsr-player/libnvinfer.so.11" ] && HAS_TRT_IN_PKG=1
if [ -f "$ENG_SRC/rife_full_fp16.engine" ]; then
    cp "$ENG_SRC/rife_full_fp16.engine" "$LIB_DIR/"
    echo "  ✅ RIFE engine (ampere+ cross-arch) → $LIB_DIR/"
elif [ "$HAS_TRT_IN_PKG" -eq 1 ]; then
    echo "  ⚠ engine missing — interpolation passes through (build_release.sh builds it)"
else
    echo "  ℹ VFG backend: no TRT/engine in this package; interpolation uses VFX VideoFrameGeneration"
    [ "$HAS_TRT" -eq 1 ] && ui_say "     （注：$LIB_DIR/ 里有旧版 RIFE 的 TRT 库/引擎残留，不影响 VFG 使用）" "     (note: old RIFE TRT libraries/engines remain in $LIB_DIR/; VFG is unaffected)"
fi
# 组件版本表（发版必备）：装到 ~/.local/share/vsr-player/，排障时直接让用户发这个文件
if [ -f "$SRC/COMPONENTS.md" ]; then
    mkdir -p "$HOME/.local/share/vsr-player"
    cp "$SRC/COMPONENTS.md" "$HOME/.local/share/vsr-player/COMPONENTS.md"
    echo "  ✅ component manifest → ~/.local/share/vsr-player/COMPONENTS.md"
fi
FONT_SRC="$SRC/fonts/materialdesignicons-webfont.ttf"
[ -f "$FONT_SRC" ] || FONT_SRC="$SRC/third_party/material-icons/materialdesignicons-webfont.ttf"
if [ -f "$FONT_SRC" ]; then
    cp "$FONT_SRC" "$FONT_DIR/"
    echo "  ✅ icon font → $FONT_DIR/"
fi
TR_SRC="$SRC/translations"
[ -d "$TR_SRC" ] || TR_SRC="$SRC/build/client-dist/src/client"
# dev 构建树：meson 的 lrelease custom_target 把 .qm 放在 build/src/client/
# （此前漏了这一档 → dev 安装沿用了上一版旧 .qm，新增 UI 文案静默回退英文）
[ -d "$TR_SRC" ] || TR_SRC="$SRC/build/src/client"
if ls "$TR_SRC"/*.qm >/dev/null 2>&1; then
    cp "$TR_SRC"/*.qm "$BIN_DIR/translations/"
    echo "  ✅ translations → $BIN_DIR/translations/"
fi

# ── 4. 桌面集成（应用菜单/启动器入口 + 图标）─────────────────────────
# 入口内容 = data/vsr-player.desktop.in（单一事实源，含中英 Name/Comment），
# 这里只把 @EXEC@ 换成安装后的绝对路径（不依赖 PATH）。图标装进 hicolor
# （scalable SVG + 512 PNG，DE 自己挑）。缓存刷新是 best-effort：命令缺失
# （非 KDE / 无 gtk 工具）不算安装失败。
echo "--- [4/6] desktop integration ---"
DESKTOP_IN="$SRC/data/vsr-player.desktop.in"
APPS_DIR="$HOME/.local/share/applications"
ICON_BASE="$HOME/.local/share/icons/hicolor"
if [ -f "$DESKTOP_IN" ]; then
    mkdir -p "$APPS_DIR" "$ICON_BASE/scalable/apps" "$ICON_BASE/512x512/apps"
    sed "s|@EXEC@|$BIN_DIR/vsr-player|g" "$DESKTOP_IN" \
        > "$APPS_DIR/vsr-player.desktop"
    echo "  ✅ desktop entry → $APPS_DIR/vsr-player.desktop"
    if [ -f "$SRC/data/vsr-player.svg" ]; then
        cp "$SRC/data/vsr-player.svg" "$ICON_BASE/scalable/apps/vsr-player.svg"
    fi
    if [ -f "$SRC/data/vsr-player.png" ]; then
        cp "$SRC/data/vsr-player.png" "$ICON_BASE/512x512/apps/vsr-player.png"
    fi
    echo "  ✅ icons → $ICON_BASE/{scalable,512x512}/apps/vsr-player.*"
    update-desktop-database "$APPS_DIR" 2>/dev/null || true
    gtk-update-icon-cache -q -t -f "$ICON_BASE" 2>/dev/null || true
    kbuildsycoca6 --noincremental 2>/dev/null \
        || kbuildsycoca5 --noincremental 2>/dev/null || true
else
    echo "  ⚠ $DESKTOP_IN missing (package predates data/) → skipping the desktop entry"
fi

# ── 5. VFX SDK（optional NVIDIA wheel download）──────────────────
# VFX is optional: refusal, missing curl/unzip, and download/extraction
# failures skip only this component and never fail the player installation.
# The user can install it later from the app. Inside the download subshell the
# old fail-fast semantics remain so the summary never reports a half-installed
# runtime as OK.
echo "--- [5/6] VFX SDK check ---"
vfx_fail() {   # VFX 不可用 → 明确报错并退出（手动方式一并给出）
    echo "  ❌ VFX SDK unavailable: $*" >&2
    echo "     manual: download nvidia-vfx $VFX_WHEEL_VERSION ($VFX_WHEEL_FILE) from" >&2
    echo "     https://pypi.nvidia.com/nvidia-vfx/, verify its SHA-256 is $VFX_WHEEL_SHA256," >&2
    echo "     extract nvvfx/libs/* → $LIB_DIR/ and nvidia_vfx.libs/* → $VFX_SIBLING/, then re-run this script." >&2
    echo "     (without nvidia_vfx.libs/ libVideoFXLocal.so fails to load → VSR silently passes through)" >&2
    exit 1
}

# Interactive license gate for the NVIDIA VFX download. The wheel bundles the
# NVIDIA terms; installing it creates a license relationship between the user
# and NVIDIA, not this project. Automated installs that want VFX must pass
# --accept-vfx-license; otherwise the optional runtime is skipped and can be
# installed later from the app.
vfx_license_gate() {
    local reply=""
    if [ "$ACCEPT_VFX_LICENSE" -eq 1 ]; then
        echo "    NVIDIA VFX license: accepted via --accept-vfx-license"
        return 0
    fi
    if [ ! -t 0 ]; then
        ui_say "    VFX 运行时已跳过（非交互安装未提供 --accept-vfx-license）；播放器仍可使用，但 VSR、FRUC 和 TrueHDR 无法启用，可稍后在应用内安装。" "    VFX runtime skipped (non-interactive install without --accept-vfx-license); the player still works, but VSR, FRUC and TrueHDR stay unavailable. Install it later from the app."
        return 1
    fi
    if [ "$UI_LANG" = zh ]; then
    cat <<EOF
  NVIDIA VFX SDK 是 NVIDIA 的专有软件，不随本项目分发，也不受本项目 GPLv2+ 许可约束。
  VSR、FRUC 和 TrueHDR 依赖它；没有它，播放器仍可使用，但核心功能无法启用。
  安装会从 NVIDIA 官方索引下载 nvidia-vfx ${VFX_WHEEL_VERSION} wheel（约 0.6 GB）：
    https://pypi.nvidia.com/nvidia-vfx/
  NVIDIA 的许可条款适用，本项目不会代你接受这些条款。
  适用条款（随 wheel 附带，具体版本以 wheel 内为准）：
    - NVIDIA Software License Agreement
    - Product-Specific Terms for NVIDIA AI Products
    - NVIDIA Open Model License Agreement
    - 第三方许可声明
  请在继续前阅读当前条款：
    https://www.nvidia.com/en-us/agreements/enterprise-software/nvidia-software-license-agreement/
    https://www.nvidia.com/en-us/agreements/enterprise-software/
  NVIDIA SLA 第 8.5 条限制复制和再分发；本项目的发布包不包含该 runtime。
  本项目不授予任何 NVIDIA 许可；如代表某一实体安装，请确认你有权代表该实体接受这些条款。
  输入 y 表示你确认已经阅读并同意 NVIDIA 的条款。
EOF
    else
    cat <<EOF
  NVIDIA VFX SDK is proprietary software. It is not distributed by this project
  and is not covered by this project's GPLv2+ license.
  VSR, FRUC and TrueHDR depend on it. The player still works without it, but
  those features stay unavailable.
  Installing it fetches the nvidia-vfx ${VFX_WHEEL_VERSION} wheel (~0.6 GB)
  from NVIDIA's official index:
    https://pypi.nvidia.com/nvidia-vfx/
  NVIDIA's license terms apply, and this project does not accept them for you.
  Applicable terms are bundled with the wheel (versions as shipped):
    - NVIDIA Software License Agreement
    - Product-Specific Terms for NVIDIA AI Products
    - NVIDIA Open Model License Agreement
    - third-party license notices
  Read the current terms before continuing:
    https://www.nvidia.com/en-us/agreements/enterprise-software/nvidia-software-license-agreement/
    https://www.nvidia.com/en-us/agreements/enterprise-software/
  NVIDIA's SLA section 8.5 restricts copying and redistribution; this project's
  release packages do not include the runtime.
  This project grants no NVIDIA license. If you install for an entity, confirm
  that you are authorized to accept these terms for it.
  Entering y confirms that you have read and agree to NVIDIA's terms.
EOF
    fi
    printf '%s' "$(ui_text '  下载并接受上述 NVIDIA 条款？[y/N] ' '  Download and accept the NVIDIA terms? [y/N] ')"
    if ! IFS= read -r reply; then
        echo ""
        return 1
    fi
    echo ""
    case "$reply" in
        y|Y|yes|YES) return 0 ;;
        *) return 1 ;;
    esac
}

VFX_READY=0
# --no-rtx / --no-vfx：库里**不能留着**上一次带 VFX 安装的残留（实测 ~950 MB）。
# 否则"无 RTX 安装"名不副实，而且下面这段检查会照样报"VFX SDK 已就位"——
# 用户看到 ✅ 就以为 AI 还在（2026-11-28 实测：本机装完仍是 963 MB + `[VFX:✅]`）。
if [ "$NO_VFX" -eq 1 ]; then
    removed=0
    for f in "$LIB_DIR"/libNVCVImage* "$LIB_DIR"/libVideoFX* "$LIB_DIR"/libnvVFX* \
             "$LIB_DIR"/libnvidia-ngx-* "$LIB_DIR"/libnpp* "$LIB_DIR"/libcudnn* \
             "$LIB_DIR"/libcudart* "$LIB_DIR"/libnvrtc* "$LIB_DIR"/libnvinfer* \
             "$LIB_DIR"/libnvonnxparser* "$LIB_DIR"/libcublas* "$LIB_DIR"/libcufft* \
             "$LIB_DIR"/libnvngxruntime* ; do
        [ -e "$f" ] || continue
        rm -f "$f" && removed=$((removed + 1))
    done
    rm -f "$VFX_VERSION_FILE"
    if [ -d "$VFX_SIBLING" ]; then
        rm -rf "$VFX_SIBLING"
        echo "  - removed the leftover VFX sibling directory ($VFX_SIBLING)"
    fi
    [ "$removed" -gt 0 ] && ui_say "  - 移除遗留的 VFX 运行时（$removed 个文件，--no-vfx/--no-rtx）" "  - Removed leftover VFX runtime ($removed files; --no-vfx/--no-rtx)"
fi
if [ -f "$LIB_DIR/libNVCVImage.so" ]; then
    if ls "$VFX_SIBLING"/libcudart-*.so.* >/dev/null 2>&1; then
        VFX_READY=1
        echo "  ✅ VFX SDK in place ($LIB_DIR/ + $VFX_SIBLING/)"
    else
        # 老安装/手动放置：库在但 sibling 缺 → libVideoFXLocal.so 加载失败（VSR 静默直通）
        echo "  ⚠ VFX SDK present in $LIB_DIR/ but $VFX_SIBLING/libcudart-*.so.* is missing"
        echo "    (wheel >= 0.2.0.0 keeps cudart in that sibling directory; the VFX libs' RPATH points at it)"
        echo "    → re-download the wheel to fill it in (~0.44 GB)"
    fi
fi
if [ "$VFX_READY" -eq 0 ]; then
    if [ "$NO_VFX" -eq 1 ]; then
        echo "  ℹ VFX SDK skipped (--no-vfx/--no-rtx): NVIDIA AI features are unavailable."
    elif ! command -v curl >/dev/null || ! command -v unzip >/dev/null; then
        ui_say "  ⚠ VFX 运行时已跳过：未找到 curl/unzip；播放器仍可使用，但 VSR、FRUC 和 TrueHDR 无法启用，可稍后在应用内安装。" "  ⚠ VFX runtime skipped: curl/unzip not available; the player still works, but VSR, FRUC and TrueHDR stay unavailable. Install it later from the app."
    elif ! vfx_license_gate; then
        ui_say "  ℹ NVIDIA VFX 运行时已跳过；播放器仍可使用，但 VSR、FRUC 和 TrueHDR 无法启用，之后可在应用内安装。" "  ℹ NVIDIA VFX runtime skipped; the player still works, but VSR, FRUC and TrueHDR stay unavailable. Install it later from the app."
    else
        # The download code below keeps its own `exit 1` failure semantics in a
        # subshell, so an optional VFX failure never aborts the player install.
        set +e
        (
        set -e
        echo "    downloading from NVIDIA's index (~0.6 GB, this takes a while; Ctrl-C cancels)..."
        TMPVFX="$(mktemp -d)"
        # The wheel is pinned (VFX_WHEEL_FILE/SHA256 above). NVIDIA's index is a
        # PEP 503 simple index (relative links with #sha256 fragments); pypi.org
        # only has a placeholder sdist, but keep a same-version fallback in case
        # that changes. Never fall back to another version.
        VFX_INDEX="https://pypi.nvidia.com/nvidia-vfx/"
        VFX_INDEX_HTML="$(curl -fsSL "$VFX_INDEX" 2>/dev/null || true)"
        WHEEL_URL=""
        case "$VFX_INDEX_HTML" in
            *"$VFX_WHEEL_FILE"*) WHEEL_URL="${VFX_INDEX}${VFX_WHEEL_FILE}" ;;
        esac
        if [ -z "$WHEEL_URL" ]; then
            WHEEL_URL="$(curl -fsSL "https://pypi.org/pypi/nvidia-vfx/${VFX_WHEEL_VERSION}/json" 2>/dev/null \
                | grep -oE '"url": *"[^"]*"' \
                | sed -E 's/"url": *"([^"]*)"/\1/' \
                | grep -F "$VFX_WHEEL_FILE" | head -1 || true)"
        fi
        if [ -z "$WHEEL_URL" ]; then
            rm -rf "$TMPVFX"
            vfx_fail "pinned VFX wheel not found (expected $VFX_WHEEL_FILE)"
        fi
        echo "    source: $WHEEL_URL (VFX wheel $VFX_WHEEL_VERSION)"
        if curl -fL "$WHEEL_URL" -o "$TMPVFX/nvidia_vfx.whl"; then
            # Verify the pinned artifact before extracting anything.
            if command -v sha256sum >/dev/null 2>&1; then
                VFX_GOT_SHA="$(sha256sum "$TMPVFX/nvidia_vfx.whl" | awk '{print $1}')"
            elif command -v shasum >/dev/null 2>&1; then
                VFX_GOT_SHA="$(shasum -a 256 "$TMPVFX/nvidia_vfx.whl" | awk '{print $1}')"
            else
                rm -rf "$TMPVFX"
                vfx_fail "sha256sum/shasum not found: cannot verify the pinned VFX wheel"
            fi
            if [ "$VFX_GOT_SHA" != "$VFX_WHEEL_SHA256" ]; then
                rm -rf "$TMPVFX"
                vfx_fail "VFX wheel checksum mismatch (expected $VFX_WHEEL_SHA256, got ${VFX_GOT_SHA:-none})"
            fi
            echo "    verified pinned VFX wheel SHA-256"
            unzip -o -q "$TMPVFX/nvidia_vfx.whl" "nvvfx/libs/*" -d "$TMPVFX"
            # copy_into (temp + rename): these are mapped by a running player.
            copy_into "$LIB_DIR" "$TMPVFX"/nvvfx/libs/*.so* || true
            # libcudart-<hash>.so.* lives in nvidia_vfx.libs/, a sibling of nvvfx/ in the
            # wheel, not under nvvfx/libs/. The VFX libs carry RPATH
            # $ORIGIN/../../nvidia_vfx.libs, so from $LIB_DIR the only path that resolves is
            # <parent of LIB_DIR's parent>/nvidia_vfx.libs. Copying it next to the other VFX
            # libs does not work; without it libVideoFXLocal.so fails to load and VSR
            # silently passes through.
            # VFX_SIBLING 在脚本顶部（LIB_DIR 旁）定义——单一事实源
            # unzip exits 11 when a pattern matches nothing, and `set -e` would abort the whole
            # install on wheels that predate nvidia_vfx.libs/, so check the archive first.
            WHEEL_MEMBERS="$(unzip -Z1 "$TMPVFX/nvidia_vfx.whl" 2>/dev/null || true)"
            case "$WHEEL_MEMBERS" in
                *nvidia_vfx.libs/*)
                    unzip -o -q "$TMPVFX/nvidia_vfx.whl" "nvidia_vfx.libs/*" -d "$TMPVFX"
                    mkdir -p "$VFX_SIBLING"
                    copy_into "$VFX_SIBLING" "$TMPVFX"/nvidia_vfx.libs/*.so* || true
                    ;;
                *nvvfx/libs/*) ;;   # 旧版 wheel（<0.2.0.0）：本来就没有 nvidia_vfx.libs/，跳过
                *) ui_say "  ⚠ wheel 目录清单读取异常，nvidia_vfx.libs 提取已跳过（若库不齐 VSR 将静默直通）" "  ⚠ could not read the wheel directory list; nvidia_vfx.libs extraction skipped (VSR can silently pass through if libraries are missing)" >&2 ;;
            esac
            # vsr_proc.c dlopen 无版本名（libnppc.so/libcudnn.so/...），wheel 只有
            # 带版本名（.so.12/.so.9/.so.1.8.2）——缺软链则 NEEDED 链断 → VFX 全灭
            # libnvidia-ngx-truehdr：VFX SDK 1.3（wheel 0.2.0.0）新增 TrueHDR effect，
            # wheel 只给带版本名（.so.1.2.3），播放器按无版本名 dlopen，约定同 ngx-vsr。
            # 旧 wheel 无此文件时下面的 [ -e "$s" ] 守卫直接跳过（无害）。
            for target in libnppc libnppial libnppicc libnppidei libnppig \
                          libnppif libnppim libnppist libnppitc libcudnn \
                          libnvidia-ngx-vsr libnvidia-ngx-truehdr; do
                src=""
                for s in "$LIB_DIR/${target}.so."*; do [ -e "$s" ] && src="$s" && break; done
                [ -n "$src" ] && ln -sf "$(basename "$src")" "$LIB_DIR/$target.so"
            done
            # Keep NVIDIA's notices with the downloaded runtime: the release
            # tarball ships the same files under licenses/; the temporary wheel
            # is removed below.
            unzip -o -q "$TMPVFX/nvidia_vfx.whl" '*.dist-info/licenses/packaging/*' -d "$TMPVFX" 2>/dev/null || true
            mkdir -p "$LIC_DIR"
            lic_found=0
            while IFS= read -r lic_file; do
                [ -n "$lic_file" ] || continue
                cp -f "$lic_file" "$LIC_DIR/"
                lic_found=$((lic_found + 1))
            done < <(find "$TMPVFX" -path '*.dist-info/licenses/packaging/*' -type f 2>/dev/null || true)
            if [ "$lic_found" -gt 0 ]; then
                echo "    NVIDIA license texts → $LIC_DIR/ ($lic_found files)"
            else
                echo "    ⚠ NVIDIA license files were not found in the wheel" >&2
            fi
            COUNT="$(ls "$LIB_DIR"/*.so 2>/dev/null | wc -l)"
            rm -rf "$TMPVFX"
            if [ "$COUNT" -ge 10 ]; then
                printf '%s\n' "$VFX_WHEEL_VERSION" > "$VFX_VERSION_FILE"
                echo "  ✅ VFX SDK downloaded and extracted ($COUNT libraries) → $LIB_DIR/"
            else
                vfx_fail "incomplete wheel extraction (only $COUNT libraries)"
            fi
        else
            rm -rf "$TMPVFX"
            vfx_fail "download failed (network/proxy): wheel not fetched or interrupted"
        fi
        )
        vfx_dl_rc=$?
        set -e
        if [ "$vfx_dl_rc" -eq 0 ]; then
            VFX_READY=1
        else
            ui_say "  ℹ NVIDIA VFX 运行时未安装；播放器仍可使用，但 VSR、FRUC 和 TrueHDR 无法启用，可稍后在应用内安装。" "  ℹ NVIDIA VFX runtime was not installed; the player still works, but VSR, FRUC and TrueHDR stay unavailable. You can install it later from the app."
        fi
    fi
fi

# ── 5. 验证 + 摘要 ──────────────────────────────────────────────────
echo "--- [6/6] verify ---"
# 依赖可解析性：standard 包不捆 FFmpeg/CUDA/Qt，靠系统提供 —— 若系统 soname 与
# 构建机不一致，这里必须**明确失败**（否则表现为"双击没反应"，用户无从判断）。
# 与 VFX 的策略一致：要么装成，要么明确报错。
declare -A MISSING_WHO=()
add_missing() {  # add_missing <soname> <who...>（去重，供 dep-hints.sh 汇总）
    local son="$1" who; shift
    for who in "$@"; do
        [ -n "$who" ] || continue
        case " ${MISSING_WHO[$son]:-} " in
            *" $who "*) ;;
            *) MISSING_WHO[$son]="${MISSING_WHO[$son]:-}${MISSING_WHO[$son]:+ }$who" ;;
        esac
    done
}

ldd_check() {  # ldd_check <二进制> <显示名>
    local bin="$1" name="$2" missing soname who
    [ -x "$bin" ] || return 0
    # LC_ALL=C: the loader's "=> not found" marker is translated otherwise.
    missing="$(LC_ALL=C ldd "$bin" 2>/dev/null \
               | sed -n 's/^[[:space:]]*\([^[:space:]]*\) => not found.*/\1/p' || true)"
    [ -n "$missing" ] || return 0
    echo "  ❌ $name has missing dependencies (it would not start):" >&2
    while read -r soname; do
        [ -n "$soname" ] || continue
        who=""
        # deps.manifest is generated at package time; it turns "a library is
        # missing" into "this library is missing and X needs it".
        [ -f "$LIB_DIR/deps.manifest" ] && \
            who="$(awk -v s="$soname" '$1==s{printf "%s ", $2}' "$LIB_DIR/deps.manifest" \
                   | sed 's/[[:space:]]*$//')"
        add_missing "$soname" "$name" ${who//,/ }
        if [ -n "$who" ]; then
            echo "     $soname (needed by $who)" >&2
        else
            echo "     $soname" >&2
        fi
    done <<< "$missing"
    echo "     the standard package does not bundle system libraries: the target must provide the same SONAME" >&2
    echo "     (full manifest: $LIB_DIR/deps.manifest). Fix: 1) install the matching system library;" >&2
    echo "     2) use the full variant (./scripts/build_release.sh --variant=full bundles the fragile ones);" >&2
    echo "     3) build from source (./scripts/build-from-source.sh, always matches the system)." >&2
    return 1
}
manifest_check() {  # 依赖清单逐项校验（standard 契约："不符合就不能用"）
    local mf="$LIB_DIR/deps.manifest" soname needed_by buildpath n=0 missing="" cache
    [ -f "$mf" ] || return 0
    cache="$(ldconfig -p 2>/dev/null || true)"
    while read -r soname needed_by buildpath; do
        case "$soname" in ''|\#*) continue;; esac
        [ -e "$LIB_DIR/$soname" ] && continue          # bundled by the package
        if [ "$NO_RTX" -eq 1 ]; then
            case "$soname" in libcuda.so.*|libnvrtc.so.*) continue ;; esac
        fi
        if printf '%s\n' "$cache" \
           | awk -v s="$soname" '$1==s{found=1} END{exit !found}'; then
            continue
        fi
        # Fallback for names ldconfig does not index (e.g. unversioned -dev links)
        if [ -e "/usr/lib/$soname" ] || [ -e "/usr/lib64/$soname" ] \
           || [ -e "/opt/cuda/lib64/$soname" ]; then
            continue
        fi
        missing+="     $soname (needed by $needed_by; build host: $buildpath)"$'\n'
        add_missing "$soname" ${needed_by//,/ }
        n=$((n+1))
    done < "$mf"
    if [ "$n" -gt 0 ]; then
        echo "  ❌ dependency manifest check failed: $n entries do not resolve on this machine" >&2
        printf '%s' "$missing" >&2
        echo "     the standard package leaves system dependencies to the system; the same SONAME must be present." >&2
        echo "     Fix: 1) install the matching system library; 2) use the full variant; 3) build from source." >&2
        return 1
    fi
    echo "  ✅ dependency manifest satisfied ($(grep -vc '^#' "$mf") entries)"
    return 0
}
LDD_OK=1
run_checks() {
LDD_OK=1
ldd_check "$BIN_DIR/vsr-player" "vsr-player" || LDD_OK=0
ldd_check "$BIN_DIR/mpv-vsr" "mpv-vsr" || LDD_OK=0
# The manifest is the package-side contract ("these system libraries are
# required"); only check it when ldd is clean, otherwise ldd already named the
# culprit with its owner.
[ "$LDD_OK" -eq 1 ] && { manifest_check || LDD_OK=0; }
# libmpv 必须解析到**本包**：系统若装了 mpv（/usr/lib/libmpv.so.2），捆绑库缺失时
# 加载器会静默回落到它——程序照样能启动，但跑的是没有 vf_vsr/vf_vfg/vf_rot 和
# libmpv vo 互操作的原版 mpv（现象："能开但超分/插帧全没了"，且没有任何报错）。
# 实测：把 $LIB_DIR/libmpv.so.2 挪走，ldd 解析到 /usr/lib/libmpv.so.2、不报缺失。
# ⚠ `|| true`：awk 的 `exit` 会给 ldd 一个 SIGPIPE，pipefail 下整条管道返回
# 141 → set -e 静默中止安装（远端实测：[6/6] 之后一行都不打、exit=1）。
MPV_SO="$(ldd "$BIN_DIR/vsr-player" 2>/dev/null | awk '$1=="libmpv.so.2"{print $3; exit}' || true)"
case "$MPV_SO" in
    */lib/vsr-player/*)
        echo "  ✅ libmpv comes from this package ($MPV_SO)" ;;
    "")
        echo "  ❌ libmpv.so.2 does not resolve (missing from this package's lib/vsr-player/)" >&2
        LDD_OK=0 ;;
    *)
        echo "  ❌ libmpv.so.2 resolves to $MPV_SO — not this package!" >&2
        echo "     the system mpv's libmpv shadows the bundled one: the app starts but VSR/FRUC/the custom vo are gone." >&2
        echo "     check that $LIB_DIR/libmpv.so.2 exists and its RPATH is intact (\$ORIGIN-relative)." >&2
        LDD_OK=0 ;;
esac
}
run_checks

# ── soname 兼容兜底：系统 ffmpeg/CUDA 大版本升了、旧 soname 不在了 ──────────
# 做法 = 在 $LIB_DIR（RPATH 首位）建 compat 软链（libavcodec.so.63 → 系统 .so.64），
# 然后**用 ldd -r 验证无 undefined symbol**才保留：ffmpeg 跨 major 不保证 ABI，
# 能加载就接受、缺符号就回滚并明确失败——绝不"启动成功但功能悄悄坏掉"。
COMPAT_SH="$SRC/soname-compat.sh"
[ -f "$COMPAT_SH" ] || COMPAT_SH="$SRC/scripts/soname-compat.sh"
if [ "$LDD_OK" -eq 0 ] && [ -f "$COMPAT_SH" ]; then
    echo "  → missing soname, trying compatibility symlinks ($(basename "$COMPAT_SH"))…"
    if VSR_LIB_DIR="$LIB_DIR" bash "$COMPAT_SH" \
            "$BIN_DIR/vsr-player" "$BIN_DIR/mpv-vsr"; then
        echo "  → re-checking"; run_checks
    fi
fi
# 还缺依赖：给出按发行版解析过的安装指引（只打印，绝不自动安装）。
# 放在 soname-compat 尝试之后——兼容软链修好了就不该再提装包。
if [ "$LDD_OK" -eq 0 ] && [ "${#MISSING_WHO[@]}" -gt 0 ]; then
    HINTS="$SRC/dep-hints.sh"
    [ -f "$HINTS" ] || HINTS="$SRC/scripts/dep-hints.sh"
    if [ -f "$HINTS" ]; then
        echo "  → dependency guidance:"
        for s in "${!MISSING_WHO[@]}"; do
            printf '%s %s\n' "$s" "${MISSING_WHO[$s]}"
        done | sort | bash "$HINTS" || true
    fi
fi

# 跨 major 的可见性：standard 不捆 FFmpeg —— 拿构建期记录的主版本对照目标机
# 实际装的 libavcodec，不一致必须说出来（能加载 ≠ 行为对：ABI 结构体变化不会
# 体现为 undefined symbol）。
FF_EXP_FILE="$LIB_DIR/VSR-FFMPEG-MAJOR"
if [ -f "$FF_EXP_FILE" ]; then
    FF_WANT="$(tr -d '[:space:]' < "$FF_EXP_FILE")"
    FF_SO="$(ldd "$BIN_DIR/vsr-player" 2>/dev/null | awk '$1 ~ /^libavcodec\.so\./ {print $3; exit}' || true)"
    FF_HAVE=""
    [ -n "$FF_SO" ] && FF_HAVE="$(readelf -d "$FF_SO" 2>/dev/null \
        | sed -n 's/.*(SONAME).*\[libavcodec\.so\.\([0-9]*\)\].*/\1/p')"
    if [ -n "$FF_HAVE" ] && [ -n "$FF_WANT" ] && [ "$FF_HAVE" != "$FF_WANT" ]; then
        echo "  ⚠ FFmpeg major mismatch: runtime libavcodec.so.$FF_HAVE, package built against $FF_WANT" >&2
        echo "     standard does not bundle FFmpeg; there is no ABI promise across majors — matching symbols are not enough." >&2
        echo "     for certainty use the full variant (ships a matching FFmpeg)." >&2
    elif [ -n "$FF_HAVE" ]; then
        echo "  ✅ FFmpeg major matches (libavcodec.so.$FF_HAVE)"
    fi
fi
[ "$LDD_OK" -eq 1 ] && echo "  ✅ dependency self-check passed"
[ "$LDD_OK" -eq 1 ] || exit 1
[ -f "$LIB_DIR/libnvinfer.so.11" ] && RIFE_TRT="✅" || RIFE_TRT="❌"
# 摘要里的 TRT 字段：无 TRT 库 = VFG-only 包（HAS_TRT 在上方 [3/6] 由同一信号推断），
# 显示后端名而不是看起来像故障的 "TRT:❌"。
if [ "$HAS_TRT" -eq 1 ]; then
    TRT_TAG="TRT:$RIFE_TRT"
else
    TRT_TAG="FRUC:VFG"
fi
{ [ -f "$LIB_DIR/libNVCVImage.so" ] && ls "$VFX_SIBLING"/libcudart-*.so.* >/dev/null 2>&1; } \
    && VFX_ST="✅" || VFX_ST="❌"
# VFX version: the marker is written when this installer extracts the pinned
# wheel. Older/manual installs may have no marker (or a different one).
VFX_INSTALLED_VER="$(head -n 1 "$VFX_VERSION_FILE" 2>/dev/null || true)"
if [ "$VFX_ST" = "❌" ]; then
    VFX_VER="not installed (VSR/FRUC/TrueHDR unavailable; install it from the app)"
elif [ -f "$LIB_DIR/libnvVFXVideoFrameGeneration.so" ]; then
    if [ "$VFX_INSTALLED_VER" = "$VFX_WHEEL_VERSION" ]; then
        VFX_VER="$VFX_SDK_VERSION (wheel $VFX_INSTALLED_VER)"
    elif [ -n "$VFX_INSTALLED_VER" ]; then
        VFX_VER="1.3+ (wheel $VFX_INSTALLED_VER)"
    else
        VFX_VER="1.3+ (wheel version not recorded)"
    fi
else
    VFX_VER="≤1.2"
fi
echo ""
echo "=== Done ==="
echo "  GUI:  $BIN_DIR/vsr-player        [VFX:$VFX_ST $TRT_TAG]"
echo "  VFX:  $VFX_VER"
[ -x "$BIN_DIR/mpv-vsr" ] && echo "  CLI:  $BIN_DIR/mpv-vsr"
if [ "$VFX_ST" = "✅" ]; then
    LIBS_DESC="bundled deps + VFX"
else
    LIBS_DESC="bundled deps (VFX runtime not installed)"
fi
# 描述按目录事实写：engine 文件在就打出来（与上面的后端标签解耦）。
if [ -f "$LIB_DIR/rife_full_fp16.engine" ]; then
    LIBS_DESC="$LIBS_DESC + RIFE engine"
fi
echo "  libs: $LIB_DIR/ ($LIBS_DESC)"
[ "$NO_RTX" -eq 1 ] && echo "  test install (--no-rtx): AI (VSR/FRUC/TrueHDR) unavailable, everything passes through"
echo "  entry: app menu / launcher → VSR Player"
echo "run: vsr-player <video or directory>"
echo "(if PATH lacks $BIN_DIR: export PATH=\"\$PATH:$BIN_DIR\")"
