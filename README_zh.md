<p align="center">
  <img src="data/vsr-player.svg" width="120" alt="VSR Player 图标">
</p>

# VSR Player

[![最新版本](https://img.shields.io/github/v/release/zhangmq/vsr-player?style=flat-square)](https://github.com/zhangmq/vsr-player/releases)
[![许可](https://img.shields.io/badge/license-GPLv2%2B-blue?style=flat-square)](LICENSE)

Linux 桌面实时 AI 视频处理播放器，直接调用 **NVIDIA Video Effects SDK**：超分 + 降噪、插帧，以及 10-bit HDR 通路（HDR10 上屏、SDR→HDR10 上变换）。基于 **libmpv**——解封装、解码、音视频同步、VO 渲染全部交给 mpv；前端是 Qt 6 + QML，与 mpv 共享 Vulkan 设备。

> NVIDIA 的驱动级 RTX VSR 在 Linux 上没有接口。Video Effects SDK 提供了同一批模型和 Linux 运行时，所以本项目在播放器里直接调用它的 C API。这不是一条"合理"的路线——这类处理本该在驱动或合成器层——它只是驱动级路径出现之前的变通方案。

## 能做什么

- **AI 超分 + 降噪** — 实时 2×/3×/4×（`vf_vsr`），降噪在 scale=1 时也能单独生效
- **AI 插帧** — VFX `VideoFrameGeneration` ×2/×3/×4，质量档可热切换（`vf_vfg`），可选竖屏插帧优化（`--fruc-portrait-rotate`）
- **10-bit / HDR 全链** — AI 处理链走 RGB10A2（8-bit 源在 VSR/VFG 内提升为 RGB10A2，8/10-bit YUV 在 SDK 1.3.1 上以 RGB10A2 送入 TrueHDR）；HDR 内容自动切 HDR10 上屏；SDR→HDR10 上变换为 opt-in（`vf_truehdr`）
- **Dolby Vision** — 在 CUDA、Vulkan 或软件路径上完成 reshape；旋转、单眼输出与缩略图同样保持正确
- **网络视频** — yt-dlp 解析的视频会选不超过主屏物理短边的分辨率，优先 GPU 可硬解的编码，并在播放跟不上时自动降档
- **XR 眼镜 3D 播放**（核心能力）— 3D 视频（左右或上下并排）直接在眼镜的 3D 模式下全屏播放，桌面保留控制窗口
- **2D 输出** — 只看 3D 片源的一只眼，按正常画幅满屏播放，且超分按单眼算（`vf_eye`）
- **蓝光光盘** — `.iso`（或 BDMV 目录）在播放列表里是**一条条目**；盘上的 title 在右键菜单的
  **「标题」**面板里（`Title 2 · 1:48:26`，另有合成的 `Disc menu`），默认直接进盘自己的菜单
  （偏好 → 光盘 → 打开时进入菜单）。HDMV 与 BD-J 菜单都能用方向键、Enter/Esc、鼠标、`Ctrl+M`
  （根菜单）、`Ctrl+Shift+M`（弹出菜单）操作。BD-J 菜单需要 Java 运行时 + libbluray 的 BD-J jar，
  能做什么/不能做什么见 [wiki](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists)。
  3D 蓝光（MVC）不在支持范围，需先离线转 SBS
- **进度条悬停缩略图** — 悬停进度条即预览该时间点的画面，带时间与章节名；本地文件、网络流、蓝光与 DVD 都支持
- **日常播放** — NVDEC 硬解、Vulkan 渲染、自动隐藏 QML UI、播放列表、轨道与延迟控制、循环、倍速预设与 0.1× 微调、截图、JSON IPC、独立 `mpv-vsr` CLI

## 处理链

```
demux → decode → [deint] → [hwup] → [eye] → [rot]
      → [vsr] → [truehdr] → [vfg] → VO (libmpv) → Qt 场景图
```

方括号里是本项目自己的滤镜，其余全部交给 mpv。顺序是**成本决策**而非口味问题：软解帧在链路最前端一次性上传到 CUDA；超分按**每源帧**只算一次，作用在小画面上；插帧放在最后，作用在已完成画面——排在插帧之后的任何一步都要按 ×2/×3/×4 计费。

## 发行版

发版说明与下载都在 [GitHub Releases](https://github.com/zhangmq/vsr-player/releases)。
每个发行版提供 standalone 压缩包；由当前工作流构建的发行版还提供 x86_64 AppImage。

## 截图

<p align="center">
  <img src="docs/images/player-screenshot.jpg" width="760" alt="播放器界面">
</p>

**VSR 对比** —— 原始 720p（左）与同一帧 4× High 超分（右）：

<p align="center">
  <img src="docs/images/yuzusoft-op_orig.jpg" width="49%" alt="Yuzusoft OP 原始 720p">
  <img src="docs/images/yuzusoft-op_vsr.jpg" width="49%" alt="VSR 4× 超分">
</p>

*素材：Yuzusoft（yuzusoft公式チャンネル）「サノバウィッチ」OPムービー，[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)，来自 [Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Yuzusoft_%22Sabbat_of_The_Witch%22_OP_Movie.2015_(%E3%82%86%E3%81%9A%E3%82%BD%E3%83%95%E3%83%88%E3%80%8C%E3%82%B5%E3%83%8E%E3%83%90%E3%82%A6%E3%82%A3%E3%83%83%E3%83%81%E3%80%8DOP%E3%83%A0%E3%83%BC%E3%83%93%E3%83%BC).webm)。截取 58.9s 帧；右图为 VSR 4× 超分。详见[图片署名](docs/images/CREDITS.md)。*

## 快速开始

**源码构建**（推荐——二进制按构造匹配你的系统库）：

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# 先按 docs/third-party-setup.md 准备 third_party/
./scripts/build-from-source.sh
```

安装/构建脚本的消息默认跟随系统语言，也可以用 `VSR_LANG=en` 或 `VSR_LANG=zh` 指定英文/中文。

**预编译包** —— **薄包（约 7 MB）**：带播放器本体、libmpv、libdisplay-info、两个 Wayland 辅助模块，以及机器可读的依赖清单；FFmpeg、光盘媒体栈、CUDA、libplacebo 与 **Qt ≥ 6.12** 全部来自系统（VFX 可选，缺失时可从图形界面下载）。系统满足不了清单时 `install.sh` 会直接失败，指出缺哪个库、谁需要它，并给出该发行版上安装它的命令（只打印，不自动安装）：

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # 装到 ~/.local，不需要 sudo
```

预编译压缩包会装上 **VSR Player** 启动器入口，可设为视频/音频默认打开方式。发行版也提供
**x86_64 AppImage**：它自带用户态依赖 —— glibc 与加载器、Qt、
FFmpeg、libplacebo、Mesa 的 OpenGL/Vulkan/VA-API 用户态驱动、Vulkan loader 以及其他应用库，
因此不使用发行版自带的 glibc、Qt 与 FFmpeg，也不需要 FUSE。宿主只提供与内核耦合的部分和系统服务：
内核、模块与固件；NVIDIA 专有驱动（含 Vulkan/OpenGL/CUDA/NVDEC 库）；以及桌面/音频服务。应用内下载
VFX 时还需要系统的 CA 信任库。NVIDIA
机器上，系统驱动必须与内核模块配套；AMD/Intel 机器上 Mesa 用户态驱动由 AppImage 自带，但内核驱动
与固件仍由系统提供。播放器需要可用的 Vulkan 1.4 驱动；AI 功能还需要受支持的 NVIDIA GPU 与驱动。
完整边界见 [wiki：安装](https://github.com/zhangmq/vsr-player/wiki/Installation)。所有包里的
VFX 都是可选组件：AppImage/图形界面在 VFX 缺失时会于启动时提示从 NVIDIA 下载固定版本，VFX 面板里
也可随时下载；`install.sh` 会先询问，非交互安装需显式传 `--accept-vfx-license` 才会下载。没有
VFX 时播放器照常工作。构建选项与版本兼容性见
[wiki：安装](https://github.com/zhangmq/vsr-player/wiki/Installation)。

## 前置要求

| | 最低 | 说明 |
|---|---|---|
| GPU | RTX 20 系 | 超分需 RTX 20+；默认插帧后端需 **Ada/Blackwell**（冻结的 RIFE 源码构建需 Ampere+） |
| 驱动 | 570.190+、580.82+ 或 590.44+（更新的分支也接受） | 固定版本 VFX SDK 1.3.1 的要求；Wayland 开箱可用 |
| VFX SDK | 1.3.1（`nvidia-vfx` 0.2.1.0，固定版本），可选 | 未安装时 AppImage/图形界面会在启动时提示是否从 NVIDIA 下载，也可在 VFX 面板下载；`install.sh` 会先询问，非交互安装需 `--accept-vfx-license` 才会下载；校验 SHA-256，不进任何 Python 环境。GUI 下载还需要系统 CA 证书库（如 `ca-certificates`） |
| Qt | 源码构建 6.11+；预编译压缩包 6.12+ | AppImage 自带 Qt，不需要系统 Qt；压缩包使用系统 Qt |

## 播放

```bash
vsr-player video.mkv            # 单个文件
vsr-player ~/Videos             # 目录 → 播放列表
vsr-player                      # 还原上次列表，按下播放才载入
```

| 键 | 作用 |
|---|---|
| `Space` | 播放 / 暂停 |
| `←` / `→` | 快退/快进 5 秒（`Shift` = 10 秒） |
| `↑` / `↓` | 音量 ±5% |
| `Ctrl+←` / `Ctrl+→` | 上一个 / 下一个条目 |
| `A` / `Shift+A` | 循环画面比例（正序 / 逆序） |
| `V` | 字幕开 / 关 |
| `,` / `.` | 单帧后退 / 前进 |
| `P` / `F` / `Tab` / `S` | 播放列表 · 全屏 · OSD · 截图 |
| `Delete` / `Shift+Delete` | 从列表移除当前条目 / 把文件移到回收站 |
| `Menu` / `F10` | 右键菜单（可用键盘操作） |
| `Ctrl+1/2/3/4` / `Ctrl+0` | 超分：关 / 2× / 3× / 4× / 自动 |
| `Ctrl+Shift+1/2/3/4` / `Ctrl+Shift+0` | 插帧：关 / 2× / 3× / 4× / 输出上限循环（48·60·120） |
| `Ctrl+H` | SDR→HDR10 上变换开 / 关 |
| `Z` / `Shift+Z` / `Ctrl+Alt+Z` | 字幕延迟 −50ms / +50ms / 归零 |
| `Ctrl++,` `Ctrl+-` / `Ctrl+Alt+0` | 音频延迟 +50ms / −50ms / 归零 |
| `Ctrl+Q` | 退出 |
| `J` / `K` / `L` | 3D 或单眼模式：布局 · 眼序 · 全半 |

右键菜单里还有其余入口——轨道与网络流、字幕/音频延迟、**画面处理**（反交错、旋转）、3D 与**关于**。完整选项、JSON IPC 命令与独立 `mpv-vsr` CLI 见 [wiki：使用](https://github.com/zhangmq/vsr-player/wiki/Usage)。

## 文档

- **Wiki** — [安装](https://github.com/zhangmq/vsr-player/wiki/Installation) ·
  [使用](https://github.com/zhangmq/vsr-player/wiki/Usage) ·
  [视频处理](https://github.com/zhangmq/vsr-player/wiki/Video-Processing) ·
  [3D 与单眼输出](https://github.com/zhangmq/vsr-player/wiki/3D-and-Single-Eye) ·
  [蓝光与播放列表](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists) ·
  [疑难排查](https://github.com/zhangmq/vsr-player/wiki/Troubleshooting) ·
  [开发](https://github.com/zhangmq/vsr-player/wiki/Development)
- [`docs/`](docs) — 工程记录与实测数据（HDR 管线、VFX SDK、TrueHDR、3D 转换……）
- [`docs/third-party-setup.md`](docs/third-party-setup.md) — 源码构建的 `third_party/` 准备

## 现状与范围

视频处理这一侧在设计范围内已经做完。其余部分——窗口外观、控件布局、热区行为、OSD 文案——是作者个人喜好而非规范，**看心情改**，本 README 不是路线图。

本项目在有限硬件上开发（单一 GPU 世代、少量测试样本），边角问题请有预期：崩溃、画质异常或卡死都可能出现在未覆盖的组合上。欢迎 issue 与 PR。仓库刻意对 AI 代理友好：代码、mpv 补丁覆盖层与 `docs/` 里的设计记录，足以让代理快速理解管线并定位问题。

## 许可

GPLv2+。项目编译了打过补丁的 mpv 并链接 libmpv，因此分发的二进制是 mpv 的衍生作品，以同一许可分发。NVIDIA Video Effects SDK 运行时是 NVIDIA 专有软件，不受本项目许可约束。详见 [LICENSE](LICENSE)。

---

[English](README.md)
