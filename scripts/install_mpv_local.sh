#!/bin/bash
# Install the standalone mpv-vsr CLI (custom mpv with vf_vsr) to ~/.local.
# Run from project root or from scripts/.
set -e

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN_DIR="$HOME/.local/bin"
LIB_DIR="$HOME/.local/lib/vsr-player"

echo "=== Installing mpv-vsr ==="

# 1. Install binary
echo "  → $BIN_DIR/mpv-vsr"
mkdir -p "$BIN_DIR"
cp "$PROJECT_ROOT/build/mpv/_build/mpv" "$BIN_DIR/mpv-vsr"
chmod +x "$BIN_DIR/mpv-vsr"

# 2. Install VFX SDK libs（vsr_proc.c 运行时搜索路径含 ~/.local/lib/vsr-player/）
echo "  → $LIB_DIR/"
mkdir -p "$LIB_DIR"
cp "$PROJECT_ROOT/third_party/nvvfx/lib/"* "$LIB_DIR/"

# 3. 浏览器集成 wrapper（src/scripts/vsr-player-wrapper-for-ff2mpv.py）是**可选的
#    个人 util**，不是分发物：不在这里安装，需要时自行复制并指向 ff2mpv-rust。

echo "=== Done ==="
echo "Usage:"
echo "  mpv-vsr --vf=vsr:scale=2 <video>        # direct call with VSR"
