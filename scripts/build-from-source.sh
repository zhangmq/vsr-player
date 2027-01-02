#!/usr/bin/env bash
# build-from-source.sh — 一条命令完成"源码构建 + 本地安装"（滚动发行版用户路径）。
#
# 定位：不下载预编译包、直接在自己机器上构建——产出的二进制天然匹配本机
# 系统库（Qt/FFmpeg/媒体栈），因此系统升级后只需重跑本脚本即可恢复。
# 预编译包用户请用 GitHub Releases 的 standalone tarball 或 AppImage。
#
# 用法:
#   ./scripts/build-from-source.sh              # 自检 → 构建 → 安装 → 记录快照
#   ./scripts/build-from-source.sh --no-install # 只构建，不安装
#   ./scripts/build-from-source.sh --no-vfx     # 安装时跳过 VFX 自动下载（已在别处备好）
#   ./scripts/build-from-source.sh --accept-vfx-license
#                                             # 无交互接受 NVIDIA VFX 许可并允许自动下载
#   ./scripts/build-from-source.sh --jobs 8     # 指定并行度
#   ./scripts/build-from-source.sh --fruc-backend=rife   # 插帧后端改用 RIFE（默认 vfg）
#   ./scripts/build-from-source.sh --no-rtx   # 无 NVIDIA GPU：libmpv 不编 VFX/CUDA
#                                             # 滤镜（产物到 build/mpv-nortx，安装
#                                             # 时用 --no-rtx；AI 恒直通）
#
# 插帧后端（--fruc-backend=vfg|rife，默认 vfg）：
#   vfg ：NVIDIA VFX SDK 1.3.1 VideoFrameGeneration（AI 插帧）——不需要 TensorRT。
#   rife：RIFE + TensorRT 引擎——需要系统 TensorRT（trtexec）构建引擎。
#
# 前置：meson、ninja、gcc/clang、Qt6 开发包 + 私有头（≥6.11，实测 6.11.2；
#       Fedora 的私有头在 qt6-qtbase-private-devel）、FFmpeg ≥ 6.1、
#       Vulkan ≥ 1.4.309、Wayland ≥ 1.23、glslc、xxd、
#       CUDA Toolkit（自动探测 CUDA_HOME/CUDA_PATH、/opt/cuda、/usr/local/cuda）+
#       ffnvcodec ≥ 11.1.5.1（非 --no-rtx）、libplacebo ≥ 7.387.0（mpv v0.42.0 要求）；
#       VFX SDK 运行时见 docs/third-party-setup.md；VFX 是可选组件：install.sh 在
#       缺失时会先显示 NVIDIA 许可提示并询问是否下载固定版本 0.2.1.0（约 0.6 GB，
#       SHA-256 校验）；拒绝、跳过或失败都不影响播放器安装，之后可在应用内下载。
#       非交互安装显式用 --accept-vfx-license 才会自动下载。
#       TensorRT/trtexec 仅 rife 后端需要（构建 RIFE 引擎），vfg 不检查。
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
show_help() {
    if [ "$UI_LANG" = zh ]; then
        sed -n '2,/^set -euo pipefail$/p' "$0" | sed '$d'
        return
    fi
    cat <<'EOF'
build-from-source.sh — build and install from source in one command (rolling-release user path).

Unlike prebuilt packages, this builds against the host's Qt/FFmpeg/media
libraries, so a rebuild after a system upgrade restores compatibility.
Prebuilt-tarball users should use the GitHub Releases archives (standard / full).

Usage:
  ./scripts/build-from-source.sh              # check → build → install → record snapshot
  ./scripts/build-from-source.sh --no-install # build only
  ./scripts/build-from-source.sh --no-vfx     # skip VFX auto-download at install time
  ./scripts/build-from-source.sh --accept-vfx-license
                                              # accept NVIDIA VFX terms unattended
  ./scripts/build-from-source.sh --jobs 8     # set build parallelism
  ./scripts/build-from-source.sh --fruc-backend=rife   # use RIFE instead of VFG
  ./scripts/build-from-source.sh --no-rtx     # no NVIDIA GPU: libmpv without VFX/CUDA
                                              # (output in build/mpv-nortx; install with
                                              # --no-rtx; AI passes through)

Interpolation backend (--fruc-backend=vfg|rife; default vfg):
  vfg : NVIDIA VFX SDK 1.3.1 VideoFrameGeneration (AI interpolation) — no TensorRT.
  rife: RIFE + TensorRT engine — needs system TensorRT (trtexec) to build the engine.

Prerequisites: meson, ninja, gcc/clang, Qt 6 dev + private headers (>= 6.11;
  Fedora: qt6-qtbase-private-devel), FFmpeg >= 6.1, Vulkan >= 1.4.309,
  Wayland >= 1.23, glslc, xxd, CUDA Toolkit (auto-detected via CUDA_HOME/CUDA_PATH,
  /opt/cuda, /usr/local/cuda) + ffnvcodec >= 11.1.5.1 (unless --no-rtx),
  libplacebo >= 7.387.0. VFX runtime: see docs/third-party-setup-en.md. VFX is
  optional: if missing, install.sh shows NVIDIA's license notice and asks before
  downloading the pinned nvidia-vfx 0.2.1.0 wheel (~0.6 GB, SHA-256 verified).
  Refusing, skipping, or a failed download does not fail the player install; the
  runtime can be installed later from the app. Non-interactive installs download
  it only with --accept-vfx-license. TensorRT/trtexec is needed only
  for the rife backend (engine build); vfg does not check for it.
  UI language: VSR_LANG=zh|en (default: system locale).
EOF
}

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

JOBS="$(nproc 2>/dev/null || echo 4)"
DO_INSTALL=1
# 插帧后端（默认 vfg）：传给 mpv 侧（build_mpv.sh 经环境变量）与客户端 meson。
FRUC_BACKEND=vfg
NO_RTX=0
INSTALL_ARGS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --no-install) DO_INSTALL=0 ;;
        --no-vfx) INSTALL_ARGS+=(--no-vfx) ;;
        --accept-vfx-license) INSTALL_ARGS+=(--accept-vfx-license) ;;
        --no-rtx) NO_RTX=1; INSTALL_ARGS+=(--no-rtx) ;;
        --jobs)
            [ $# -ge 2 ] || { ui_say "--jobs 需要参数" "--jobs requires an argument" >&2; exit 2; }
            JOBS="$2"; shift ;;
        --jobs=*) JOBS="${1#--jobs=}" ;;
        --fruc-backend=vfg)  FRUC_BACKEND=vfg ;;
        --fruc-backend=rife) FRUC_BACKEND=rife ;;
        --fruc-backend)
                             [ $# -ge 2 ] || { ui_say "--fruc-backend 需要参数" "--fruc-backend requires an argument" >&2; exit 2; }
                             FRUC_BACKEND="$2"; shift
                             case "$FRUC_BACKEND" in
                                 vfg|rife) ;;
                                 *) ui_say "❌ 未知插帧后端: $FRUC_BACKEND（支持 vfg | rife）" "❌ Unknown interpolation backend: $FRUC_BACKEND (supported: vfg | rife)" >&2; exit 2 ;;
                             esac ;;
        --fruc-backend=*)   ui_say "❌ 未知插帧后端: ${1#--fruc-backend=}（支持 vfg | rife）" "❌ Unknown interpolation backend: ${1#--fruc-backend=} (supported: vfg | rife)" >&2; exit 2 ;;
        -h|--help) show_help; exit 0 ;;
        *) ui_say "❌ 未知参数: $1（-h 查看用法）" "❌ Unknown argument: $1 (see -h for usage)" >&2; exit 2 ;;
    esac
    shift
done

# --no-rtx：libmpv 不编 VFX/CUDA 滤镜，因此不需要 CUDA Toolkit；单独的构建树
# （build/mpv-nortx）避免把常规构建产物覆盖掉。rife 后端需要 TRT/CUDA，互斥。
if [ "$NO_RTX" -eq 1 ]; then
    if [ "$FRUC_BACKEND" = rife ]; then
        ui_say "❌ --no-rtx 不能和 --fruc-backend=rife 一起用（rife 需要 CUDA/TensorRT）" "❌ --no-rtx cannot be combined with --fruc-backend=rife (rife needs CUDA/TensorRT)" >&2
        exit 2
    fi
    export NO_RTX=1
    export MPV_BUILD_DIR="${MPV_BUILD_DIR:-$ROOT/build/mpv-nortx}"
    export VSR_MPV_BUILD="${MPV_BUILD_DIR}"
fi

step() { printf '\n\033[1m==> %s\033[0m\n' "$*"; }
fail() { printf '\n❌ %s\n' "$*" >&2; exit 1; }
elapsed() { echo "$(( $(date +%s) - START ))s"; }
START="$(date +%s)"

# TensorRT/trtexec 是否必需由 check-deps.sh 按 FRUC_BACKEND 判定（vfg 不检查、
# 不置 MISSING；rife 必需）——这里只负责把后端值传下去。
step "$(ui_text "[1/5] 依赖自检（fruc_backend=$FRUC_BACKEND）" "[1/5] Checking dependencies (fruc_backend=$FRUC_BACKEND)")"
if ! FRUC_BACKEND="$FRUC_BACKEND" bash scripts/check-deps.sh --prebuild; then
    fail "$(ui_text "依赖自检未通过。修掉上方 ❌ 后重跑；系统库升级导致的漂移会在 [5/5] 自动记录。" "Dependency check failed. Fix the ❌ above and re-run; the drift snapshot will be recorded in [5/5].")"
fi

_no_rtx_suffix=""
if [ "$NO_RTX" -eq 1 ]; then _no_rtx_suffix=", no-rtx"; fi
step "$(ui_text "[2/5] 构建 libmpv（mpv 0.42 基座 + src/mpv 覆盖层合并，fruc_backend=$FRUC_BACKEND$_no_rtx_suffix）" "[2/5] Building libmpv (mpv 0.42 base + src/mpv overlay, fruc_backend=$FRUC_BACKEND$_no_rtx_suffix)")"
if ! FRUC_BACKEND="$FRUC_BACKEND" bash scripts/build_mpv.sh; then
    fail "$(ui_text "libmpv 构建失败（build_mpv.sh 输出经 grep 过滤，失败信息可能被吞——可手动重跑看完整输出）" "libmpv build failed (build_mpv.sh output is filtered; re-run it manually for the complete log)")"
fi
MPV_TREE="${MPV_BUILD_DIR:-$ROOT/build/mpv}"
LIBMPV="$MPV_TREE/_build/libmpv.so.2"
[ -f "$LIBMPV" ] || LIBMPV="$MPV_TREE/_build/libmpv.so"
[ -f "$LIBMPV" ] || fail "$(ui_text "libmpv 未生成（$LIBMPV 不存在）" "libmpv was not produced ($LIBMPV does not exist)")"
echo "  ✅ $LIBMPV"

step "$(ui_text "[3/5] 构建客户端（Qt6，fruc_backend=$FRUC_BACKEND）" "[3/5] Building client (Qt6, fruc_backend=$FRUC_BACKEND)")"
# The client must link the libmpv tree this script built; --no-rtx uses
# build/mpv-nortx, not the default build/mpv.
if [ ! -f build/build.ninja ]; then
    ui_say "  meson 尚未配置——先 meson setup build -Dfruc_backend=$FRUC_BACKEND" "  meson is not configured — configuring with meson setup build -Dfruc_backend=$FRUC_BACKEND"
    meson setup build -Dfruc_backend="$FRUC_BACKEND" \
        -Dmpv-build-dir="$MPV_TREE/_build" \
        || fail "$(ui_text "meson setup 失败（缺 Qt6/FFmpeg 开发包？见上方自检）" "meson setup failed (missing Qt6/FFmpeg development packages? see the self-check above)")"
else
    # 已配置过：meson setup 不会重跑，后端切换必须显式同步——否则 --fruc-backend
    # 静默无效（用户以为换了后端，实际仍是首次配置的值）。
    ui_say "  已配置过——同步后端: -Dfruc_backend=$FRUC_BACKEND" "  already configured — syncing backend: -Dfruc_backend=$FRUC_BACKEND"
    if meson configure build -Dfruc_backend="$FRUC_BACKEND" \
        -Dmpv-build-dir="$MPV_TREE/_build" >/dev/null 2>&1; then
        ui_say "  ✅ 后端已同步（meson configure build）" "  ✅ backend synced (meson configure build)"
    else
        # fruc_backend 是后加的选项：对"配置时还没有它"的旧 build 树，meson
        # configure 可能报 Unknown option——--reconfigure 让 meson 重读
        # meson.options 后再设值（其余选项保持原值）。
        meson setup --reconfigure build -Dfruc_backend="$FRUC_BACKEND" \
            -Dmpv-build-dir="$MPV_TREE/_build" \
            || fail "$(ui_text "无法把 -Dfruc_backend=$FRUC_BACKEND 同步到已配置的 build/（见上方 meson 输出）" "could not sync -Dfruc_backend=$FRUC_BACKEND into the configured build/ (see the meson output above)")"
        ui_say "  ✅ 后端已同步（meson setup --reconfigure build）" "  ✅ backend synced (meson setup --reconfigure build)"
    fi
fi
ninja -C build -j "$JOBS" || fail "$(ui_text "客户端构建失败" "client build failed")"
[ -x build/src/client/vsr-player ] || fail "$(ui_text "客户端二进制未生成" "client binary was not generated")"
echo "  ✅ build/src/client/vsr-player"

step "$(ui_text "[4/5] 安装到 ~/.local" "[4/5] Installing to ~/.local")"
if [ "$DO_INSTALL" -eq 1 ]; then
    # ⚠ 必须带 --dev：本脚本装的是**当前源码树**的产物。不带的话 install.sh
    # 见到 build/client-dist/（上次 build_release.sh 留下的 dist 树）就会改用它，
    # 把旧版本/别的后端装回去——`--no-rtx` 下尤其致命（装回去的是带 VFX 的
    # libmpv，AI 其实还在跑，而界面/日志都说是"无 RTX 测试安装"）。
    bash scripts/install.sh --dev "${INSTALL_ARGS[@]}" || fail "$(ui_text "安装失败" "install failed")"
else
    ui_say "  （--no-install：跳过）" "  (--no-install: skipped)"
fi

step "$(ui_text "[5/5] 记录依赖快照（供 check-deps.sh 检测系统升级导致的漂移）" "[5/5] Recording dependency snapshot (for check-deps.sh to detect system-upgrade drift)")"
# 快照记录"构建时解析到的库文件（路径+mtime+size）"；日后系统升级替换了
# 其中任何一个，check-deps.sh 会提示重建——这正是源码路径相对预编译包的
# 优势：你能立刻用同一条命令修好。
# 后端值透传给 check-deps.sh（vfg 下缺 trtexec 不再是失败，故不再需要吞掉退出码）。
FRUC_BACKEND="$FRUC_BACKEND" bash scripts/check-deps.sh --record || true

if [ "$UI_LANG" = zh ]; then
    printf '\n\033[1m✅ 构建完成（%s）\033[0m\n' "$(elapsed)"
else
    printf '\n\033[1m✅ Build complete (%s)\033[0m\n' "$(elapsed)"
fi
ui_say "运行: vsr-player <视频或目录>" "Run: vsr-player <video or directory>"
ui_say "  （若 ~/.local/bin 不在 PATH: export PATH=\"\$PATH:\$HOME/.local/bin\"）" '  (if ~/.local/bin is not in PATH: export PATH="$PATH:$HOME/.local/bin")'
ui_say "系统升级后: ./scripts/build-from-source.sh   # 一条命令重建" "After a system upgrade: ./scripts/build-from-source.sh   # one-command rebuild"
