# 第三方依赖安装

[English](third-party-setup-en.md) | 中文

> **版权说明**：`third_party/` 目录下的内容为版权敏感材料，**不加入源码管理**。
> 开发人员按下文说明自行准备。`.gitignore` 已排除整个目录。

## CUDA Toolkit

系统包安装：

```bash
# Arch Linux
sudo pacman -S cuda
```

头文件位于 `<CUDA_ROOT>/include/`，运行时库位于 `<CUDA_ROOT>/lib64/`（或 `lib/`）。
构建脚本依次检查 `CUDA_HOME`、`CUDA_PATH`、`CUDA_DIR`，再尝试 `/opt/cuda`、
`/usr/local/cuda` 和 `/usr`，因此 Arch 的 `/opt/cuda` 与 Fedora 默认的
`/usr/local/cuda` 都可直接使用，不需要创建 `/opt/cuda` 软链。

源码构建还要求 CUDA Toolkit 提供 `libnvrtc.so.13`（或 `libnvrtc.so`）和
`libnvrtc-builtins.so.*`；`scripts/check-deps.sh` 会检查并在缺失时直接失败。
开发构建会把探测到的 CUDA lib 目录写入 `libmpv` 的 RPATH，安装后不需要手工
设置 `LD_LIBRARY_PATH`，也不会把 CUDA 库复制到 `~/.local`。

启用 CUDA 硬解还需要 `ffnvcodec`（nv-codec-headers）≥ 11.1.5.1；Ubuntu 24.04
的包名是 `libffmpeg-nvenc-dev`，Fedora 是 `nv-codec-headers`。`--no-rtx`
构建不需要它。

## libplacebo

源码构建需要 **libplacebo ≥ 7.387.0**（mpv v0.42.0 的最低版本要求）。
用 `pkg-config --modversion libplacebo` 检查；Fedora 46 已提供匹配版本，
Fedora 45 和 Ubuntu 24.04 的发行版版本较旧（Ubuntu 24.04 为 6.338.2），需要
自行构建 7.387.0 或更新版本。

## 其他源码构建依赖

mpv v0.42.0 还要求 **Vulkan ≥ 1.4.309**、**Wayland ≥ 1.23** 和
`wayland-protocols ≥ 1.38`；客户端构建需要 `glslc`（shaderc 着色器编译器）
和 `xxd`（把 SPIR-V 转成 C 数组）。Ubuntu 24.04 自带的 Vulkan 1.3.275 和
Wayland 1.22 低于要求，需要另外安装/构建；`glslc`、`xxd` 可直接用发行版包。
`scripts/check-deps.sh` 会检查这些依赖并在缺失时给出明确报错。

客户端源码还使用 Qt 私有头：`HdrOutput.cpp` 需要 `<rhi/qrhi.h>`，可选的
Wayland idle-inhibit 模块需要 `qpa/qplatformwindow_p.h`。这些头不在公开 Qt
开发包中，需要单独安装私有开发包：

- Fedora：`qt6-qtbase-private-devel`
- Debian / Ubuntu：`qt6-base-private-dev`
- Arch / CachyOS：`qt6-base` 已包含

`scripts/check-deps.sh` 会检查 `rhi/qrhi.h`；缺少 `qpa/qplatformwindow_p.h`
时会在配置阶段跳过 Wayland idle-inhibit 模块（不阻止构建）。

## TensorRT

RIFE 引擎用系统 `trtexec` 构建（`bash tests/fruc/build_rife_full_engine.sh`）。

⚠ **用 pip wheel 装的 TensorRT（`site-packages/tensorrt_libs/`）需要显式
`LD_LIBRARY_PATH`**：那批 `libnvinfer_builder_resource_sm*.so.*` 的 SONAME 是伪造的
`do_not_link_against_nvinfer_builder_resource_smNN`（实测 `readelf -d`），`ldconfig`
只会按这个假名建索引，而 TRT 运行时是**按文件名** `dlopen` 的。放在发行版默认库目录
（如 `/usr/lib`）时能命中（加载器会回落到默认搜索路径），放在 `/usr/local/lib`、
venv 的 `site-packages/tensorrt_libs` 等非默认路径时则报：

```
createInferBuilder: Error Code 6: Unable to load library:
  libnvinfer_builder_resource_sm86.so.11.3.0
```

解法（任选）：把该目录加进 `LD_LIBRARY_PATH`；或改用发行版包的 TensorRT（本机
`pacman -S tensorrt`，装到 `/usr/lib`，无需额外配置）。

## NVIDIA Video Effects SDK (NvVFX)

VFX SDK 是 AI 超分的核心依赖。包含头文件和 NVIDIA 运行时库（VFX 引擎、cuDNN、NPP 及其 CUDA 组件）。

### 获取

**头文件**（MIT，**不随仓库分发**，开发自行准备）：

```bash
git clone https://github.com/joelvaneenwyk/nvidia-maxine-vfx
cp nvidia-maxine-vfx/nvvfx/include/nvCVImage.h      third_party/nvvfx/include/
cp nvidia-maxine-vfx/nvvfx/include/nvCVStatus.h      third_party/nvvfx/include/
cp nvidia-maxine-vfx/nvvfx/include/nvVideoEffects.h  third_party/nvvfx/include/
```

**方式 A — pip（推荐）：**

```bash
# manylinux wheel 只在 NVIDIA 官方索引；pypi.org 上 nvidia-vfx 只有数 KB 的
# sdist 占位、没有 wheel（2026-09 实测）；固定到项目验证的版本（SDK 1.3.1.0）
pip install nvidia-vfx==0.2.1.0 --extra-index-url https://pypi.nvidia.com
```

**方式 B — NGC（需 NVIDIA 账号）：**

从 [NVIDIA NGC](https://catalog.ngc.nvidia.com/orgs/nvidia/teams/maxine/collections/maxine_linux_vfx_sdk_collection_ea) 下载 Linux VFX SDK。

> **用户端分发（非开发机）**：standalone 压缩包与 AppImage **不含 VFX 运行时**。VFX
> 是可选组件，由用户直接从 NVIDIA 下载：`scripts/install.sh`（用户端）检测缺失时
> 会询问是否从 **NVIDIA 官方索引 `https://pypi.nvidia.com/nvidia-vfx/`** 下载固定版本的
> `nvidia-vfx 0.2.1.0` manylinux x86_64 wheel（先校验 SHA-256），curl 下载并提取
> `nvvfx/libs/*` 到 `~/.local/lib/vsr-player/`
> （环境纯净：不调 pip 安装、不 sudo）；wheel 库为带版本名，脚本补无版本软链
> （vsr_proc.c 按无版本名 dlopen）。应用也可在启动时（运行时缺失且 GPU/驱动预检通过）或
> VFX 面板中下载同一固定 wheel；使用相同的 NVIDIA 来源与 SHA-256 校验。AppImage 同样
> 不打包 VFX 运行时。
> 新版本不会自动跟随；升级固定版本需要显式修改安装脚本。
> 下载前脚本会显示 NVIDIA 许可提示（Software License Agreement、AI Product-Specific
> Terms、Open Model License 与第三方声明），默认不下载，只有输入 `y` 才继续；
> GUI 显示同样的提示，只在用户主动点 Download 后才下载，不代用户接受 NVIDIA 条款。
> 非交互安装只有显式传 `--accept-vfx-license` 才会下载；否则跳过 VFX，播放器仍正常
> 安装，之后可在应用内补装。GUI 下载需要系统 CA 证书库与 OpenSSL/TLS 支持；GPU/驱动
> 预检按 NVIDIA VFX 0.2.1.0 要求（Turing 及以上；Linux 驱动 570.190+、580.82+ 或
> 590.44+）。下载后
> wheel 内的许可文件会保存到 `~/.local/share/vsr-player/licenses/nvidia-vfx/`。
> 本项目不再分发该运行时；将来若要捆绑，需要单独进行许可评估。

### 安装位置

将头文件和 .so 文件放到 `third_party/nvvfx/`（不上传 git）：

```
third_party/nvvfx/
├── include/
│   ├── nvCVImage.h
│   ├── nvCVStatus.h
│   └── nvVideoEffects.h
└── lib/
    ├── libnvVFXVideoSuperRes.so
    ├── libVideoFX.so
    ├── libVideoFXLocal.so
    ├── libNVCVImage.so
    ├── libnvngxruntime.so
    ├── libnvidia-ngx-vsr.so
    ├── libnvidia-ngx-truehdr.so
    ├── libnvVFXVideoFrameGeneration.so
    ├── libnvVFXTrueHDR.so
    ├── libcudnn.so.9
    └── libnpp*.so.12 (9 个)
```

### nvidia_vfx.libs/（wheel 0.2.0.0 起必需）

wheel 里的 `libcudart-<hash>.so.12.9.79` **不在** `nvvfx/libs/` 下，而在同级的
`nvidia_vfx.libs/`。VFX 库的 RPATH 为 `$ORIGIN/../../nvidia_vfx.libs`，所以这个目录
必须与 `nvvfx/` 保持同级；扁平复制进 `nvvfx/lib/` 解析不到。

```bash
# wheel 解压后
mkdir -p third_party/nvidia_vfx.libs
cp nvidia_vfx.libs/*.so* third_party/nvidia_vfx.libs/
```

缺失时 `libVideoFXLocal.so` 加载失败 → `VSR: core libs failed`，VSR 静默直通（画面
照常播放，但没有超分）。

### 符号链接

复制 .so 后创建无版本号链接：

```bash
cd third_party/nvvfx/lib
for lib in libnvidia-ngx-vsr libnvidia-ngx-truehdr \
           libnppc libnppial libnppicc libnppidei \
           libnppif libnppig libnppim libnppist libnppitc \
           libcudnn; do
    ln -sf $(ls ${lib}.so.* | head -1) ${lib}.so
done
```

## mpv 源码

完整 mpv 源码（构建 libmpv 与 vf_vsr 用）：

```bash
git clone https://github.com/mpv-player/mpv.git third_party/mpv
git -C third_party/mpv checkout b0841e8c4d156b8403dc1876c4cbd9011eb583f3   # v0.42.0, 2026-11-05
```

**必须 checkout 到上面这个固定提交**——`src/mpv/` overlay 是**整文件副本**，不是
补丁，基座 revision 不匹配时会以晦涩的编译/链接错误出现（issue #12 缺陷 2 实测：
基座用当时的 master、领先 266 个提交，报
`struct MPOpts has no member named 'playlist_inherit_options'`、
`undefined reference to stream_info_env` / `stream_bstr_open2`）。

- `b0841e8c…` = **v0.42.0 release tag**（上一个基座是 0.41 之后 2026-07-02 的 master
  快照 `a3d4b591`；0.42 与我们之间隔了 605 个提交）。选 tag 而不是 master：0.42 之后
  master 有一套仍在进行的 vo/present_sync 展示时序重构（`vo.c`、`wayland_common.c`），
  正压在我们 `report_swap` 集成点上。
- overlay 按 0.42.0 重做过，与旧基座相比有三处结构性差异：
  1. **`video/out/placebo/ra_pl.c` 已从 overlay 移除**——我们的 `rgb10a2 →
     IMGFMT_X2BGR10` 补丁被上游采纳（0.42 还额外把 `bgr10a2` 映射到 `IMGFMT_X2RGB10`）。
  2. **私有 Vulkan 渲染参数改为 `23/24`**（`MPV_RENDER_PARAM_VULKAN_INIT_PARAMS`
     / `_VULKAN_IMAGE`）：0.42 新增的 D3D11 libmpv 后端占用了原来的 `21/22`。
     `include/mpv/render.h` 里的编号与 `src/client` 必须一致（同一份 overlay 头）。
  3. **光盘不再由我们自己展开**：0.42 让 `stream_info_bdmv_dir`（注册 `file`/`""`
     协议）在 stream 层就认领 `.iso`，交给 libbluray 当**一条盘流**打开，盘上的
     title 变成 `demux_disc` 的 editions（含合成的 `Disc Menu` edition），
     盘内菜单（HDMV/BD-J）也走这条路径。我们原来的 `parse_bluray`（把 ISO 拆成
     每 title 一条 `bd://mpls/N//dev`）和它冲突——`disc` 自己的 lavf slave 打开
     会被我们那条"让路"补丁拒掉，ISO 直接打不开。**2026-11-26 决定贴上游**：
     `parse_bluray` / `bluray_image.h` / `demux_lavf` 让路 / `demux_playlist` 的
     "本地 `bd://` 条目提升 DIRECT" 四处补丁全部撤掉——`demux_playlist.c` 现在与
     上游 v0.42.0 逐字节相同，已从 overlay 删除。本地 m3u 里的 `bd://mpls/N//dev`
     条目因此按 mpv 默认行为被拒（UNSAFE origin），这是期望现状（用户 2026-11-26 定）。
     `playlist_exts` 里的 `iso` 保留，但只为目录展开能列出盘镜像。
     客户端对应改动见 `AGENTS.md` 的「光盘」一节。
- 版本对应关系是**固定提交/tag**，不是"上游 master 开发线"。
- 自行推导别的基座时，候选提交需同时满足：① 其 `meson.build` 的源文件清单是
  overlay 版的子集（`meson.build` 变动频繁，锚点比 `options.h` 紧）②
  `options.h` / `options.c` 与 overlay 一致 ③ 能独立编译通过。
- `scripts/build_mpv.sh` 构建前会做基座预检，不匹配时打印警告（不中止——自行换基座
  是允许的）。

## 图标字体（Material Design Icons, Pictogrammers）

QML UI 图标使用 MDI 字体，运行时从 `third_party/material-icons/` 加载
（`VSR_ICON_FONT` 编译宏指定路径，见 `src/client/meson.build`）。
字体为 v7.4.47，字形位于补充平面 PUA-B（`U+F0000`–`U+F1FFF`）。

```bash
mkdir -p third_party/material-icons
# 官方 npm 包 @mdi/font（jsDelivr CDN，无需 sudo）
curl -sL -o third_party/material-icons/materialdesignicons-webfont.ttf \
  "https://cdn.jsdelivr.net/npm/@mdi/font@7.4.47/fonts/materialdesignicons-webfont.ttf"
# 校验：文件 ~1.3MB，family 名 "Material Design Icons"
# 可访问 docs/icon-cheatsheet.html 按名称检索字形与码点
```

图标选择与码点表：`docs/icon-cheatsheet.html`（本地生成，基于实际内置字体）。
官方在线目录：<https://pictogrammers.com/library/mdi/>。

## 已移除组件（不需要再准备）

- **imgui / fontawesome**：早期客户端原型用，当前 Qt Quick 客户端不再需要，已移除。
- **client-glfw / qt-test-client / test-client**：早期原型客户端，已被现行 Qt Quick 客户端取代，已移除（git 历史可追溯）。

## 许可

| 组件 | 协议 | 再分发 |
|------|------|--------|
| CUDA Toolkit | NVIDIA 专有 | 允许（Linux） |
| NvVFX 头文件 | MIT | 允许 |
| NvVFX 运行时 | NVIDIA 专有 | **不随本项目分发**；用户从 NVIDIA 获取 |
| MDI (Pictogrammers) | Apache 2.0 | 允许 |
