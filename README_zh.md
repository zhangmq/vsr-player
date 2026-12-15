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
- **AI 插帧** — VFX `VideoFrameGeneration` ×2/×3/×4，质量档可热切换（`vf_vfg`）
- **10-bit / HDR 全链** — RGB10A2 贯通整条链；HDR 内容自动切 HDR10 上屏；SDR→HDR10 上变换为 opt-in（`vf_truehdr`）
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

**0.8.2**

- **进度条按 mpv OSC 的语义重做** —— 可点击区域是整条 14 px，悬停时向上扩到 30 px，贴着底栏边缘也
  能抓到，同时不会抢下方按钮的点击。按下即精确跳到该点，拖动用关键帧 seek（mpv 自己合并请求），
  松手再精确落点一次，滚轮前后 ±10 秒；旋钮上方有强调色小三角标出指针对应的位置。
- **点画面切换播放/暂停**（mpv 语义）。中央图标变成纯状态指示：不接受点击、没有悬停高亮；
  点任何非 UI 区域都能切播放/暂停，3D 眼镜屏同样有效；点弹窗/面板本身（含内边距与行间空白）
  不会被当成点画面。
- **修复：悬停缩略图显示的不是指针位置那一帧** —— 预览实例按 2 秒时间桶缓存，并会在精确 seek
  完成前抓帧，常常显示桶起点附近的关键帧（实测偏 2.4 秒），停住后也可能停在那一帧。现在每次
  请求都落到指针时间本身。
- **修复：换视频后第一张缩略图还是上一部片子的** —— 换源（以及关闭面板）现在会清空图片，新源
  第一帧到达前保持空白。
- **修复：播放列表条目的完整路径提示被播放列表面板挡住** —— 工具提示现在高于所有面板。
- **配色集中定义**：所有 QML 颜色按语义收进一个 `Theme` 单例，其中两处可见的统一（中央按钮
  改用与其他按钮共用的白色蒙层；播放列表滚动条改成同一个滑块 + 不透明度）。

## 截图

<p align="center">
  <img src="docs/images/player-screenshot.jpg" width="760" alt="播放器界面">
</p>

**VSR 对比** —— 原始 720p（左）与同一帧 4× 超分（右）：

<p align="center">
  <img src="docs/images/00003_orig.jpg" width="49%" alt="原始 720p">
  <img src="docs/images/00003_vsr.jpg" width="49%" alt="VSR 4× 超分">
</p>

## 快速开始

**源码构建**（推荐——二进制按构造匹配你的系统库）：

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# 先按 docs/third-party-setup.md 准备 third_party/
./scripts/build-from-source.sh
```

**预编译包** —— `standard` 是**薄包（约 7 MB）**：带播放器本体、libmpv、两个 Wayland 辅助模块，以及机器可读的依赖清单；FFmpeg、光盘媒体栈、CUDA、libplacebo 与 **Qt ≥ 6.12** 全部来自系统（VFX 运行时在安装时下载）。系统满足不了清单时 `install.sh` 会直接失败，指出缺哪个库、谁需要它，并给出该发行版上安装它的命令（只打印，不自动安装）：

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # 装到 ~/.local，不需要 sudo
```

两种方式都会装上 **VSR Player** 启动器入口，可设为视频/音频默认打开方式。打包变体、手工构建与版本兼容性见 [wiki：安装](https://github.com/zhangmq/vsr-player/wiki/Installation)。

## 前置要求

| | 最低 | 说明 |
|---|---|---|
| GPU | RTX 20 系 | 超分需 RTX 20+；默认插帧后端需 **Ada/Blackwell**（冻结的 RIFE 源码构建需 Ampere+） |
| 驱动 | 570+ | Wayland 开箱可用 |
| VFX SDK | 1.3（`nvidia-vfx` 0.2.0.0） | `install.sh` 从 NVIDIA 官方索引获取，不进任何 Python 环境 |
| Qt | 6.12+ | 否则改用预编译的 `full` 压缩包（自带 Qt）。⚠ 0.8.0 的 `standard` 包**不再随附 Qt 6.12.0 修复库**（构建机已是 6.12.1）；若你的发行版仍是 Qt **6.12.0**，请升级 Qt，或改用自带 Qt 的 `full` 包 |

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
