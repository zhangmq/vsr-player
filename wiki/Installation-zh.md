# 安装

> [English](Installation) · 中文

三种方式，按推荐程度排序。

## 运行要求

| 组件 | 要求 | 适用范围 |
|-----------|-------------|------------|
| GPU | NVIDIA RTX 20 系列或更新，用于 VSR；插帧的默认 VFG 后端需要 **Ada/Blackwell**（冻结的 RIFE 源码构建后端需要支持 FP16 Tensor Core 的 Ampere 及以上） | 全部 |
| Vulkan | 带 `VK_KHR_swapchain`、`VK_KHR_external_memory_fd`、`VK_KHR_external_semaphore_fd` 的硬件 Vulkan 1.4 GPU；不支持软件 Vulkan（llvmpipe/lavapipe） | 全部 |
| Driver | 570.190+、580.82+ 或 590.44+（更新的分支也接受），固定版本 VFX SDK 的要求；需 CUDA。Wayland 开箱即用 —— 现代驱动默认启用 DRM modeset | 全部 |
| VFX SDK | NVIDIA VFX SDK **1.3.1**（`nvidia-vfx` 0.2.1.0 wheel，固定版本），**可选** —— 提供 VSR、VFG **和** TrueHDR，并支持 10-bit SDR 以 RGB10A2 输入。`install.sh` 会询问是否从 NVIDIA 官方索引（`pypi.nvidia.com`）下载并校验固定 wheel，绝不装进 Python 环境；GUI/AppImage 在运行时缺失时于启动时提示，VFX 面板也提供下载入口。非交互 `install.sh` 仅在显式传 `--accept-vfx-license` 时下载。GUI 下载需要系统 CA 证书库（如 `ca-certificates`） | 全部 |
| Qt | 源码构建 6.11+；standard 压缩包 6.12+（Quick、QuickControls、Vulkan） | 源码构建 / standard 压缩包（预编译的 `full` 压缩包自带 Qt） |
| C++ 编译器 | GCC 13+（C++20） | 源码构建 |
| 构建工具 | meson、ninja、CUDA Toolkit（自动探测 `CUDA_HOME`/`CUDA_PATH`、`/opt/cuda`、`/usr/local/cuda`）、**libplacebo ≥ 7.387.0**、Vulkan ≥ 1.4.309、Wayland ≥ 1.23、ffnvcodec ≥ 11.1.5.1、glslc、xxd、**libarchive ≥ 3.4**、Qt Network 及其 TLS 插件（均为 mpv v0.42.0 或源码构建的要求）；TensorRT（`trtexec`）仅用于构建冻结的 RIFE 后端 | 源码构建 |

第三方 SDK（NvVFX 头文件/运行时、MDI 图标字体、mpv 源码）**不**随仓库打包 —— 准备 `third_party/` 的方法见
[docs/third-party-setup.md](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md)（源码构建需要这一步）。

构建辅助脚本会从环境变量和常见发行版布局探测 CUDA 与 Qt 6 路径
（`/opt/cuda`、`/usr/local/cuda`、`/usr/lib/qt6`、`/usr/lib64/qt6`），不需要手工建系统软链。
Fedora 46 自带 libplacebo 7.387.0；Fedora 45 和 Ubuntu 24.04 的发行版版本较旧，需要自行构建 7.387.0 或更新版本。
Ubuntu 24.04 的 Qt 6.4、libplacebo 6.338、Vulkan 1.3.275 和 Wayland 1.22 也都低于源码构建要求，
需要额外准备 Qt 6.11+、libplacebo 7.387+、Vulkan 1.4.309+、Wayland 1.23+；FFmpeg 6.1.1、
ffnvcodec（`libffmpeg-nvenc-dev`）、glslc 和 xxd 可由系统包提供。
源码构建还需要 Qt 私有开发头（`rhi/qrhi.h`；`qpa/qplatformwindow_p.h` 供 Wayland
idle-inhibit 模块使用）：Fedora 需 `qt6-qtbase-private-devel`，Debian/Ubuntu 需
`qt6-base-private-dev`，Arch 的 `qt6-base` 已包含。

源码构建已在 Qt 6.11.2（Ubuntu 24.04）和 Qt 6.12.1（Fedora 46 / Arch）上验证；
standard 压缩包仍要求 Qt 6.12+，因为它针对 Qt 6.12 构建。

## 方案 A（推荐）：源码构建

在自己的机器上构建：生成的二进制**天然匹配你的系统库**，系统升级后重跑同一条命令即可修好 —— 不会出现
「soname 过期 → 启动失败」那一类故障（本项目在 libcdio/libbluray 升级时真实踩过）。

```bash
git clone https://github.com/zhangmq/vsr-player && cd vsr-player
# 1) prepare third_party/ per docs/third-party-setup.md
#    (MDI font, mpv source; VFX runtime can be fetched by install.sh;
#     RIFE ONNX only for -Dfruc_backend=rife)
./scripts/build-from-source.sh
```

一条命令全包：依赖自检 → 构建 libmpv + 客户端 → 安装到 `~/.local`（无需 sudo）→ 记录依赖快照。VFX 运行时是
**可选组件**：缺失时安装器会显示 NVIDIA 许可提示，询问后才从**NVIDIA 官方索引**下载（wheel 约 0.6 GB，
解包后约 1.1 GB）。非交互安装只有在显式传 `--accept-vfx-license` 时才会下载；否则会跳过 VFX，播放器
仍正常安装。之后可以在应用里（启动提示或 VFX 面板）下载同一固定版本。加 `--no-vfx` 可跳过；
另有 `--no-install` / `--jobs N`。

安装/构建脚本的消息默认跟随系统语言，也可以用 `VSR_LANG=en` 或 `VSR_LANG=zh` 指定英文/中文。

**系统升级之后**（Qt/FFmpeg/媒体库的 soname 变化会让旧二进制失效）：

```bash
./scripts/check-deps.sh              # shows drift (build-time snapshot vs current system libs)
./scripts/build-from-source.sh       # rebuild with one command
```

### 发行版 libplacebo 过旧时自行构建

源码构建要求 **libplacebo ≥ 7.387.0**（mpv v0.42.0 的要求）。Fedora 46 已有匹配版本；
Fedora 45、Ubuntu 24.04 等发行版较旧，需要自行构建。

先按前面的要求准备好其他源码依赖（尤其是 Vulkan ≥ 1.4.309，以及 libplacebo 的着色器
编译依赖 shaderc 或 glslang、lcms2 开发包）。libplacebo 仓库使用 git 子模块，必须递归
克隆；只下载 release tarball 会缺 glad/jinja 等子模块，Meson 配置会失败：

```bash
git clone --branch v7.387.0 --recurse-submodules https://github.com/haasn/libplacebo.git
cd libplacebo
meson setup build --prefix=/usr/local --buildtype=release \
  -Ddemos=false -Dtests=false
ninja -C build
sudo ninja -C build install
sudo ldconfig
pkg-config --modversion libplacebo
```

最后一条命令应输出 ≥ 7.387.0。若 `pkg-config` 找不到，需把安装目录下的 `*.pc` 所在路径
加入 `PKG_CONFIG_PATH`（例如 `/usr/local/lib/x86_64-linux-gnu/pkgconfig`）；确认能找到后
再运行 `./scripts/build-from-source.sh`。仓库的构建/安装脚本**不自动编译 libplacebo**，
发行版没有所需版本时由用户自行安装或构建。可选 Dolby Vision 支持需要 libdovi ≥ 1.6.7；
缺少它时 libplacebo 仍可构建，但不包含 DV reshape。

## 方案 B：预编译包

适用于不想编译，或发行版缺少 FFmpeg 9.x 开发包的情况。

| | standard（薄包，约 7 MB） | full（自包含，约 86 MB） |
|---|---|---|
| 包内携带 | **薄包（约 7 MB）**：`vsr-player`、`mpv-vsr`、`libmpv.so.2`、`libdisplay-info.so.<N>`（EDID 解析）、两个 Wayland 辅助模块（`libvsr-color-feedback`、`libvsr-idle-wayland`）、`deps.manifest`（系统必须提供什么的可机读清单）、`dep-hints.sh`（按发行版给出安装指引）、`VSR-FFMPEG-MAJOR`（构建期 FFmpeg 主版本）、图标字体、翻译、许可证、桌面资源、`COMPONENTS.md` | 同样的内容 **+ 所有在发行版升级中真实出过问题的东西**：FFmpeg ×7、CUDA 运行时、Qt6（库 / 平台插件 / QML 模块）、光盘媒体栈、libplacebo 及其着色器栈、libmujs、libsndio |
| 来自系统 | **其余全部**：FFmpeg 9.x（`libav*`，精确 soname 如 `libavcodec.so.63`，由 `deps.manifest` 校验）、CUDA 驱动/运行时、Vulkan loader、Wayland/X11 客户端库、音频栈（PipeWire/Pulse/ALSA/JACK）、媒体栈（libcdio/libdvd/libbluray）、libplacebo、libass、libarchive 等，以及 **Qt ≥ 6.12** | 只保留无法携带的 ABI：glibc/C++ 运行时、NVIDIA 驱动、Vulkan loader、DRM/GBM、X11/Wayland 客户端库、音频服务器库 |
| VFX 运行时 | **从不打包**（NVIDIA 的 SLA 禁止再分发）—— 可选：`install.sh` 会询问后从 NVIDIA 索引下载，应用也可在启动时或 VFX 面板下载同一固定 wheel；或你自行放到 `~/.local/lib/vsr-player/` | 同上 |
| 适用 | 使用 FFmpeg 9.x 与 Qt ≥ 6.12 的滚动发行版（Arch/CachyOS/Fedora…） | Qt < 6.12 的发行版，或希望 Qt 自包含时 |

`standard` 按约定就是薄包：系统库留在系统里，包内提供 `deps.manifest` —— 每个必需的 soname 一行，并注明谁需要它。
`install.sh` 会校验清单，**缺东西时拒绝安装**：打印缺失的 soname、谁需要它，以及该发行版上安装它的命令
（依次问 `pacman -F` / `dnf repoquery --whatprovides` / `zypper what-provides` / `apt-file`；**只打印，绝不自动安装**）。
pacman 上给的是 `-Syu` 而不是 `-S`——部分升级会坏系统。
`full` 则反过来，携带所有在发行版升级中真实出过问题的库；只有系统 ABI（glibc、NVIDIA 驱动、Vulkan loader、
DRM/GBM、显示/音频客户端库）留在外面。`standard` 不捆 FFmpeg：二进制记录的是精确 soname（`libavcodec.so.63`），
系统必须提供这一代 ABI。**不同 major 无法桥接**：FFmpeg 给每个 major 单独的符号版本命名空间
（`LIBAVUTIL_61`），加载器会直接拒绝（`version 'LIBAVUTIL_61' not found`），装发行版自带的 `ffmpeg`
也解决不了。包里同时记录构建期主版本，安装器据此把"版本对不上"讲清楚，而不是只丢一行加载器错误：

- `lib/vsr-player/VSR-FFMPEG-MAJOR` 记录构建该包所用的 FFmpeg 主版本；安装器会与目标系统比对，不一致时告警。
- 缺失的 soname 会被明确报出（并带兼容软链兜底：用 `ldd -r` 校验，缺符号则回滚）。
- 若 `ldd` 把 `libmpv.so.2` 解析到系统 mpv 而非包内那份，属硬错误 —— 这种组合「能跑」，但会静默丢掉所有 AI 处理环节。
- `COMPONENTS.md`（打包时由产物生成）列出包内携带的内容、对系统的要求，以及每个库对 mpv 的要求。

实践中的含义：`standard` 压缩包不会因为 `pacman -Syu` 升级了某个光盘/placebo/sndio 库就挂掉，但它仍然要求
发行版相对较新（FFmpeg 与 Qt）。如果你的 FFmpeg/Qt 较旧 —— 或者希望完全不受系统媒体库影响 —— 请源码构建
（同样的权衡，只是本地编译），或者直接用预编译的 `full` 压缩包。

```bash
tar -xJf vsr-player-<ver>-linux-x86_64.tar.xz
./install.sh                         # installs to ~/.local, no sudo
```

用 `pkg-config --modversion Qt6Quick` 检查 Qt：≥ 6.12 → 用 standard；否则用预编译的 `full` 压缩包（自带 Qt）。

### AppImage（x86_64）

在项目的 Arch 构建容器中执行 `./scripts/build_appimage.sh`，产出
`build/vsr-player-<版本>-anylinux-x86_64.AppImage`。它用 quick-sharun 部署、由 uruntime 启动，
不需要 FUSE：没有 FUSE 时会自动退回 user namespace 或解包到临时目录。加可执行权限后直接运行，
无需安装、无需 root。

**命令行说明。** AppImage 运行时会把命令行中的第一个 `--` 当作它自己的分隔符消费掉。要传
mpv 选项，请写
`./vsr-player-<版本>-anylinux-x86_64.AppImage -- -- <mpv-opt ...> <video ...>`；非 AppImage
启动仍用单个 `--`。AppImage 的 `--help` 也会提示这一点。

**包内自带。** glibc 与动态加载器、gconv/NSS 模块，以及应用所需的全部用户态库：Qt 6.12.1（官方
二进制，自带 ICU 73）、FFmpeg 9.1、libplacebo 7.387、libxml2 2.15.4 与 ICU 78、libmpv 及媒体/音频栈、
Vulkan loader、Mesa 的 OpenGL/Vulkan/VA-API 用户态驱动、VA-API/VDPAU 客户端库，以及 AI 滤镜用的 CUDA
运行时（libnvrtc、其 builtins 与 libcudart）。它不使用发行版自带的 glibc、Qt、FFmpeg 或 Mesa。

**宿主提供。** 内核、内核模块与固件；NVIDIA 专有驱动（`libcuda`、NVIDIA 的 Vulkan/OpenGL/EGL 驱动、
NVDEC/NVENC 等）；显示服务器（Wayland 合成器或 X11）；音频服务器（PipeWire/PulseAudio）与其他系统
服务（D-Bus、systemd 等）。NVIDIA 机器上，驱动必须与已安装的内核模块配套。AMD/Intel 机器上，包内 Mesa
用户态驱动需要系统正常提供内核驱动与固件。这正是无法做到“单文件、零宿主要求”的那条边界：驱动和固件
与内核绑定。

**要求。** x86_64 Linux；带 `VK_KHR_external_memory_fd` / `VK_KHR_external_semaphore_fd`
的硬件 Vulkan 1.4 GPU（NVIDIA：宿主驱动；AMD/Intel：包内 Mesa + 宿主内核驱动/固件；不支持
llvmpipe/lavapipe 等软件 Vulkan）；用于应用内下载 NVIDIA VFX 的系统 CA 信任库（如
`ca-certificates`）。播放器本身不需要 NVIDIA GPU。AI 功能要求 NVIDIA Turing 或更新 GPU 与
570.190+ / 580.82+ / 590.44+ 驱动；若 Vulkan
驱动可用但 GPU/驱动不受支持，播放器仍可运行，只是 AI 功能不可用。

**构建说明。** 构建在一次性标准 Arch 容器中以 root 运行（不能用 CachyOS：其 glibc/启动文件要求
x86-64-v3，产物在较老 CPU 上无法启动）。需要 `QT_PREFIX` 下的官方 Qt 6.12.1、CUDA Toolkit、Arch
FFmpeg 9.x / libplacebo 7.387、无 LLVM 的 Mesa，以及 libdvdread 7.1.1（mpv v0.42.0 不能针对 7.1.2
编译）。细节见 `scripts/build_appimage.sh` 头部。脚本会对部署后的 AppDir 做静态检查：NEEDED 闭包
完整、不含 NVIDIA 驱动/VFX 库、glibc 组件齐全、所有 ELF 不要求高于 baseline 的 x86-64 ISA；它不会
运行应用。

AppImage 在没有 VFX 时是普通播放器。若运行时缺失、GPU/驱动满足 VFX 要求且系统有 CA 证书库，
应用会在启动时显示 **“Download NVIDIA VFX runtime?”** 对话框，**不会自动下载**。选择
**Later** 可继续使用播放器；默认在运行时仍缺失时每次启动都会再次提示，除非在弹窗中勾选
**“下一次启动不显示”**。VFX 面板始终有下载入口，从面板再次打开该弹窗即可取消勾选。
下载使用与 `install.sh` 相同的固定版本 `nvidia-vfx 0.2.1.0` wheel 与 SHA-256 校验；SDK 适用
NVIDIA 的条款，本应用不会代用户接受这些条款。GPU/驱动不受支持或缺少 CA 证书库时，对话框会
说明原因并禁用下载。安装到 `~/.local/lib/vsr-player/` 与 `~/.local/nvidia_vfx.libs/`，不需要
sudo；VFX 库本身不包含在 AppImage 中。AppImage 自带下载所需的 Qt TLS 后端；系统需提供 CA
证书与 NVIDIA 驱动。

**在没有 NVIDIA GPU 的机器上构建** —— `bash scripts/build-from-source.sh --no-rtx`（mpv 构建则用
`-Dno_rtx=true`）会完全去掉 CUDA/VFX 部分，因此二进制能在没有 N 卡的机器上启动。AI 功能从构造上就不存在；
这用于测试播放器外壳与打包检查。下限是 6.12，因为包是用 **Qt 6.12.0** 构建的，而 Qt 6 的二进制兼容性是
**单向**的（用 6.x 构建的包能在 6.x 及更新的 6.y 上运行，不能在更旧的版本上运行）。

**预编译包在没有 NVIDIA GPU 的机器上** —— 发行包不链接任何 CUDA 库：`libmpv` 在运行时解析驱动与
NVRTC（日志里的 `cuda-dyn`），因此在 AMD/Intel 机器上也能安装并启动。AI 滤镜退化为直通、画质菜单
禁用；`install.sh` 对缺少驱动只告警、不再中止安装。VFX 是可选组件，之后可在装有受支持 GPU 的
机器上从应用内安装；启动提示只在 AI 可用时出现。

**可选的 `-rife` 包已停止提供**（自 0.4.0 起）：RIFE 后端已冻结，不再以预编译包的形式分发。它仍作为
源码构建选项保留 —— `./scripts/build-from-source.sh --fruc-backend=rife`，或用
`./scripts/build_release.sh --fruc-backend=rife` 自行打包 —— 这对 Ampere 及更旧的 GPU 有意义，因为默认的
VFG 后端需要 Ada/Blackwell。

安装器还会配置**桌面集成**：应用菜单/启动器中会出现一个 **VSR Player** 条目（可固定到任务栏，可设为视频/音频
文件的默认处理程序；`.iso` 也会出现在「打开方式」的候选里——只声明能力，不会自动抢默认程序）。包内以两种形式携带应用图标 —— 可缩放 SVG 与 512 px PNG —— 安装到
`~/.local/share/icons/hicolor/{scalable,512x512}/apps/`，启动器、任务栏和文件管理器显示的就是它们。
`data/vsr-player.svg` 是唯一来源：`scripts/render-icon.sh` 由它重新生成 PNG，**About** 对话框中嵌入的也正是
这张 PNG，两者因此不会分叉。

- **VFX 运行时**（wheel 约 0.6 GB，解包约 1.1 GB）**不**打包（NVIDIA 的 SLA 禁止再分发）：`install.sh` 从
  **NVIDIA 官方索引 `pypi.nvidia.com`** 下载并解包（纯 curl，不用 pip，不改动系统），你也可以手动放到
  `~/.local/lib/vsr-player/`。
- 打包采用「显式核心集 + 自动发现的媒体栈 + **打包时闭合检查**」：任何既未打包、也不在系统白名单里的依赖都会
  让构建失败，因此坏掉的压缩包不可能静默流出。
- 两个变体都还依赖发行版的常规组件：Vulkan loader、Wayland/X11 客户端库，以及 mpv/FFmpeg 的可选依赖
  （libass、libplacebo、libmujs、liblcms2、libwebp、libopenjp2、1394 采集库等）—— 全部由闭合检查验证。

## 方案 C：手动构建（开发/调试）

1. **准备 `third_party/`** —— NvVFX SDK 头文件/运行时、MDI 图标字体、mpv 源码、CUDA 12 归档；RIFE ONNX
   资源仅 `-Dfruc_backend=rife` 需要：按
   [docs/third-party-setup.md](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md) 操作。
2. **构建并运行：**

```bash
./scripts/build_mpv.sh          # merge src/mpv overlay → third_party/mpv, build libmpv + filters
ninja -C build                  # build the Qt client
./build/src/client/vsr-player <video-or-directory>
```

注意事项 / 坑：

- **mpv 补丁机制**：`third_party/mpv` 是未改动的基线；`src/mpv/` 是 overlay（镜像 mpv 目录树，只含改动过的
  文件）。改动 `src/mpv/` 下任何内容后**必须**重跑 `./scripts/build_mpv.sh` —— `build/mpv` 是*合并后的
  副本*，只跑 `ninja` 会静默沿用旧副本。
- **`build_mpv.sh` 的输出经过 grep 过滤** —— 编译失败可能被藏起来。请确认出现了最后的 "Done" 行。
- **不要 `cd build` 之后再用 `./build/...`** —— 相对路径会失效。请留在仓库根目录，或使用绝对路径。
- **系统库升级之后**（FFmpeg、Qt、TensorRT、libcdio 等 —— pacman/apt）旧二进制会链接旧 soname 而启动失败：
  运行 `./scripts/build-from-source.sh`，或手动 `./scripts/build_mpv.sh` + `ninja -C build`。
  `./scripts/check-deps.sh` 会与构建时快照比对，告诉你是否需要重建。
- **RIFE 引擎**（冻结后端，仅源码构建）：用系统 `trtexec` 通过 `bash tests/fruc/build_rife_full_engine.sh`
  构建（动态 shape FP16，`--hardware-compat on` 以跨架构）。需要 `third_party/rife/` 下的 RIFE ONNX 资源。
- **开发安装**：`./scripts/install.sh` 也能直接从仓库检出运行（dev 模式 —— 自动拾取构建树，无需压缩包）。
  当存在过期的 `build/client-dist` 时，加 `--dev` 强制使用开发树。
- **可分发构建**：`./scripts/build_release.sh [--variant=standard|full] [--fruc-backend=vfg|rife]` ——
  release 构建 + `$ORIGIN` 相对 RPATH + 依赖收集 + 闭合检查 + 压缩包。两个变体都会分发：`--variant=standard` 是薄包，`--variant=full` 打包 Qt 与媒体栈，
  面向 Qt < 6.12 的发行版。`build_mpv.sh`/客户端构建接受 `MPV_BUILD_DIR`、
  `BUILDTYPE`、`DIST_RPATH` 环境变量覆盖（发布脚本会用到）。

## 版本兼容性

| 组件 | 约束 | 不匹配时 |
|-----------|---------|---------------|
| **VFX SDK ↔ 驱动** | 固定的 SDK（wheel 0.2.1.0）需要 Linux 驱动 570.190+、580.82+ 或 590.44+；旧驱动 + 此 VFX → VSR 加载失败 | 升级驱动，或按下文手动安装较旧的 VFX wheel |
| **RIFE 引擎 ↔ TensorRT**（冻结后端，仅源码构建） | 引擎文件内嵌构建它的确切 TRT 版本 —— 版本不匹配会导致反序列化失败（双向均已验证） | 用系统 TRT 重建引擎（`bash tests/fruc/build_rife_full_engine.sh`），或安装匹配的 TRT。VFX SDK 自带的 TRT 10 库与 RIFE 的 TRT 11 可在同一进程内共存（RTLD_LOCAL 隔离）。不适用于默认的 VFG 后端 |
| **Qt** | 源码构建与 standard 压缩包硬性要求 ≥ 6.12 | 升级系统 Qt，或改用预编译的 `full` 压缩包（自带 Qt） |
| **GPU** | VSR 需要 RTX 20+；默认的 VFG 插帧后端需要 **Ada/Blackwell**，冻结的 RIFE 源码构建后端需要 Ampere+ | 更旧的 GPU：VSR 可用，插帧不可用（直通） |
| **驱动** | VFX 需要 570+ | 升级，或锁定较旧的 VFX wheel |

### VFX SDK 版本与手动锁定

`install.sh` 与应用内下载器在缺少 VFX 时使用固定的 `nvidia-vfx` **0.2.1.0** wheel（SDK
1.3.1.0，校验 SHA-256）。两者都不会覆盖已有运行时，也不会跟随 NVIDIA 后续发布的版本；
更新固定版本是显式的项目改动。所有文件位于 `~/.local/lib/vsr-player/`，手动替换那里的
文件仍是受支持的切换方式。

```bash
# 1) list available wheels (they live on NVIDIA's index, not pypi.org)
curl -s https://pypi.nvidia.com/nvidia-vfx/ | grep -oE 'nvidia_vfx-[0-9.]+-[^"#]*\.whl' | sort -u

# 2) download a specific version's wheel (pip download only fetches; no install)
#    example: the currently pinned version
pip download --no-deps --dest /tmp/vfx nvidia-vfx==0.2.1.0 --index-url https://pypi.nvidia.com

# 3) extract into the app's lib dir + the sibling dir the VFX libs' RPATH expects
cd /tmp/vfx && unzip -o nvidia_vfx-*.whl
cp nvvfx/libs/* ~/.local/lib/vsr-player/
mkdir -p ~/.local/nvidia_vfx.libs && cp nvidia_vfx.libs/* ~/.local/nvidia_vfx.libs/
```

手动替换后如需要，补建无版本软链（见
[第三方依赖安装](https://github.com/zhangmq/vsr-player/blob/master/docs/third-party-setup.md#符号链接)；
`install.sh` 自动路径会补齐）。固定版本的 SHA-256 记录在 `scripts/install.sh`。

`wheel ≥ 0.2.0.0` 还会带上 `nvidia_vfx.libs/`（`libcudart-<hash>.so.*`）；VFX 库带
`RPATH $ORIGIN/../../nvidia_vfx.libs`，因此该目录必须落在应用 lib 目录旁边（如上），否则 VFX 链加载失败。
