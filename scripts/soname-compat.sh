#!/usr/bin/env bash
# soname-compat.sh — 缺 soname 时的软链接兜底（**带验证**）。
#
# 场景：standard 包不捆 FFmpeg/CUDA/Qt，二进制的 NEEDED 记的是构建时的 soname
# （如 libavcodec.so.63）。系统 ffmpeg 大版本升级后那份 soname 不存在了 →
# 程序连启动都做不到。
#
# 做法：在 $LIB_DIR（已在 RPATH 里，优先于系统路径）建 compat 软链
#   libavcodec.so.63 -> /usr/lib/libavcodec.so.64
# 然后**用 ldd -r 验证**：只有"无 undefined symbol"才保留软链。
# 为什么必须验证：ffmpeg 跨 major 不保证 ABI，硬指过去可能缺符号——那种情况
# 加载器会直接报 undefined symbol，比"启动成功但功能悄悄坏掉"好得多。
#
# 用法：
#   soname-compat.sh <binary> [<binary>...]     # 修 + 验证
#   soname-compat.sh --dry-run <binary>...      # 只报告缺什么、候选是谁
#
# 退出码：0 = 全部可解析（含 compat 软链通过验证）；1 = 有无法解决的缺失。
set -u

LIB_DIR="${VSR_LIB_DIR:-$HOME/.local/lib/vsr-player}"
DRY=0
[ "${1:-}" = "--dry-run" ] && { DRY=1; shift; }

[ $# -ge 1 ] || { echo "usage: $0 [--dry-run] <binary>..." >&2; exit 2; }

# 检查/验证一律用"$LIB_DIR 在最前"的搜索路径：真实安装里它在二进制的 RPATH 里，
# 但这里不依赖 RPATH 是否存在（兼容/RPATH 被改过的情况也要能验证）。
ldd_env() {
    if [ -n "${LD_LIBRARY_PATH:-}" ]; then
        LD_LIBRARY_PATH="$LIB_DIR:$LD_LIBRARY_PATH" ldd "$@"
    else
        LD_LIBRARY_PATH="$LIB_DIR" ldd "$@"
    fi
}
missing_of() {  # 列出 <binary> 缺失的 NEEDED（basename 形式）
    ldd_env "$1" 2>/dev/null | awk '/not found/ {print $1}' | sort -u
}

# 在系统里找同库的其它 major（ldconfig -p 覆盖 /usr/lib、/opt/cuda 等 ld.so.conf 路径；
# 另外扫 LD_LIBRARY_PATH，覆盖 CUDA/自建库那种不在缓存里的安装）
candidate_for() {  # candidate_for <soname> -> 打印候选绝对路径
    local so="$1" base p d f
    base="${so%.so*}"      # libavcodec.so.63 -> libavcodec；libbar.so -> libbar
                           # （不带版本名的情况也要能推出 base——否则找候选直接失败）
    # 1) 同名 soname 已在缓存里（只是没在默认路径上）→ 直接用它
    p="$(ldconfig -p 2>/dev/null | awk -v n="$so" '$1==n {print $NF; exit}')"
    [ -n "$p" ] && [ -e "$p" ] && { printf '%s\n' "$p"; return 0; }
    # 2) 同 base 的**其它 major**（ABI 赌注，由 ldd -r 验证；取 major 最大者）
    {
        ldconfig -p 2>/dev/null \
            | awk -v b="$base" '$1 ~ ("^" b "\\.so\\.[0-9]+$") { print $1 "\t" $NF }'
        local IFS=:
        for d in ${LD_LIBRARY_PATH:-}; do
            [ -d "$d" ] || continue
            for f in "$d/$base".so.[0-9]*; do
                [ -f "$f" ] || continue
                printf '%s\t%s\n' "$(basename "$f")" "$f"
            done
        done
    } | awk -F'\t' '{ n=split($1,a,"."); print a[n] "\t" $2 }' \
      | sort -n | tail -1 | cut -f2-
}

# FFmpeg's libraries carry per-major symbol-version namespaces (libavutil.so.61
# defines LIBAVUTIL_61). A different major fails at version resolution
# ("version `LIBAVUTIL_61' not found"), which no package install can bridge --
# measured 2026-11-29 against Debian 13 (FFmpeg 7.1.5, .so.59/.61). Only a
# same-soname relocation (e.g. FFmpeg installed under /opt) may be substituted.
ffmpeg_family() {
    case "$1" in
        libavcodec.so.*|libavformat.so.*|libavutil.so.*|libavfilter.so.*|libavdevice.so.*|libswscale.so.*|libswresample.so.*) return 0 ;;
    esac
    return 1
}
ffmpeg_sibling() {  # first installed soname of the same library, whatever major
    local base="${1%%.so.*}"
    ldconfig -p 2>/dev/null | awk -v b="$base" '$1 ~ ("^" b "\\.so\\.[0-9]+$") { print $1; exit }'
}

RC=0
CREATED=()
for bin in "$@"; do
    [ -x "$bin" ] || continue
    MISSING="$(missing_of "$bin")"
    [ -z "$MISSING" ] && continue

    echo "  missing sonames: $(printf '%s ' $MISSING)"
    for so in $MISSING; do
        # 黑名单：这些库跨 major 是**静默**不兼容（没有符号版本可验证，ldd -r 也查不出来），
        # 自动软链过去等于制造"能启动但行为错"的故障 → 直接拒绝，让用户装对应版本或用 full。
        case "$so" in
            libplacebo.so.*)
                echo "    ❌ $so: libplacebo's soname IS the API version; there is no ABI promise across it, and it fails silently" >&2
                echo "       no compatibility symlink; install the matching libplacebo, or use the full tarball." >&2
                RC=1; continue ;;
            libnvrtc.so.*|libcudart.so.*)
                echo "    ❌ $so: the CUDA runtime differs a lot across majors and its symbol versions are tied to the soname" >&2
                echo "       no compatibility symlink; install the matching CUDA runtime, or use the full tarball." >&2
                RC=1; continue ;;
        esac
        if ffmpeg_family "$so" \
           && ! ldconfig -p 2>/dev/null | awk -v n="$so" '$1 == n { found = 1; exit } END { exit !found }'; then
            ALT="$(ffmpeg_sibling "$so")"
            echo "    ❌ $so: FFmpeg majors have separate symbol-version namespaces" >&2
            if [ -n "$ALT" ]; then
                echo "       this system provides $ALT (a different major); the loader would fail with" >&2
                echo "       \"version 'LIB..._NN' not found\", and a package install cannot bridge that." >&2
            else
                echo "       this system has no FFmpeg runtime of that generation." >&2
            fi
            echo "       use the full tarball (ships a matching FFmpeg) or build from source." >&2
            RC=1; continue
        fi
        CAND="$(candidate_for "$so")"
        if [ -z "$CAND" ] || [ ! -e "$CAND" ]; then
            echo "    ❌ $so: no version of this library on the system — cannot substitute" >&2
            RC=1; continue
        fi
        echo "    → $so: using the system's $CAND as a compatibility substitute"
        if [ "$DRY" -eq 1 ]; then
            CREATED+=("$LIB_DIR/$so|$CAND")
            continue
        fi
        mkdir -p "$LIB_DIR"
        ln -sfn "$CAND" "$LIB_DIR/$so"
        CREATED+=("$LIB_DIR/$so|$CAND")
    done
done

[ "$DRY" -eq 1 ] && exit "$RC"
[ ${#CREATED[@]} -eq 0 ] && exit "$RC"

# ── 验证：软链之后不能有 undefined symbol ────────────────────────────
BAD=0
for bin in "$@"; do
    [ -x "$bin" ] || continue
    UNDEF="$(ldd_env -r "$bin" 2>&1 | grep -i 'undefined symbol' | head -5 || true)"
    if [ -n "$UNDEF" ]; then
        echo "  ❌ $bin still has undefined symbols after the compatibility symlinks (ABI mismatch):" >&2
        printf '%s\n' "$UNDEF" | sed 's/^/       /' >&2
        BAD=1
    fi
    STILL="$(missing_of "$bin")"
    if [ -n "$STILL" ]; then
        echo "  ❌ $bin still has unresolved NEEDED entries: $STILL" >&2
        BAD=1
    fi
done

if [ "$BAD" -eq 1 ]; then
    # 回滚：不留半生效的兼容软链（否则下次报错更难查）
    for e in "${CREATED[@]}"; do rm -f "${e%%|*}"; done
    echo "  → removed the compatibility symlinks created just now" >&2
    exit 1
fi

for e in "${CREATED[@]}"; do
    echo "  ✅ compatibility symlink: ${e%%|*} -> ${e##*|}"
done
echo "  ⚠ this is a CROSS-ABI substitution, not an official match: it loads and the"
echo "    symbols resolve, but a calling-convention change would still break it at"
echo "    runtime. For certainty use the full tarball (ships matching libraries)."
exit 0
