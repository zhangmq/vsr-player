# VSR Player

> [English](Home) · 中文

Linux 上的实时 AI 视频处理播放器，直接构建在 **NVIDIA Video Effects SDK** 之上：神经网络超分与降噪、插帧，以及一条支持 HDR10 输出与 SDR→HDR10 上变换的 10-bit HDR 通路。底层基于 **libmpv**（解复用、解码、A/V 同步、VO 全部由 mpv 负责），前端是 Qt 6 / QML，并与 mpv 共享同一个 Vulkan 设备。

> NVIDIA 驱动层的 RTX Video Super Resolution 没有 Linux 接口。Video Effects SDK 以 Linux 运行时提供同一批模型，因此本项目直接从播放器里调用它的 C API。这是一种变通做法，并非这类处理应有的位置 —— 它存在的原因只是 Linux 上没有驱动层通路。

## 功能

- **AI 超分与降噪** —— 实时 2×/3×/4×（`vf_vsr`），降噪在 scale=1 时同样可用
- **AI 插帧** —— VFX `VideoFrameGeneration` ×2/×3/×4，画质档位可热切换（`vf_vfg`）
- **端到端 10-bit / HDR** —— 整条链走 RGB10A2，HDR 内容自动输出 HDR10，SDR→HDR10 上变换需显式开启（`vf_truehdr`）
- **Dolby Vision** —— 在 CUDA、Vulkan 或软件路径上完成 reshape；旋转、单眼输出与缩略图同样保持正确
- **网络视频** —— yt-dlp 解析的视频会选不超过主屏物理短边的分辨率，优先 GPU 可硬解的编码，并在播放跟不上时自动降档
- **XR 眼镜上的 3D** —— 把 3D 视频（左右并排或上下）以 3D 模式输出到 XR 眼镜：眼镜上显示全屏画面，控件留在桌面。其余功能（蓝光 ISO、2D 输出、旋转、播放列表命名）都是围绕它做的配套工作
- **2D 输出** —— 把 3D 片源的其中一只眼当作普通全画幅画面观看，VSR 按单眼分别处理（`vf_eye`）
- **蓝光 ISO** —— `.iso` 的行为与文件夹/m3u 类似：mpv 将其展开为多个标题，播放器显示标题名与时长
- **日常播放器** —— NVDEC 解码、Vulkan 渲染、自动隐藏的 QML 界面、播放列表、循环模式、倍速预设与 0.1× 微调、截图、JSON IPC、独立的 `mpv-vsr` CLI

## 近期新增

### 0.8.3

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

### 0.8.2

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
