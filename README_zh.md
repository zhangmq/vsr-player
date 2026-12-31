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

## 最近新增

**0.8.5**

- **竖屏插帧优化** —— VFG 新增可选的竖屏模式，避开引擎的竖屏慢路径。可在 VFX 面板打开
  **竖屏插帧优化**，或使用 `--fruc-portrait-rotate on|off`；默认关闭。1080p 竖屏 VFG
  Medium 每次输出帧约从 7 ms 降到 2 ms，竖屏 4K 的 VSR 2× + VFG 链从 33–40 ms 降到
  4–5 ms；横屏输入不受影响。
- **修复：VSR/VFG 超预算时显示帧率不再掉到单数位** —— 当音频时钟跑赢滤镜链时，迟到的源帧
  现在会在进入 VFX 链之前被丢弃，不再由 VO 丢弃，画面能按可达帧率持续播放（23 ms 的
  VSR 场景约 40 fps，超预算 VSR+VFG 链约 60 fps），VO 零丢帧。这是提前跳过源帧，不是自动
  降低画质。
- **修复：MPEG-4 Part 2 现在使用 NVDEC 硬解** —— MPEG-4/Xvid 文件此前因为 `mpeg4` 不在
  硬解白名单里而只能软解。
- **文档** —— 更新 VSR 对比截图为 720p 动漫帧并补上 CC BY 3.0 署名；补充竖屏插帧优化及其
  CLI/RPC 说明。

**0.8.4**

- **修复：系统升级 `libdisplay-info` 后播放器无法启动** —— `standard` 和 `full` 包现在都自带
  `libdisplay-info`，系统库的 SONAME 从 `.so.3` 升到 `.so.4` 不再影响启动。
- **修复：普通播放的 OSD 被 3D 的高度缩放影响** —— 2D 的画面比例提示、音量提示和画质提示
  恢复 Qt 正常 DPI 缩放；只有 3D 眼镜屏上的每眼 OSD 继续按窗口高度缩放。
- **修复：小窗口下画质/VFX 面板跑出窗口或显示不全** —— 面板会限制在窗口内并随窗口 resize
  重新定位；窗口放不下时宽度收窄、按钮行自动换行，内容可滚动（滚动条只在确实溢出时显示）。
  SDR→HDR10 高级参数弹框同样处理。
- **修复：播放列表滚动条在内容不足一屏时仍然显示** —— 现在只在列表确实需要滚动时出现。
- **设置记忆整理** —— 倍速只在当前会话生效，不再跨重启保留；音量改为全局，不再被每部片各自的音量覆盖；mpv 的续播记忆只保留播放位置，轨道/字幕/延迟和网络流选择由播放器自己的按文件记忆负责。

**0.8.3**

- **Dolby Vision** —— Dolby Vision 视频（Profile 5/8，以及 Profile 7 的 base layer）现在会先做
  reshape 再上屏，不再以偏色显示。CUDA 的 YUV→RGB 转换、AMD/Intel 上的 Vulkan 零拷贝路径和
  软件回退都支持，悬停缩略图也走同一套处理；旋转与单眼输出后颜色保持正确。Profile 7 的增强层
  仍不解码。
- **网络视频自动选择码流** —— 通过 yt-dlp 解析的视频会优先选择不超过主屏物理短边的分辨率，
  其次选择 GPU 能硬解的编码，再比较码率。**首选项 → 网络视频** 里有 **自动匹配网络流** 和
  默认关闭的 **自动降低画质**；后者在渲染帧率持续偏低或缓存持续不足时降一档分辨率。
  **轨道 → 视频 → 网络流** 仍可手动固定当前文件的码流，或回到 **自动选择流**。
- **倍速弹窗精简** —— 只保留 0.5×、1×、2× 三个预设，并新增 **加速** / **减速** 两行，每次在
  当前速度上累加或累减 0.1×（范围 0.1×–4×）。标题行右侧显示当前速度；点击预设会关闭弹窗，
  加速/减速保持打开以便连点。
- **旋转与单眼输出不再依赖 CUDA** —— AMD/Intel 机器上改用 mpv 的显示层选项；单眼宽高比在
  CUDA 与非 CUDA 路径上现在一致，3D OSD 面板随窗口高度缩放。
- **修复：Intel GPU（Mesa ANV）上画面可能出现噪点/黑块** —— 合成阶段的图像转换向驱动声明了
  错误的内容依赖，普通 8-bit SDR 视频也会受影响。
- **修复：AMD/Intel 上的 VAAPI 硬解静默走了拷贝路径** —— 客户端现在把 mpv 需要的 DRM render
  node 和 DMABUF 设备扩展传给它，硬解帧因此保持零拷贝，CPU 占用下降。
- **修复：full 包可能找不到自带的 `libmujs.so`** —— libmujs 没有 SONAME，链接时记录的是
  构建机的绝对路径 `/usr/lib/libmujs.so`；两个变体现在都会改写成不带目录的文件名，full 包
  因此能解析到包内那份副本。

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

**预编译包** —— `standard` 是**薄包（约 7 MB）**：带播放器本体、libmpv、libdisplay-info、两个 Wayland 辅助模块，以及机器可读的依赖清单；FFmpeg、光盘媒体栈、CUDA、libplacebo 与 **Qt ≥ 6.12** 全部来自系统（VFX 可选，缺失时可从图形界面下载）。系统满足不了清单时 `install.sh` 会直接失败，指出缺哪个库、谁需要它，并给出该发行版上安装它的命令（只打印，不自动安装）：

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # 装到 ~/.local，不需要 sudo
```

预编译压缩包会装上 **VSR Player** 启动器入口，可设为视频/音频默认打开方式。项目也会构建
**x86_64 AppImage**（`scripts/build_appimage.sh`）：它自带用户态依赖 —— glibc 与加载器、Qt、
FFmpeg、libplacebo、Mesa 的 OpenGL/Vulkan/VA-API 用户态驱动、Vulkan loader 以及其他应用库，
因此不使用发行版自带的 glibc、Qt 与 FFmpeg，也不需要 FUSE。宿主只提供与内核耦合的部分和系统服务：
内核、模块与固件；NVIDIA 专有驱动（含 Vulkan/OpenGL/CUDA/NVDEC 库）；以及桌面/音频服务。应用内下载
VFX 时还需要系统的 CA 信任库。NVIDIA
机器上，系统驱动必须与内核模块配套；AMD/Intel 机器上 Mesa 用户态驱动由 AppImage 自带，但内核驱动
与固件仍由系统提供。播放器需要可用的 Vulkan 1.4 驱动；AI 功能还需要受支持的 NVIDIA GPU 与驱动。
完整边界见 [wiki：安装](https://github.com/zhangmq/vsr-player/wiki/Installation)。所有包里的
VFX 都是可选组件：AppImage/图形界面在 VFX 缺失时会于启动时提示从 NVIDIA 下载固定版本，VFX 面板里
也可随时下载；`install.sh` 会先询问，非交互安装需显式传 `--accept-vfx-license` 才会下载。没有
VFX 时播放器照常工作。打包变体、手工构建与版本兼容性见
[wiki：安装](https://github.com/zhangmq/vsr-player/wiki/Installation)。

## 前置要求

| | 最低 | 说明 |
|---|---|---|
| GPU | RTX 20 系 | 超分需 RTX 20+；默认插帧后端需 **Ada/Blackwell**（冻结的 RIFE 源码构建需 Ampere+） |
| 驱动 | 570.190+、580.82+ 或 590.44+（更新的分支也接受） | 固定版本 VFX SDK 1.3.1 的要求；Wayland 开箱可用 |
| VFX SDK | 1.3.1（`nvidia-vfx` 0.2.1.0，固定版本），可选 | 未安装时 AppImage/图形界面会在启动时提示是否从 NVIDIA 下载，也可在 VFX 面板下载；`install.sh` 会先询问，非交互安装需 `--accept-vfx-license` 才会下载；校验 SHA-256，不进任何 Python 环境。GUI 下载还需要系统 CA 证书库（如 `ca-certificates`） |
| Qt | 源码构建 6.11+；standard 压缩包 6.12+ | AppImage 与预编译 `full` 压缩包自带 Qt；AppImage 不需要系统 Qt。⚠ 0.8.0 的 `standard` 包**不再随附 Qt 6.12.0 修复库**（构建机已是 6.12.1）；若你的发行版仍是 Qt **6.12.0**，请升级 Qt，或改用自带 Qt 的 `full` 包 |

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
