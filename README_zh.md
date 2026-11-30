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
- **XR 眼镜 3D 播放**（核心能力）— 3D 视频（左右或上下并排）直接在眼镜的 3D 模式下全屏播放，桌面保留控制窗口
- **2D 输出** — 只看 3D 片源的一只眼，按正常画幅满屏播放，且超分按单眼算（`vf_eye`）
- **蓝光光盘** — `.iso`（或 BDMV 目录）在播放列表里是**一条条目**；盘上的 title 在右键菜单的
  **「标题」**面板里（`Title 2 · 1:48:26`，另有合成的 `Disc menu`），默认直接进盘自己的菜单
  （偏好 → 光盘 → 打开时进入菜单）。HDMV 与 BD-J 菜单都能用方向键、Enter/Esc、鼠标、`Ctrl+M`
  （根菜单）、`Ctrl+Shift+M`（弹出菜单）操作。BD-J 菜单需要 Java 运行时 + libbluray 的 BD-J jar，
  能做什么/不能做什么见 [wiki](https://github.com/zhangmq/vsr-player/wiki/Blu-ray-and-Playlists)。
  3D 蓝光（MVC）不在支持范围，需先离线转 SBS
- **进度条悬停缩略图** — 悬停进度条即预览该时间点的画面，带时间与章节名；本地文件、网络流、蓝光与 DVD 都支持
- **日常播放** — NVDEC 硬解、Vulkan 渲染、自动隐藏 QML UI、播放列表、轨道与延迟控制、循环、倍速、截图、JSON IPC、独立 `mpv-vsr` CLI

## 处理链

```
demux → decode → [deint] → [hwup] → [eye] → [rot]
      → [vsr] → [truehdr] → [vfg] → VO (libmpv) → Qt 场景图
```

方括号里是本项目自己的滤镜，其余全部交给 mpv。顺序是**成本决策**而非口味问题：软解帧在链路最前端一次性上传到 CUDA；超分按**每源帧**只算一次，作用在小画面上；插帧放在最后，作用在已完成画面——排在插帧之后的任何一步都要按 ×2/×3/×4 计费。

## 最近新增

**0.8.1**

- **缩略图预览改跑在独立进程里，所有源都支持** —— 本地文件、网络流、蓝光（ISO/BDMV）、DVD。
  预览实例崩了只丢缩略图，不会再带崩播放器；网络源首次悬停先等 0.5 秒再开第二条连接，扫过
  进度条不会连开一堆连接，已解析的地址直接复用。尺寸按短边定（108 逻辑像素），4:3 与竖屏不再
  被拉成细缝；章节名底色降到 30%。
- **修复：光盘被当成"直播/线性流"** —— 判据误用了 `partially-seekable`（mpv 对所有光盘 demuxer
  都报这个），现在只认 `seekable == false`。
- **修复：蓝光往回 seek 后时间跳到 26.5 小时** —— libavformat 的 33 位回绕基准只在首包设一次、
  seek 也不重置；蓝光 seek 现在重开 slave demuxer。不依赖光盘的复现方法：
  <https://gist.github.com/zhangmq/f85a7f91dc2f110df4f3be25f3c06111>
- **修复：标准包在没有 NVIDIA 驱动的机器上起不来**（`libcuda.so.1`）—— 两个库改为运行时加载，
  AMD/Intel 机器也能安装并播放，AI 面板自动禁用。
- **修复：DVD 菜单点不动 / 亮点错位** —— 点击坐标按真实画面区域换算，菜单按钮高亮自动选上；
  隐藏的播放按钮与进度条不再抢菜单的点击。
- **其它**：Dolphin 多选只起一个实例（`%U`）；`.iso` 可以在"打开方式"里选本播放器（不抢默认）；
  时间统一成 `h:mm:ss` / `m:ss`；只能软解时的提示不再误报"没有 CUDA"。

**0.8.0**

- **基座升级到 mpv 0.42.0，光盘改用上游的 title 模型** —— 一张盘在播放列表里只占**一条**条目，
  盘上的 title 变成菜单里的「标题」面板（也就是 mpv 的 edition），支持盘内导航菜单。
  ⚠ 升级提示：0.7.x 那种"按 title 拆成多条 `bd://` 条目"的播放列表不再工作，重新打开 ISO 即可。
- **修复：长时间使用后显存被吃光**（实测累计到 **13.2 GB**，最后 AI 引擎建不起来、静默直通）——
  根因是 TrueHDR 在画面尺寸变化 / 每次 seek 时重建引擎，显存只增不减。现在尺寸变化走热换图、
  seek 保留引擎：8 次全屏来回 4258→4262 MiB（平），20 次 seek 1221→1205 MiB。
- **修复：插帧、超分、SDR→HDR10 全部失效** —— 一次构建改动让所有 VFX 滤镜变成"编译进去了但没注册"，
  mpv 把整条滤镜链丢掉，播放器却照常播放。现在滤镜正常注册，且滤镜链被拒时会打错误日志，不再静默。
- **修复：反交错的「强制 → 自动」不撤销** —— 逐行片被强制反交错后再切回自动，画面仍按场率走，
  30fps×2 因此永远撞上 60fps 上限、插帧一直直通。
- **画质快捷键** —— `Ctrl+1/2/3/4` = 超分 关/2×/3×/4×、`Ctrl+0` = 自动；`Ctrl+Shift+1/2/3/4` =
  插帧 关/2×/3×/4×、`Ctrl+Shift+0` = 插帧输出上限循环（48/60/120）；`Ctrl+H` = SDR→HDR10 开关。
  每次切换在画面底部弹出提示（3D 下左右眼各一份）。
  ⚠ **`Ctrl+0` 原来是"字幕延迟归零"，现在改到 `Ctrl+Alt+Z`**。
- **OSD 重新分工** —— `源` 行带内容侧 HDR 状态（内容峰值 / 是否上变换）、`输出` 行带真实输出模式
  （`HDR10 · BT.2020/PQ · display 380nit`）、新增 `TrueHDR` 行；`超分`/`插帧`/`TrueHDR` 三行的状态段
  一律带耗时（`mode=active cost=…`），关闭时只显示 `off`。
- **右键菜单可精简、可滚动** —— 偏好 → 界面 新增「显示 3D 菜单」；菜单比窗口高时上下滚动
  （▲/▼，滚轮与键盘都能用），不再被窗口裁掉；滑块旋钮在 Basic 样式下不再偏移。
- **显存不足 / 驱动错误有明确提示** —— 直接停止播放并显示卡片：显存不足会给出两个可能原因
  （VFX 参数过高 / 应用显存泄漏），驱动错误给出日志指路，不再静默直通。
- **无 NVIDIA 显卡的构建** —— 源码构建支持 `--no-rtx`（`-Dno_rtx=true`）：不编译 CUDA/VFX 部分，
  可在没有 N 卡的机器上启动播放（AI 相关功能不可用），用于测试与打包验证。

更早的版本见 [Releases](https://github.com/zhangmq/vsr-player/releases)。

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
