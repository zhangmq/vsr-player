#!/bin/bash
# install.sh 回归用例（隔离 HOME，绝不碰真实安装）
#
# 覆盖的失败模式（都真实发生过或差点发生）：
#   - 缺 HOME：路径会退化成 /.local，`rm -rf $VFX_SIBLING` 会指向 /nvidia_vfx.libs
#   - 升级残留：旧 dev 安装留下的 libmpv.so.2.6.0 / .so.2.5.0（SONAME 是 libmpv.so.2，
#     它们不加载，但会让人误判装的哪一版）
#   - 过期 deps.manifest：清单是发布包的契约；dev 安装留着它会在缺 libcuda/libnvrtc
#     的机器上报假失败
#   - full -> standard 升级：上次 full 的捆绑 Qt 会经 RUNPATH 顶替系统 Qt（跨 6.12.x
#     混装 = "undefined symbol: QObjectPrivate…private API" 那类崩溃）
#   - 坏包：缺 libmpv.so.2 必须明确失败，而不是装完打不开
#
# 用法：
#   tests/install/install_cases.sh            # 全部用例（缺 full 包时自动跳过对应项）
#   tests/install/install_cases.sh pkg-fresh  # 单个用例
#   STD_PKG=… FULL_PKG=… tests/install/install_cases.sh
#
# 不联网：用例带 --no-vfx、在无 TTY 下验证自动跳过，或用假 curl 模拟下载失败；
# VFX 下载成功路径不在覆盖范围内（0.6 GB，另测）。
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BASE="$ROOT/build/itest"
mkdir -p "$BASE"
STD_PKG="${STD_PKG:-$(ls -1 "$ROOT"/build/vsr-player-*-linux-x86_64.tar.xz 2>/dev/null | grep -v -- '-full' | tail -1)}"
FULL_PKG="${FULL_PKG:-$(ls -1 "$ROOT"/build/vsr-player-*-linux-x86_64-full.tar.xz 2>/dev/null | tail -1)}"
pass=0; fail=0
ok()  { echo "  PASS: $*"; pass=$((pass+1)); }
bad() { echo "  FAIL: $*"; fail=$((fail+1)); }
need_pkg() {
    if [ -z "$STD_PKG" ] || [ ! -f "$STD_PKG" ]; then
        echo "  SKIP: 没有 standard 压缩包（先跑 scripts/build_release.sh --variant=standard）" >&2
        return 1
    fi
}

# 每个用例都用全新解包目录：pkg-broken 会故意删掉包内文件，复用会污染后续用例。
extract() {  # extract <tarball> <dir> -> prints package dir or exits 1
    rm -rf "$2"; mkdir -p "$2" || return 1
    tar -xJf "$1" -C "$2" || return 1
    local d
    d="$(find "$2" -maxdepth 1 -mindepth 1 -type d | head -1)"
    [ -n "$d" ] && [ -x "$d/install.sh" ] || return 1
    printf '%s' "$d"
}
setup_or_die() {  # 用例自身的环境问题必须算失败，不能因为"文件不存在"而假通过
    if [ -z "${1:-}" ] || [ ! -x "$1/install.sh" ]; then
        bad "setup: 解包失败（$2）"; exit 1
    fi
}
run() {  # run <log> <env...> -- <cmd...>
    local log="$1"; shift
    local envs=()
    while [ "$1" != "--" ]; do envs+=("$1"); shift; done; shift
    env "${envs[@]}" "$@" >"$log" 2>&1
    echo $?
}

case "${1:-all}" in

pkg-fresh)
    need_pkg || exit 0
    H="$BASE/h1"; rm -rf "$H"; mkdir -p "$H"
    P="$(extract "$STD_PKG" "$BASE/pkg1")"; setup_or_die "$P" "$STD_PKG"
    rc=$(run "$BASE/p1.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    L="$H/.local/lib/vsr-player"
    [ "$rc" = 0 ] && ok "exit 0" || bad "exit $rc"
    [ -f "$L/libmpv.so.2" ] && ok "libmpv.so.2 installed" || bad "libmpv.so.2 missing"
    readelf -d "$L/libmpv.so.2" 2>/dev/null | grep -qi 'libcuda' \
        && bad "libmpv NEEDs libcuda" || ok "no libcuda NEEDED"
    grep -q 'dependency manifest satisfied (63 entries)' "$BASE/p1.log" && ok "manifest 63 ok" || bad "manifest count"
    grep -q "libdisplay-info\.so\.[0-9]* => $L/libdisplay-info\.so\." \
        <<<"$(ldd "$L/libmpv.so.2" 2>/dev/null)" \
        && ok "bundled libdisplay-info" || bad "libdisplay-info not bundled"
    grep -q '^libdisplay-info\.so' "$L/deps.manifest" \
        && bad "libdisplay-info still in system manifest" || ok "libdisplay-info not in system manifest"
    grep -q 'VFX:❌' "$BASE/p1.log" && ok "VFX:❌ with --no-vfx" || bad "VFX state"
    [ -f "$H/.local/bin/translations/vsr-player_zh_CN.qm" ] && ok "translations" || bad "translations"
    [ -f "$H/.local/share/applications/vsr-player.desktop" ] && ok "desktop entry" || bad "desktop entry"
    ;;

pkg-rerun)
    need_pkg || exit 0
    H="$BASE/h1"; P="$(extract "$STD_PKG" "$BASE/pkg1")"; setup_or_die "$P" "$STD_PKG"
    rc=$(run "$BASE/p2.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    [ "$rc" = 0 ] && ok "rerun exit 0" || bad "rerun exit $rc"
    grep -q 'removing stale libmpv' "$BASE/p2.log" && bad "rerun pruned something" || ok "rerun clean"
    [ -f "$H/.local/lib/vsr-player/libmpv.so.2" ] && ok "libmpv still there" || bad "libmpv gone"
    ;;

pkg-upgrade-junk)
    need_pkg || exit 0
    H="$BASE/h1"; P="$(extract "$STD_PKG" "$BASE/pkg1")"; setup_or_die "$P" "$STD_PKG"; L="$H/.local/lib/vsr-player"
    V="$H/.local/nvidia_vfx.libs"
    touch "$L/libmpv.so.2.6.0" "$L/libmpv.so.2.5.0" "$L/libmpv.so" \
          "$L/libQt6Quick.so.6" "$L/libQt6Gui.so.6" "$L/libNVCVImage.so"
    mkdir -p "$V"; touch "$V/libcudart-256e6409.so.12.9.79"
    rc=$(run "$BASE/p3.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    [ "$rc" = 0 ] && ok "exit 0" || bad "exit $rc"
    for f in libmpv.so.2.6.0 libmpv.so.2.5.0 libmpv.so libQt6Quick.so.6 libQt6Gui.so.6 libNVCVImage.so; do
        [ -e "$L/$f" ] && bad "stale $f left" || ok "removed $f"
    done
    [ -d "$V" ] && bad "nvidia_vfx.libs not removed" || ok "nvidia_vfx.libs removed"
    [ -f "$L/libmpv.so.2" ] && ok "good libmpv kept" || bad "good libmpv missing"
    ;;

home-empty)
    need_pkg || exit 0
    P="$(extract "$STD_PKG" "$BASE/pkg1")"; setup_or_die "$P" "$STD_PKG"
    rc=$(run "$BASE/p4.log" HOME= -- "$P/install.sh" --no-vfx)
    [ "$rc" != 0 ] && ok "fails with empty HOME (rc=$rc)" || bad "empty HOME accepted"
    grep -q 'HOME is not set' "$BASE/p4.log" && ok "clear message" || bad "no clear message"
    ;;

pkg-broken)
    need_pkg || exit 0
    P="$BASE/pkg5"; rm -rf "$P"; mkdir -p "$P"; tar -xJf "$STD_PKG" -C "$P"
    P="$(find "$P" -maxdepth 1 -mindepth 1 -type d | head -1)"; setup_or_die "$P" "$STD_PKG"
    rm -f "$P/lib/vsr-player/libmpv.so.2"
    H="$BASE/h5"; rm -rf "$H"; mkdir -p "$H"
    rc=$(run "$BASE/p5.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    [ "$rc" != 0 ] && ok "broken package rejected (rc=$rc)" || bad "broken package installed"
    grep -qi 'libmpv' "$BASE/p5.log" && ok "mentions libmpv" || bad "no libmpv hint"
    ;;

dev-novfx)
    H="$BASE/h6"; rm -rf "$H"; mkdir -p "$H/.local/lib/vsr-player"
    echo "# stale" > "$H/.local/lib/vsr-player/deps.manifest"
    touch "$H/.local/lib/vsr-player/libQt6Quick.so.6"
    rc=$(run "$BASE/p6.log" HOME="$H" -- "$ROOT/scripts/install.sh" --dev --no-vfx)
    L="$H/.local/lib/vsr-player"
    [ "$rc" = 0 ] && ok "exit 0" || bad "exit $rc"
    [ -f "$L/deps.manifest" ] && bad "stale manifest kept" || ok "stale manifest removed"
    [ -e "$L/libQt6Quick.so.6" ] && bad "stale Qt fix lib kept" || ok "stale Qt fix lib removed"
    n=$(ls "$L"/libmpv.so* 2>/dev/null | wc -l)
    [ "$n" -eq 3 ] && ok "3 libmpv names" || bad "libmpv names=$n"
    grep -q 'VFX:❌' "$BASE/p6.log" && ok "VFX:❌" || bad "VFX state"
    ;;

pkg-noninteractive)
    need_pkg || exit 0
    H="$BASE/h20"; rm -rf "$H"; mkdir -p "$H"
    P="$(extract "$STD_PKG" "$BASE/pkg20")"; setup_or_die "$P" "$STD_PKG"
    # No --no-vfx and no --accept-vfx-license: without a TTY the VFX runtime
    # must be skipped, and the player installation must still succeed.
    rc=$(run "$BASE/p20.log" VSR_LANG=en HOME="$H" -- \
         bash -c 'exec "$0" "$@" </dev/null' "$P/install.sh")
    [ "$rc" = 0 ] && ok "non-interactive no-TTY exit 0" || bad "non-interactive exit $rc"
    grep -q 'VFX runtime skipped (non-interactive install without --accept-vfx-license)' \
        "$BASE/p20.log" && ok "VFX skip explained" || bad "skip message missing"
    grep -q 'VFX:❌' "$BASE/p20.log" && ok "VFX state ❌" || bad "VFX state"
    grep -q 'not installed (VSR/FRUC/TrueHDR unavailable; install it from the app)' "$BASE/p20.log" \
        && ok "VFX summary marks unavailable" || bad "VFX summary missing"
    [ -f "$H/.local/lib/vsr-player/libmpv.so.2" ] && ok "player installed" || bad "player missing"
    [ ! -e "$H/.local/lib/vsr-player/libNVCVImage.so" ] && ok "no VFX libraries installed" \
        || bad "VFX libraries unexpectedly installed"
    ;;

pkg-vfx-download-fail)
    need_pkg || exit 0
    H="$BASE/h21"; rm -rf "$H"; mkdir -p "$H"
    P="$(extract "$STD_PKG" "$BASE/pkg21")"; setup_or_die "$P" "$STD_PKG"
    FAKE="$BASE/fakebin21"; rm -rf "$FAKE"; mkdir -p "$FAKE"
    # Index lookup returns the pinned filename, but every actual download (-o)
    # fails: exercises the --accept-vfx-license path and its optional-failure
    # handling without transferring 0.4 GB.
    cat > "$FAKE/curl" <<'EOF'
#!/bin/sh
case " $* " in
    *" -o "*) exit 22 ;;
    *) echo 'nvidia_vfx-0.2.1.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl' ;;
esac
EOF
    chmod +x "$FAKE/curl"
    rc=$(run "$BASE/p21.log" VSR_LANG=en HOME="$H" PATH="$FAKE:$PATH" -- \
         bash -c 'exec "$0" "$@" </dev/null' "$P/install.sh" --accept-vfx-license)
    [ "$rc" = 0 ] && ok "download failure still exits 0" || bad "download failure exit $rc"
    grep -q 'VFX SDK unavailable: download failed' "$BASE/p21.log" \
        && ok "download failure reported" || bad "download failure not reported"
    grep -q 'NVIDIA VFX runtime was not installed' "$BASE/p21.log" \
        && ok "failure message" || bad "failure message missing"
    grep -q 'VFX:❌' "$BASE/p21.log" && ok "VFX state ❌" || bad "VFX state"
    [ -f "$H/.local/lib/vsr-player/libmpv.so.2" ] && ok "player installed" || bad "player missing"
    [ ! -e "$H/.local/lib/vsr-player/libNVCVImage.so" ] && ok "no VFX libraries installed" \
        || bad "VFX libraries unexpectedly installed"
    ;;

full-then-standard)
    need_pkg || exit 0
    if [ -z "$FULL_PKG" ] || [ ! -f "$FULL_PKG" ]; then
        echo "  SKIP: 没有 full 压缩包（scripts/build_release.sh --variant=full）"
        exit 0
    fi
    H="$BASE/hf"; rm -rf "$H"; mkdir -p "$H"
    PF="$(extract "$FULL_PKG" "$BASE/pkgf")"; setup_or_die "$PF" "$FULL_PKG"
    rc=$(run "$BASE/pf1.log" HOME="$H" -- "$PF/install.sh" --no-vfx)
    [ "$rc" = 0 ] && ok "full install exit 0" || bad "full install exit $rc"
    n=$(ls "$H/.local/lib" 2>/dev/null | grep -c '^libQt6')
    [ "$n" -gt 20 ] && ok "full bundled Qt ($n libs)" || bad "full Qt libs=$n"
    [ -d "$H/.local/lib/qt6" ] && ok "full qt6 tree" || bad "full qt6 tree missing"
    PS="$(extract "$STD_PKG" "$BASE/pkg1")"; setup_or_die "$PS" "$STD_PKG"
    rc=$(run "$BASE/pf2.log" HOME="$H" -- "$PS/install.sh" --no-vfx)
    [ "$rc" = 0 ] && ok "standard-over-full exit 0" || bad "standard-over-full exit $rc"
    grep -q 'removed the bundled Qt of a previous full install' "$BASE/pf2.log" && ok "stale bundled Qt removed" || bad "bundled Qt kept"
    n=$(ls "$H/.local/lib" 2>/dev/null | grep -c '^libQt6')
    [ "$n" -eq 0 ] && ok "no bundled Qt left" || bad "libQt6 left=$n"
    [ -d "$H/.local/lib/qt6" ] && bad "qt6 tree left" || ok "qt6 tree removed"
    ;;


dep-hints)
    H="$ROOT/scripts/dep-hints.sh"
    [ -x "$H" ] || { bad "dep-hints.sh missing"; exit 1; }
    out="$(printf 'libavcodec.so.63 libmpv.so.2\nlibplacebo.so.387 mpv-vsr\n' | VSR_PM=pacman VSR_QUERY=0 "$H")"
    grep -q 'sudo pacman -Syu ffmpeg libplacebo' <<<"$out" && ok "pacman command" || bad "pacman command: $out"
    grep -q 'partial upgrade' <<<"$out" && ok "pacman -Syu note" || bad "missing -Syu note"
    out="$(printf 'libwebp.so.9 vsr-player\n' | VSR_PM=apt VSR_QUERY=0 "$H")"
    grep -q 'apt-file' <<<"$out" && ok "apt suggests apt-file" || bad "apt hint missing"
    out="$(printf 'libno-such.so.9 vsr-player\n' | VSR_PM=dnf VSR_QUERY=0 "$H")"
    grep -q 'unresolved: libno-such.so.9' <<<"$out" && ok "dnf unresolved" || bad "dnf unresolved text"
    # asked for a major nobody ships but the box has another one: must NOT tell the
    # user to install the distro package (it would install the wrong ABI again).
    out="$(printf 'libavcodec.so.99 libmpv.so.2\n' | VSR_PM=pacman VSR_QUERY=0 "$H")"
    grep -q 'FFmpeg majors are not interchangeable' <<<"$out" && ok "ffmpeg cross-major message" || bad "no ffmpeg cross-major message"
    grep -q 'this system provides libavcodec\.so\.' <<<"$out" && ok "names the installed major" || bad "installed major not named"
    grep -q 'sudo pacman -Syu ffmpeg' <<<"$out" && bad "suggested installing ffmpeg anyway" || ok "no useless package hint"
    grep -q 'AppImage' <<<"$out" && ok "points at AppImage/source" || bad "no AppImage/source advice"
    ;;

deps-guidance)
    need_pkg || exit 0
    P="$BASE/pkg6"; rm -rf "$P"; mkdir -p "$P"; tar -xJf "$STD_PKG" -C "$P"
    P="$(find "$P" -maxdepth 1 -mindepth 1 -type d | head -1)"; setup_or_die "$P" "$STD_PKG"
    # A soname nothing can provide: ldd/manifest must fail and the guidance must
    # name it instead of dumping 63 raw lines at the user.
    printf 'libvsr-does-not-exist.so.9 libmpv.so.2 /usr/lib/libvsr-does-not-exist.so.9\n' \
        >> "$P/lib/vsr-player/deps.manifest"
    H="$BASE/h8"; rm -rf "$H"; mkdir -p "$H"
    rc=$(run "$BASE/p8.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    [ "$rc" != 0 ] && ok "fails (rc=$rc)" || bad "bogus dep installed"
    grep -q 'dependency guidance:' "$BASE/p8.log" && ok "guidance printed" || bad "no guidance"
    grep -q 'unresolved: libvsr-does-not-exist.so.9' "$BASE/p8.log" && ok "names the bad soname" || bad "bad soname not named"
    grep -q 'AppImage' "$BASE/p8.log" && ok "AppImage/source advice" || bad "no advice"
    ;;

ffmpeg-major)
    need_pkg || exit 0
    P="$BASE/pkg7"; rm -rf "$P"; mkdir -p "$P"; tar -xJf "$STD_PKG" -C "$P"
    P="$(find "$P" -maxdepth 1 -mindepth 1 -type d | head -1)"; setup_or_die "$P" "$STD_PKG"
    [ -f "$P/lib/vsr-player/VSR-FFMPEG-MAJOR" ] || { bad "package lacks VSR-FFMPEG-MAJOR"; exit 1; }
    ok "package records FFmpeg major ($(cat "$P/lib/vsr-player/VSR-FFMPEG-MAJOR"))"
    printf '55\n' > "$P/lib/vsr-player/VSR-FFMPEG-MAJOR"
    H="$BASE/h9"; rm -rf "$H"; mkdir -p "$H"
    rc=$(run "$BASE/p9.log" HOME="$H" -- "$P/install.sh" --no-vfx)
    [ "$rc" = 0 ] && ok "install still succeeds" || bad "exit $rc"
    grep -q 'FFmpeg major mismatch' "$BASE/p9.log" && ok "mismatch warning" || bad "no mismatch warning"
    ;;
compat-ffmpeg-guard)
    command -v cc >/dev/null 2>&1 || { echo "  SKIP: no C compiler"; exit 0; }
    d="$BASE/compat"; rm -rf "$d"; mkdir -p "$d/lib"
    printf 'int vsr_stub(void){return 0;}\n' > "$d/stub.c"
    cc -shared -fPIC -Wl,-soname,libavcodec.so.61 -o "$d/libavcodec.so.61" "$d/stub.c" 2>/dev/null \
        || { bad "cannot build the stub library"; exit 1; }
    printf 'int vsr_stub(void); int main(void){return vsr_stub();}\n' > "$d/prog.c"
    cc -o "$d/prog" "$d/prog.c" -L"$d" -l:libavcodec.so.61 -Wl,-rpath,"$d" 2>/dev/null \
        || { bad "cannot link the probe binary"; exit 1; }
    rm -f "$d/libavcodec.so.61"          # now it is missing, while the system has .63
    out="$(VSR_LIB_DIR="$d/lib" bash "$ROOT/scripts/soname-compat.sh" "$d/prog" 2>&1)"
    rc=$?
    [ "$rc" != 0 ] && ok "refuses (rc=$rc)" || bad "created a cross-major FFmpeg symlink"
    grep -q 'FFmpeg majors have separate symbol-version namespaces' <<<"$out" && ok "explains why" || bad "no explanation"
    grep -q 'AppImage' <<<"$out" && ok "points at AppImage/source" || bad "no AppImage/source advice"
    [ -z "$(ls -A "$d/lib")" ] && ok "no symlink left behind" || bad "left $d/lib non-empty"
    ;;

all)
    # 每个用例是独立进程（计数器各自归零），这里只做汇总退出码。
    rc_all=0
    for c in pkg-fresh pkg-rerun pkg-upgrade-junk home-empty pkg-broken dev-novfx pkg-noninteractive pkg-vfx-download-fail full-then-standard dep-hints deps-guidance ffmpeg-major compat-ffmpeg-guard; do
        echo "== $c"
        "$0" "$c" || rc_all=1
    done
    exit "$rc_all"
    ;;
*)
    echo "unknown case: $1" >&2; exit 2 ;;
esac
echo "  ($pass pass, $fail fail)"
[ "$fail" -eq 0 ]
