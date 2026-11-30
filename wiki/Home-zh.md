# VSR Player

> [English](Home) · 中文

Linux 上的实时 AI 视频处理播放器，直接构建在 **NVIDIA Video Effects SDK** 之上：神经网络超分与降噪、插帧，以及一条支持 HDR10 输出与 SDR→HDR10 上变换的 10-bit HDR 通路。底层基于 **libmpv**（解复用、解码、A/V 同步、VO 全部由 mpv 负责），前端是 Qt 6 / QML，并与 mpv 共享同一个 Vulkan 设备。

> NVIDIA 驱动层的 RTX Video Super Resolution 没有 Linux 接口。Video Effects SDK 以 Linux 运行时提供同一批模型，因此本项目直接从播放器里调用它的 C API。这是一种变通做法，并非这类处理应有的位置 —— 它存在的原因只是 Linux 上没有驱动层通路。

## 功能

- **AI 超分与降噪** —— 实时 2×/3×/4×（`vf_vsr`），降噪在 scale=1 时同样可用
- **AI 插帧** —— VFX `VideoFrameGeneration` ×2/×3/×4，画质档位可热切换（`vf_vfg`）
- **端到端 10-bit / HDR** —— 整条链走 RGB10A2，HDR 内容自动输出 HDR10，SDR→HDR10 上变换需显式开启（`vf_truehdr`）
- **XR 眼镜上的 3D** —— 把 3D 视频（左右并排或上下）以 3D 模式输出到 XR 眼镜：眼镜上显示全屏画面，控件留在桌面。其余功能（蓝光 ISO、2D 输出、旋转、播放列表命名）都是围绕它做的配套工作
- **2D 输出** —— 把 3D 片源的其中一只眼当作普通全画幅画面观看，VSR 按单眼分别处理（`vf_eye`）
- **蓝光 ISO** —— `.iso` 的行为与文件夹/m3u 类似：mpv 将其展开为多个标题，播放器显示标题名与时长
- **日常播放器** —— NVDEC 解码、Vulkan 渲染、自动隐藏的 QML 界面、播放列表、循环模式、倍速、截图、JSON IPC、独立的 `mpv-vsr` CLI

## 近期新增

### 0.8.1

- **缩略图预览改跑在独立进程里，所有源都支持** —— 本地文件、网络流、蓝光（ISO/BDMV）、DVD。预览实例崩了只丢缩略图，不再带崩播放器；网络源首次悬停先等 0.5 秒再开第二条连接，扫过进度条不会连开一堆连接，已解析的地址直接复用。尺寸按短边定（108 逻辑像素），4:3 与竖屏不再被拉成细缝；章节名底色降到 30%。
- **修复：光盘被当成「直播/线性流」** —— 判据误用了 `partially-seekable`（mpv 对所有光盘 demuxer 都报这个），现在只认 `seekable == false`。
- **修复：蓝光往回 seek 后时间跳到 26.5 小时** —— libavformat 的 33 位回绕基准只在首包设一次、seek 也不重置；蓝光 seek 现在重开 slave demuxer。不依赖光盘的复现方法：<https://gist.github.com/zhangmq/f85a7f91dc2f110df4f3be25f3c06111>
- **修复：标准包在没有 NVIDIA 驱动的机器上起不来**（`libcuda.so.1`）—— 两个库改为运行时加载，AMD/Intel 机器也能安装并播放，AI 面板自动禁用。
- **修复：DVD 菜单点不动 / 亮点错位** —— 点击坐标按真实画面区域换算，菜单按钮高亮自动选上；隐藏的播放按钮与进度条不再抢菜单的点击。
- **其它**：Dolphin 多选只起一个实例（`%U`）；`.iso` 可以在「打开方式」里选本播放器（不抢默认）；时间统一成 `h:mm:ss` / `m:ss`；只能软解时的提示不再误报「没有 CUDA」。

### 0.8.0

- **基于 mpv 0.42.0 + 上游的光盘模型** —— 一张光盘是一个播放列表条目，其标题是 mpv 的 edition（菜单里的 **Title** 面板）。0.7.x 中每个标题各列一条 `bd://` 条目的播放列表不再可用；请重新打开 ISO。
- **修复：显存持续增长，直至 AI 引擎无法再加载**（实测 13.2 GB）—— TrueHDR 以前每次尺寸变化和 seek 都重建引擎；现在改为原地换图，并在 seek 之间保留引擎。
- **修复：插帧/超分/SDR→HDR10 静默失效**（滤镜编译了却没有注册，mpv 于是丢弃整条链）；现在被拒绝的链会记录日志。
- **修复：反交错「force → auto」切换后仍然生效**，导致逐行片源仍按场率处理、×2 插帧长期超出上限。
- **画质快捷键** `Ctrl+1…4`、`Ctrl+0`、`Ctrl+Shift+1…4`、`Ctrl+Shift+0`、`Ctrl+H`，每次变更都弹出一条瞬态提示（`Ctrl+0` 不再重置字幕延迟 —— 那是 `Ctrl+Alt+Z`）。
- **OSD 拆分为 Source / Output / TrueHDR 三行**，所有 VFX 状态段都带上耗时。
- **右键菜单可隐藏 3D 区块**（Preferences → Interface），菜单高度超过窗口时**可滚动**。
- **显存不足与驱动错误改为独立的提示卡**；面向没有 NVIDIA GPU 的机器提供 `--no-rtx` 源码构建。

更早的版本见 [Releases](https://github.com/zhangmq/vsr-player/releases)。

## 截图

![播放器界面](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/player-screenshot.jpg)

**VSR 对比** —— 原始 720p，以及同一帧 4× 之后的效果：

![原始 720p 帧](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/00003_orig.jpg)
![VSR 4× 超分后的帧](https://raw.githubusercontent.com/zhangmq/vsr-player/master/docs/images/00003_vsr.jpg)

## 快速开始

**源码构建**（推荐 —— 生成的二进制与你的系统库天然匹配）：

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# prepare third_party/ first: see docs/third-party-setup.md
./scripts/build-from-source.sh
```

**预编译包** —— `standard` 是薄包：它只携带播放器、libmpv、Wayland 辅助模块、打过补丁的 Qt 库和一份依赖清单；FFmpeg、媒体栈、CUDA、libplacebo 以及 Qt ≥ 6.12 来自系统，VFX 在安装时下载：

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                 # installs into ~/.local, no sudo
```

两种方式都会安装一个 **VSR Player** 启动器条目，并可设为默认的视频/音频打开方式。

## 运行要求

| | 最低要求 | 说明 |
|---|---|---|
| GPU | RTX 20 系列 | VSR 需要 RTX 20 及以上；默认插帧后端需要 **Ada/Blackwell** |
| Driver | 570+ | Wayland 开箱即用 |
| VFX SDK | 1.3（`nvidia-vfx` 0.2.0.0） | `install.sh` 从 NVIDIA 的索引下载，绝不装进 Python 环境 |
| Qt | 6.12+ | 若发行版自带的 Qt 较旧，请构建 `full` 变体 |

## 播放

```bash
vsr-player video.mkv            # file
vsr-player ~/Videos             # directory → playlist
vsr-player                      # restores the last playlist, loads nothing until Play
```

| 按键 | 操作 |
|---|---|
| `Space` | 播放 / 暂停 |
| `←` / `→` | 快退 / 快进 5 s（按 `Shift` 为 ±10 s） |
| `↑` / `↓` | 音量 ±5 % |
| `Ctrl+←` / `Ctrl+→` | 上一个 / 下一个播放列表条目 |
| `A` / `Shift+A` | 循环切换宽高比（`16:9` → `4:3` → `2.35:1` → `no`） |
| `P` | 播放列表面板 |
| `F` | 全屏 |
| `Tab` | OSD 信息叠加层 |
| `S` | 截图 |
| `Menu` / `Shift+F10` / `F10` | 右键菜单（可用键盘导航） |
| `Ctrl+Q` | 退出 |
| `3D` 模式：`J` / `K` / `L` | 布局（SBS/TAB）· 眼序 · full/half |

其余功能都在右键菜单里 —— 轨道与网络流、字幕/音频延迟、画面处理、3D、About —— 悬停进度条还能看到缩略图。完整的选项列表、JSON IPC 命令与独立的 `mpv-vsr` CLI 见 wiki。

## 文档

- **Wiki** —— 用户指南：安装、使用、3D 与单眼输出、蓝光、故障排查
- [`docs/third-party-setup.md`](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md) —— 准备 `third_party/`
- [`docs/`](https://github.com/zhangmq/vsr-player/tree/master/docs) —— 工程记录与实测数据（HDR 通路、VFX SDK、TrueHDR、3D 转换……）

## 状态与范围

视频处理部分在其既定范围内功能已完备。其余一切 —— 窗口外观、控件布局、悬停行为、OSD 文案 —— 反映的是作者的偏好而非规格，随时可能变化；本 README 不是路线图。

开发只在单一 GPU 代际和少量测试文件上进行，因此存在毛边是正常的：这里从未出现过的崩溃、花屏或卡死，在其他组合上仍可能发生。欢迎提交 bug 报告与 pull request。仓库刻意对 agent 友好 —— AI 编码 agent 可以阅读管线、mpv 补丁 overlay 以及 `docs/` 里的设计记录，从而快速定位问题。

## 许可证

GPLv2+。本项目编译了打过补丁的 mpv 并链接 libmpv，因此分发出去的二进制是 mpv 的衍生作品，须以同一许可证分发。NVIDIA Video Effects SDK 运行时是 NVIDIA 的专有软件，不在本项目许可证的覆盖范围内。
