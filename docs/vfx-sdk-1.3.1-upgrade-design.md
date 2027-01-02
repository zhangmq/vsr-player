# VFX SDK 1.3.1（nvidia-vfx 0.2.1.0）升级实现方案

> 状态：已实现并验证（2026-12-30）；验证记录见 §4.5。
> 基线：`master` @ `08216f6`（PR #115 已合并）；分支：`feat/vfx-0.2.1.0`。
> 关联：`docs/vfx-sdk-1.3-investigation.md`（0.2.0.0 调研）、
> `docs/vfx-truehdr-investigation.md`、`docs/hdr-pipeline-investigation.md`。

## 0. 决策摘要

- **默认锁定** `nvidia-vfx 0.2.1.0`（内部 VFX SDK 1.3.1.0）。安装器不再选择
  NVIDIA 索引上的最新版；后续升级通过显式 PR 更新版本号（以及下面的下载指纹）。
- **不做纯兼容升级**。本次必须接入 TrueHDR 的 **RGB10A2 输入**。
- **8-bit 源走 10-bit RGB 中间链路**：VSR/VFG 的引擎一律使用 RGB10A2（YUV 由
  `yuv_to_rgba out=10`，8-bit RGB 由 `NvCVImage_Transfer` 提升）；TrueHDR 的 YUV
  输入（含 8-bit 源）在 1.3.1 上直接转成 RGB10A2，旧 SDK 回退 RGBA8。实测最终
  8-bit 输出误差明显降低（§3.2.1/§4.5）。最终 SDR 显示仍是 8-bit；TrueHDR 的
  RGBA8（8-bit RGB 源）直入保持原路径（源精度已确定，无中间转换）。
- **不接入 TrueHDR 的 RGBA_F16 / scRGB 输出**：调研结论是它对本项目当前播放场景
  没有实际收益，详见 §2。
- 保留旧 runtime 的安全回退：0.2.0.0（SDK 1.3.0.0）仍能按旧 8-bit TrueHDR 路径工作；
  10-bit 输入只在检测到 1.3.1.0 及以上时启用。
- 不自动替换用户已有的 VFX 运行时，也不改变现有安装位置/许可确认流程。已有用户
  要拿到 10-bit TrueHDR 输入，需要重新安装锁定的运行时（见 §3.1）。
- UI、API、滤镜链顺序、TrueHDR 参数与输出格式（HDR10 / RGB10A2）均不变。

## 1. 背景与已确认事实

### 1.1 版本与 wheel

| 项目 | 当前文档/现状 | 本次目标 |
|---|---|---|
| wheel | `nvidia-vfx 0.2.0.0` | `nvidia-vfx 0.2.1.0` |
| 内部 SDK | 1.3.0.0 | **1.3.1.0** |
| 发布时间 | — | 2026-12-02 |
| Linux 驱动要求 | 570.190+ / 580.82+ / 590.44+ | **未变** |

证据来自 `build/scratch/vfx-021/` 中的真实 wheel 以及其 `METADATA`
（`oldmeta/METADATA` → `newmeta/METADATA`）。当前 NVIDIA 索引最新版本确实已是
0.2.1.0；而 `scripts/install.sh` 的“按索引 `sort -V | tail -1`”逻辑在该索引下
**会选到 0.2.1.0**。这造成“实际可能装到 0.2.1.0，仓库文档/安装摘要仍写
0.2.0.0/SDK 1.3”的漂移。

已比较 wheel 内容：

- 目录结构和原生库文件名集合**未变**：仍是 `nvvfx/libs/*`、
  `nvidia_vfx.libs/libcudart-*.so.*`，无新增/改名原生库。
- 20 个原生库中 8 个内容变化：
  `libNVCVImage`、`libVideoFX`、`libVideoFXLocal`、`libnvVFXVideoSuperRes`、
  `libnvVFXVideoFrameGeneration`、`libnvVFXTrueHDR`、
  `libnvidia-ngx-vsr.so.1.8.3`、`libnvidia-ngx-truehdr.so.1.2.3`。
- `libcudart`、`libcudnn`、9 个 NPP 库、`libnvngxruntime` 内容未变。
- wheel 的 Python 侧变化（DLPack 输出、JAX 下的 cuDNN 加载修复等）**不适用**
  于本项目：我们直接加载原生库，不使用它的 Python 绑定。

目标下载产物为：

- 文件：`nvidia_vfx-0.2.1.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl`
- NVIDIA 索引给出的 SHA-256：`ade6f9191d43cf9d94d9e950cc11e38c3a790788f85b4565df8ceb578baf37e8`

### 1.2 TrueHDR 在 1.3.1 中的输入/输出

NVIDIA 1.3.1 文档和新的 `libnvVFXTrueHDR.so` 字符串都表明：

- TrueHDR **没有**选择输入/输出格式的参数；它从
  `SrcImage0` / `DstImage0` 两个 `NvCVImage` 的 pixelFormat/componentType
  自动判断格式。
- 输入支持：
  - `NVCV_RGBA` + `NVCV_U8`（8-bit，当前路径）；
  - `NVCV_RGB10A2` + `NVCV_P32`（10-bit，本次要接）。
- 输出支持：
  - `NVCV_RGB10A2` + `NVCV_P32`（默认，HDR10 PQ/BT.2020，当前路径）；
  - `NVCV_RGBA` + `NVCV_F16`（scRGB 线性 FP16，不接入，见 §2）。
- 输入仍要求全范围、Rec.709/D65、gamma 2.2 的 SDR 画面；HDR 内容继续直通
  （现有 `pl_color_space_is_hdr()` 判定不变）。

另外，原生 `libVideoFX.so`（0.2.0.0 与 0.2.1.0 都有）导出
`NvVFX_GetVersion(unsigned int *version)`，返回
`(major << 24) | (minor << 16) | (release << 8) | build`。本项目加载器目前
没有加载这个符号；本次可以借此对 10-bit 输入做运行时能力判断。

### 1.3 当前代码路径（改造前现状；本次改动见 §3.2.1）

- 默认 VFG 链路（`src/client/PlayerViewModel.cpp:vfOption`）：
  `hwup → eye → rot → vsr → truehdr → vfg → VO`。TrueHDR 位于 VSR 之后、
  VFG 之前；`--fruc-order pre` 不插入 TrueHDR。
- `src/mpv/video/filter/vf_truehdr.c` 当前：
  - 输入判定：YUV（VSR 直通/关闭时的解码帧）、`RGBA8`、`X2BGR10`/`X2RGB10`；
  - 引擎输入 `in_img` **始终**是 `NVCV_RGBA` + `NVCV_U8`；
  - YUV 经 `yuv_to_rgba_init(..., VFX_BITS_8)` 转成 RGBA8；
  - 10-bit `X2BGR10` 先复制到 `in10_img`（`NVCV_RGB10A2/P32`），再用
    `NvCVImage_Transfer` 降成 RGBA8 后送引擎；
  - 引擎输出 `out_img` 为 `NVCV_RGB10A2/P32`，最终帧 `hw_subfmt=X2BGR10`，
    色彩参数标成 HDR10（BT.2020/PQ）；
  - 10-bit SDR 源目前因此被人为降成 8-bit 后才做 SDR→HDR10。
- `vf_vfg` 在下游，支持且只支持 8-bit（RGBA/U8）或 10-bit
  （RGB10A2/P32）输入；没有 F16 输入路径。
- 客户端 HDR 输出策略（`src/client/HdrOutput.cpp`）：
  - `reevaluate()` 只会选 `Hdr10` 或 `Sdr`；`probeSwapchain()` 里的
    `caps.preferred` 虽然会按 “HDR10 → scRGB → SDR” 记录，但**没有被用于策略选择**。
  - `Mode::ScRgb`（`R16G16B16A16_SFLOAT` 交换链 / render target）只存在于
    格式映射和探测中；`main.cpp` 的 `updateMpvTarget` 对所有非 Hdr10 模式都
    调用 `setHdrTarget(false)`（SDR 目标）。
  - 当前真正工作的 HDR 上屏路径是 HDR10：mpv `target-trc=pq` / `target-prim=bt.2020`，
    10-bit `A2B10G10R10` 交换链。
- 安装器当前版本显示硬编码为 `1.3+ (0.2.0.0)`，且没有记录已安装 wheel 版本的
  文件；`gen-components.sh` 也硬编码当前版本 `0.2.0.0 = SDK 1.3+`。
- `wiki/Installation*.md` 中“列出可用 wheel”的命令按 `py3-none-manylinux`
  过滤，而 NVIDIA 实际发布 `cp310`/`cp311`/`cp312-abi3` 命名；该命令目前匹配为 0。

## 2. RGBA_F16 输出调研结论

### 2.1 它是什么

TrueHDR 1.3.1 可输出 scRGB 线性 FP16 RGBA（Rec.709/D65，`1.0` 约等于 80 nit，
HDR 峰值按 `luminance / 80` 扩展）。这适合：

- 直接把 HDR 画面交给使用线性 FP16/scRGB 的合成器或 shader 管线；
- 需要在 16-bit float 线性空间继续做处理，而不是先量化到 10-bit PQ；
- 未来的 scRGB HDR 桌面/窗口输出路径。

### 2.2 为什么当前播放场景用不上

1. **下游 VFG 不接 F16**：默认链在 TrueHDR 后面就是 VFG。VFG 的输入/输出只支持
   `NVCV_RGBA/U8` 或 `NVCV_RGB10A2/P32`；F16 会迫使中间增加一次转换（并损失
   F16 的意义）或关闭插帧（功能退化）。
2. **当前 HDR 上屏只有 HDR10**：客户端真正的 HDR 路径是 HDR10 10-bit PQ/BT.2020
   （swapchain `A2B10G10R10_UNORM_PACK32`），`scRGB` 只有探测/格式映射，
   `reevaluate()` 不会选择它；非 Hdr10 模式还会把 mpv 配置成 SDR target。
3. **最终输出仍是 10-bit**：就算用 F16 穿过 TrueHDR，要上当前 HDR10 屏幕仍要
   转换回 10-bit PQ；不会增加最终显示的位深，只会增加一次转换和中间显存。
4. **播放器没有 F16 后处理链**：`hwup → vsr → truehdr → vfg` 以及 VO/合成器
   都是围绕 `RGBA8`/`X2BGR10` 建立的。

### 2.3 结论

**不接入 TrueHDR 的 RGBA_F16 输出，不为此改管线。** 如未来实现真正的
scRGB HDR 上屏路径，或引入全链路 16-bit float 后处理，再重新评估这一能力
（届时 TrueHDR 的 F16 输出会是自然选项）。在此之前它只记录在方案/调研中，
不产生代码路径，也不影响播放画质。

## 3. 实现设计

### 3.1 安装器锁定 0.2.1.0

改动集中在 `scripts/install.sh`（及其在发布 tarball 中的副本）：

1. **常量**：在脚本顶部定义固定版本与指纹（单一事实源），例如
   `VFX_WHEEL_VERSION="0.2.1.0"`、`VFX_WHEEL_FILE`（上面的完整文件名）、
   `VFX_WHEEL_SHA256`（上面的 SHA-256）。
2. **选择逻辑**：从 NVIDIA 索引只接受与固定版本/文件名匹配的 manylinux
   x86_64 wheel；找不到就**明确失败**，不再 `sort -V | tail -1` 选择最新版。
   `pypi.org` 兜底路径也必须限定同一版本，否则不采用。
3. **完整性**：下载后按固定的 SHA-256 校验；不匹配/不完整直接失败。索引里
   的 `#sha256` 应与脚本常量一致（开发时可核对）。
4. **版本记录**：提取后在 `$LIB_DIR` 写入 `VSR-VFX-WHEEL`（内容为 wheel 版本
   `0.2.1.0`）。安装摘要按固定常量显示 `1.3.1.0 (wheel 0.2.1.0)`；缺少标记
   的旧安装/手动安装显示“版本未记录”，不再显示假的 `0.2.0.0`。
   `--no-vfx` 清理时同步删除该标记。
5. **不自动替换已有 runtime**：保持当前“已有 VFX 库就跳过下载”的行为。
   本变更只保证**新装 / 缺 VFX 时**安装锁定的 0.2.1.0；已有 0.2.0.0
   安装不会被静默覆盖。要拿到 10-bit TrueHDR，用户需按文档重新安装/替换
   VFX 文件（文档给出步骤）。
6. **不改许可流程**：PR #115 加入的 NVIDIA 许可提示、`--accept-vfx-license`、
   `--no-vfx` 和许可证文本保存继续保持；只把下载目标锁定为 0.2.1.0，并在提示
   中表述固定版本（若 #115 先合并，按合并后的结构接线）。许可文本仍从 wheel
   提取到现有目录。
7. **未来升级**：升版本就是一次 PR：更新常量/文件名/SHA-256、重新验证、更新
   文档。明确不做自动检测新版本、不做安装时自动升级。

### 3.2 TrueHDR 接入 RGB10A2 输入

#### 输入位深选择

- **YUV 输入**（VSR 直通/关闭时）：源位深分类仍用 `vfx_bits_from_imgfmt(subfmt)`
  （日志/兼容口径）；TrueHDR 的 YUV 转换目标位深统一为 10-bit（含 8-bit 源，受
  SDK ≥ 1.3.1 门控，见下条与 §3.2.1）。`desc.bpp[0]` 仍只作为 `yuv_to_rgba_init()`
  的输入位宽参数（实测 8-bit 为 8、P010 为 16）；不能用 `bpp[0] > 1` 判断 10-bit。
  `yuv_to_rgba` 已支持 10-bit 输出，不需要新 kernel。
- **已经是 RGB 的输入**：`X2BGR10` 直接按 `RGB10A2` 使用；
  `X2RGB10` 的 R/B 位序与 `NVCV_RGB10A2` 不同，不属于本方案要接的直通路径
  （当前链路只产出 `X2BGR10`；该输入按不支持处理并直通/告警，不能误当 RGB10A2）。
- **TrueHDR 输入位深**：YUV 输入（含 8-bit 源）在 SDK ≥ 1.3.1 时直接转成
  RGB10A2（`yuv_to_rgba out=10`）；旧 SDK/取不到版本回退 RGBA8。`X2BGR10` 为
  10-bit 输入（旧 SDK 走 `NvCVImage_Transfer` 回退）。`RGBA8`（8-bit RGB 源）
  保持 8-bit——它已经是精确的 8-bit RGB，没有中间 RGB 转换可丢精度；引擎输出
  仍固定 RGB10A2。
- **版本门控**：加载 `NvVFX_GetVersion`（`libVideoFX.so`）；
  仅当版本 ≥ 1.3.1.0（`0x01030100`）时允许 TrueHDR 10-bit 输入。
  旧 runtime 或无该符号时退回现有 RGBA8 输入。若版本满足但引擎仍失败，
  沿用现有失败策略（直通/告警），不把未知失败掩成“再试 8-bit”。

#### 代码改动点

- `src/mpv/video/filter/vfx_loader.{h,c}`：
  - 增加 `PFN_NvVFX_GetVersion` 类型与可选 dlsym（`NvVFX_GetVersion` 由
    `libVideoFX.so` 导出）；
  - 暴露 `vfx_sdk_version()`（失败/缺失返回 0）；启动日志增加 `sdk=x.y.z.w`。
- `src/mpv/video/filter/vf_truehdr.c`：
  - `vf_truehdr_create()` 读取 `vfx_sdk_version()`，设置
    `sdk_rgb10_ok = version >= 0x01030100`；
  - 依据当前帧计算 `src_bits` / `in_bits`：YUV 用 `vfx_bits_from_imgfmt(subfmt)`，
    `X2BGR10` 为 10-bit，`RGBA` 为 8-bit；SDK 不支持 10-bit 时 `in_bits` 回退 8
    并只告警一次；
  - 引擎创建时按 `in_bits` 分配 `in_img`（`NVCV_RGBA/U8` 或
    `NVCV_RGB10A2/P32`），输出仍固定 `RGB10A2/P32`；输入位深变化视为
    Load-time 变化并重建引擎，`engine_resize` 在输入位深不变时按同格式重分配；
  - `ensure_yuv_converter()` 的 `out_bits` 随 `in_bits` 变为 8/10；
  - 10-bit `X2BGR10` 帧直接 D2D 复制进 `in_img`（RGB10A2/P32），8-bit `RGBA`
    路径保持原样；
  - **旧 SDK 回退**：源为 10-bit 且 SDK < 1.3.1 时，保留原有 `in10_img` +
    `NvCVImage_Transfer` 路径把 `X2BGR10` 降为 RGBA8；`in10_img` 只用于此回退，
    0.2.1.0 正常路径不分配/不使用；
  - `ensure_cuda`、`f_destroy`、`engine_destroy` 中的 `in10_img` 释放逻辑保留
    （回退路径需要）；`X2RGB10` 明确拒绝；
  - 格式日志显示 `src=N-bit, input=N-bit`，`engine ready` 显示 `input=N-bit`；
  - 更新头注释中“TrueHDR 只吃 RGBA8”的旧约束。
- 不改 TrueHDR 参数（Luminance/Contrast/Saturation/MiddleGray/DebandingOff）、
  UI、RPC、OSD 与客户端 HDR 策略；VFG 的位深选择见 §3.2.1。
- 不需要额外的 TrueHDR 格式选择 `NvVFX_SetU32` 参数：1.3.1 文档说明它从
  `SrcImage0`/`DstImage0` 的 `NvCVImage` 格式自动识别。

#### 兼容与边界

- 0.2.0.0 runtime：由版本门控选回 8-bit 路径；10-bit SDR 仍可上变换，
  只是保持旧的量化行为。
- 8-bit YUV 源：直入 TrueHDR 在 1.3.1 上转为 10-bit 输入，旧 runtime 回退
  RGBA8；8-bit RGB 源（RGBA8）保持 RGBA8；经 VSR/VFG 后为 10-bit 输入（§3.2.1）。
- HDR 内容：继续由滤镜自身按 transfer 直通，不进入上变换。
- 10-bit SDR、8-bit SDR、HDR 片源之间的切换会触发引擎重建；按现有
  `f_reset`/重试语义处理，不在每帧失败后反复 Load。
- 输入尺寸/位深/颜色矩阵只是沿现有上游状态传播；不增加新的色彩推断逻辑。
- 继续使用阻塞 CUDA stream（VFX 内部调用语义要求），不改同步策略。

### 3.2.1 8-bit 源的 10-bit RGB 中间链路（VSR/VFG 与 TrueHDR）

- **问题**：`yuv_to_rgba` 的颜色转换、VSR 的超分/VFG 的插帧都会产生落在 8-bit
  网格之间的值；8-bit 链路在每个滤镜边界把这些值舍入到 8-bit，下一级和最终
  dither 无法恢复分数部分。最终 SDR 显示虽然仍是 8-bit，mpv 的最终 dither 可以
  表达 10-bit 输入的分数部分，所以中间容器位深会直接影响最终 8-bit 输出。
- **策略**：
  - **VSR/VFG**：CUDA 输入一律使用 10-bit RGB 引擎（`VFX_BITS_10`）。YUV 输入
    （8/10-bit）由 `yuv_to_rgba out=10` 转成 RGB10A2；8-bit RGB（RGBA/BGRA）由
    `NvCVImage_Transfer` 提升（映射 `round(v*1023/255)`，8-bit 值往返无损）；
    10-bit RGB（X2BGR10）直接拷贝。
  - **TrueHDR**：YUV 输入（含 8-bit）在 SDK ≥ 1.3.1 时转成 RGB10A2，旧 SDK 回退
    RGBA8；8-bit RGB（RGBA8）直入保持 RGBA8（§3.2）——源已是精确 RGB8，没有
    中间 RGB 转换可丢精度，引擎输出仍固定 10-bit。
- **判断口径**：位深按输入帧的 `subfmt`/已有精度决定，不按 TrueHDR 在链上的位置；
  “直入”只描述该帧未经过上游提升。RGBA8 输入意味着帧内只有 8-bit 值（8-bit RGB
  源或 RIFE 的 8-bit 输出），不存在可被 TrueHDR 进一步量化的中间 RGB 精度。
- **代码改动点**：`vfx_loader.{h,c}` 增加 `vfx_rgb8_to_rgb10()`（封装
  `NvCVImage_Transfer`）；`vf_vsr.c`/`vf_vfg.c` 把引擎位深固定为 10-bit，并把
  8-bit RGB 输入提升到 RGB10A2；`vf_truehdr.c` 对 YUV 输入请求 10-bit（受既有
  1.3.1 版本门控），RGBA8 直入保持原路径。
- **验证**：`build/scratch/precision/RESULTS.md`（12 个平场 patch，静态 30 帧，最终
  8-bit `rtImage`，无损 FFV1，`kwin_wayland --virtual` 离屏）。相对精确 BT.709
  转换：无滤镜 A/B RMS 0.098 vs 0.100 LSB（无差异）；VFG 0.324 → 0.090；VSR
  0.867 → 0.299；VSR+VFG 0.875 → 0.300。YUV→RGB 内核：out=8 RMS 0.236 / max
  0.500 LSB，out=10 RMS 0.059 / max 0.125；8-bit 输入与 ×4 16-bit 存储输入在
  out=10 下逐像素相同（0 差异）。新实现用真实 8-bit 源复跑得到相同数值；SDK
  1.3.0.0 与 1.3.1.0 数值一致。
  - TrueHDR 直入 8-bit YUV：1.3.1.0 日志 `input=10-bit`，1.3.0.0 按版本门控
    回退 `input=8-bit`；8-bit RGB（RGBA8）直入保持 8-bit。
  - RGB8→RGB10A2 转换探针：`NvCVImage_Transfer` 在 `RGBA8`/`BGRA8` 源上映射
    `v8 → round(v8*1023/255)`（128→514、255→1023），BGRA 通道顺序正确；
    `lavfi=[format=rgba,hwupload_cuda]` → VFG/VSR 新构建初始化为 `bits=10`、
    输出 `cuda[x2bgr10]`（旧构建为 `bits=8`）；竖屏 RGB8 VFG rotate 输出与
    不旋转逐像素一致（PSNR inf）。
- **代价与追加实测**：中间帧仍为 4 字节/像素（RGBA8 与 RGB10A2 相同）；8-bit RGB
  输入多一次 GPU 转换。严格吞吐 A/B（§4.5）未测到回退；渐变/fade/真实素材视觉、
  RGB8 最终 8-bit 精度和 Ubuntu/Fedora 容器重跑已完成（§4.5）。仍未单独覆盖：
  极端色带素材、真实桌面/HDR 验收。

### 3.3 文档、打包与长期记录

实现完成时同步修改：

- 版本声明（当前为 0.2.0.0/SDK 1.3）：
  `README.md`、`README_zh.md`、`wiki/Home*.md`、`wiki/Installation*.md`、
  `scripts/gen-components.sh`、`scripts/build_release.sh` 的相关文案、
  `scripts/build-from-source.sh` 的前置说明。
  `0.2.0.0` 只保留在历史/最小版本说明里。
- 开发/第三方文档：`docs/third-party-setup.md`（以及 PR #115 合并后的
  `docs/third-party-setup-en.md`）把开发安装示例固定到 `nvidia-vfx==0.2.1.0`。
- `wiki/Installation*.md`：
  - 改正 wheel 列举命令的过滤模式（`cp312-abi3` 等）；
  - 更新“安装器不锁定版本”的说明为“默认固定 0.2.1.0，升级需 PR”；
  - 手动替换/升级 VFX 的步骤继续可用。
- `docs/vfx-sdk-1.3-investigation.md`：补充 0.2.1.0 / 1.3.1.0 的事实和
  TrueHDR 输入变化；历史 0.2.0.0 数据不改写。
- `docs/vfx-truehdr-investigation.md`：更新输入格式/8-bit 量化相关描述。
- `AGENTS.md`（实现后用长期事实记录）：锁定版本策略、TrueHDR RGB10A2 输入、
  F16 当前不用的结论、版本查询接口。
- `scripts/install.sh`：版本标记和摘要显示的文档/帮助同步。
- 若本次进入发布：按项目规则写中英文 release notes，并重建发布 tarball
  （VFX 仍不随包分发，但安装器、COMPONENTS/README 文案需要更新）。
- `scripts/build_release.sh` 当前从 pip 缓存取第一个 `nvidia_vfx*.whl` 的
  许可证。实现时核对 0.2.1.0 的许可证文件并与旧版比较；若清单/内容有变化，
  固定使用匹配版本 wheel 的许可文本，避免误取旧版本。

### 3.4 分支与交付

- 当前分支：`feat/vfx-0.2.1.0`，基线 `master` @ `08216f6`（PR #115 已合并）。
- 实现已完成，随本分支提交 PR 审核；不自动合并。

## 4. 验证计划与执行结果

> §4.1–§4.4 保留原计划条目；2026-12-30 的实际执行结果见 §4.5。宿主机为
> RTX 5060 Ti（驱动 620.85.02）；Ubuntu 24.04 / Fedora 46 容器重跑已完成，真实桌面/HDR
> 手工验收仍未覆盖。

### 4.1 兼容性 / ABI 预检

- 从 `build/scratch/vfx-021/` 的真实 wheel 解包到隔离目录，备份现有
  0.2.0.0 库；不先覆盖开发/用户安装。
- 对比必需导出符号（`NvVFX_CreateEffect`、`DestroyEffect`、`SetU32`、
  `SetImage`、`GetImage`、`SetCudaStream`、`Load`、`Run`、`NvCVImage_*`、
  `NvVFX_GetVersion`）、SONAME/NEEDED/RPATH 及 `NvCVImage` 布局常量。
- 用最小探针确认：
  - 1.3.1 的 TrueHDR 可接收 `NVCV_RGB10A2 + NVCV_P32`；
  - 0.2.0.0 的 TrueHDR 在同样输入下被版本门控跳过；
  - 8-bit 输入路径与当前行为一致；
  - 不新增运行时依赖，无未解析库。

### 4.2 功能回归

- 环境：宿主 RTX 机器 + Ubuntu 24.04 / Fedora 46 容器（沿用已有 headless
  Weston + 截图/像素对照流程）。
- 引擎组合：
  - VSR 8-bit/10-bit；
  - VFG 8-bit/10-bit；
  - TrueHDR 8-bit 输入与 10-bit 输入；
  - 默认 `hwup → vsr → truehdr → vfg → VO` 组合链；
  - HDR 内容 TrueHDR 直通；
  - `--fruc-order pre` 下 TrueHDR 不入链的行为不变。
- 10-bit 输入验收：
  - 10-bit SDR 源（本地/生成素材，不纳入仓库）在日志中显示 TrueHDR 使用
    RGB10A2 输入（而不是先落 RGBA8），且 `truehdr-status` 为 `mode=active`；
  - 与强制 8-bit 路径（临时诊断开关或旧构建）做画面对照，确认量化改善方向
    正确，记录成本和输出；不要预设“肉眼一定可见”。
  - 8-bit YUV 源直入 TrueHDR：1.3.1 显示 10-bit 输入，1.3.0 回退 8-bit；8-bit
    RGB 源（RGBA8）保持 8-bit 输入；经 VSR/VFG 后显示 10-bit 输入（§3.2.1）；
    HDR 内容仍 passthrough。
- 旧 runtime：用 0.2.0.0 库运行同一构建，确认 10-bit SDR 回退到 8-bit 输入
  且 TrueHDR 可用；无崩溃/静默直通。
- TrueHDR 输出侧保持 `X2BGR10`/HDR10；**不测试/不接入 F16 路径**。
- 运行 `scripts/precommit.sh`、`bash -n` 和发布构建；涉及 UI 的测试按当时
  用户许可执行。

### 4.3 安装器 / 打包

- 干净 HOME（优先 Docker）真实从 NVIDIA 索引下载：
  - 只选择 0.2.1.0，SHA-256 校验通过；
  - 许可证提示与许可文件保存正常；
  - 版本标记和安装摘要显示 0.2.1.0 / SDK 1.3.1（或等价准确文本）；
  - 当索引中不存在该版本或哈希不符时明确失败，不退回最新版。
- 已有 0.2.0.0 的安装不被静默修改；文档给出显式升级步骤。
- 用旧 wheel 和假索引/假 wheel 验证版本选择、哈希拒绝、pypi 兜底限制。
- 重建 standalone tarball 与 AppImage，确认安装器副本和 COMPONENTS/README 文案一致；
  `scripts/gen-components.sh` 产物正确。

### 4.4 验收清单

- [x] 安装器只下载并验证 0.2.1.0；无自动 latest 行为。
- [x] TrueHDR 在 1.3.1 上对 10-bit SDR 使用 RGB10A2 输入并正常输出 HDR10。
- [x] 8-bit 输入、HDR 直通、VSR、VFG、组合链冒烟通过。
- [x] 0.2.0.0 runtime 仍可用（TrueHDR 回退 8-bit）。
- [x] F16 输出未被接入，文档记录原因。
- [x] 版本显示、用户文档与 `gen-components.sh`/`build_release.sh` 文案已同步。
- [x] `scripts/precommit.sh`、`bash -n`、`git diff --check` 通过。
- [x] Ubuntu 24.04 / Fedora 46 容器重跑（源码构建 + 安装 + headless VSR/VFG/TrueHDR/组合链）。
- [x] 从 NVIDIA 索引实际联网下载 0.2.1.0 wheel 并校验 SHA-256。
- [ ] 真实桌面 HDR/交互/输入验收。
- [ ] `build_release.sh` 完整发布构建与 COMPONENTS 生成。

### 4.5 实际执行结果（2026-12-30）

- **原生探针**（`build/scratch/truehdr_input_probe`）：
  - 0.2.0.0：`SDK=1.3.0.0`；RGBA8 输入 `Load=0, Run=0`；RGB10A2 输入 `Load=0, Run=-7`。
  - 0.2.1.0：`SDK=1.3.1.0`；RGBA8 与 RGB10A2 输入均 `Load=0, Run=0`。
- **mpv 滤镜链**（`--vo=null`，新构建的 `mpv`）：
  - 0.2.0.0 + 10-bit SDR：日志 `sdk=1.3.0.0`、`engine ready ... input=8-bit`，显式回退；
    VSR→TrueHDR（X2BGR10）同样回退 8-bit。
  - 0.2.1.0 + 10-bit SDR：YUV 直通路径与 VSR 后路径均 `input=10-bit`；HDR10
    内容按自守卫直通；
    `hwup → vsr → truehdr → vfg` 组合链正常结束。
  - 0.2.1.0 + 8-bit SDR：8-bit YUV 直入 TrueHDR 为 `input=10-bit`；RGBA8 直入为
    `input=8-bit`；VSR/VFG 把 8-bit 输入提升为 10-bit（§3.2.1）。
  - 8-bit SDR + VSR（强制 10-bit）→ TrueHDR：1.3.1.0 日志 `engine ready ... input=10-bit`；
    1.3.0.0 按版本门控回退 `input=8-bit`，均正常创建。
- **8-bit 源 10-bit 中间链路**（`build/scratch/precision/`，2026-12-30 复测）：
  无滤镜对照 A/B RMS 0.0979/0.1002 LSB（无差异）；VFG 仅 0.3238→0.0897；VSR 仅
  0.8670→0.2985；VSR+VFG 0.8754→0.2998。新实现用 8-bit 源直接跑出与 10-bit 源
  代理相同的数值；SDK 1.3.0.0 与 1.3.1.0 一致。详见 §3.2.1。
- **TrueHDR 直入与 RGB8 输入**（2026-12-30 复测）：8-bit YUV 直入 TrueHDR：
  1.3.1.0 `engine ready ... input=10-bit`，1.3.0.0 `input=8-bit`。
  `lavfi=[format=rgba,hwupload_cuda],vfg/vsr`：新构建 `bits=10`，输出
  `cuda[x2bgr10]`；旧构建 `bits=8`。RGBA8/BGRA8→RGB10A2 转换探针通过；
  竖屏 RGB8 VFG rotate 与不旋转输出逐像素一致（PSNR inf）。RGB8 最终 8-bit
  精度 A/B 见本节末尾“追加验证”。
- **安装器**（隔离 HOME，伪造 NVIDIA 索引/curl，提供真实 0.2.1.0 wheel）：
  - 成功：选中固定文件、SHA-256 通过、提取 22 个库、写入 `VSR-VFX-WHEEL=0.2.1.0`，
    摘要 `VFX: 1.3.1.0 (wheel 0.2.1.0)`。
  - 篡改 wheel：校验失败并退出，未写标记。
  - 索引中没有固定 wheel：明确报错，未回退其它版本。
  - 非交互且未接受许可：打印含 0.2.1.0 的许可提示后退出。
- **构建/静态检查**：`scripts/precommit.sh` 通过（键位、qmllint、lupdate/lrelease、
  翻译完整性、`ninja -C build`）；改动脚本 `bash -n`、`git diff --check` 通过。

- **追加验证（2026-12-30，`build/scratch/precision/RESULTS.md`）**：
  - **渐变/fade 视觉 A/B**（最终 8-bit `rtImage`，基线 `a0972b7` vs 当前 `58c2ae3`；
    旧 VFG fade 多一个前置重复帧，已剔除以对齐）：VFG 渐变行均值 RMS 0.2935→0.1106 LSB，
    VSR 0.8008→0.5053 LSB；VFG fade 线性残差 0.3577→0.0756 LSB、二阶差分
    0.8698→0.1714；VSR fade 相对期望 RMS 0.7341→0.1556、平均偏差
    -0.672→-0.095 LSB。真实素材（本地样本，不提交）VFG MAE 0.230 LSB/max 2、
    VSR MAE 0.907/max 14。
  - **RGB8 最终 8-bit 精度**：VSR 2× PSNR 30.85→30.90 dB（提升很小）；RGB8 VFG
    运动测试的逐帧 RMSE 0.9873→1.0377（该测试未改善；差距小于 0.5 LSB，处于插值
    误差/最终 dither 的量级）；但 RGB8 fade 测试显示时间量化/带状明显改善（线性
    残差 0.2386→0.0607 LSB、二阶差分 0.9143→0.0380、相对期望 RMS
    0.3322→0.0787），且 SDK 1.3.0.0/1.3.1.0 区域均值逐位一致。
  - **严格吞吐 A/B**（1080p30 15 s testsrc2，NVDEC，无 rtImage 落盘，预热后 5 次
    交替重复；以下为中位吞吐）：VSR-only 80.7→82.4 fps，VFG-only 290.4→294.1 fps，
    VSR+VFG 91.0→92.3 fps；变化在测量波动内，滤镜 cost 基本不变，未测到 10-bit
    回退。
  - **容器重跑**：Ubuntu 24.04.4 与 Fedora 46 内源码构建并通过 `install.sh` 安装真实的
    nvidia-vfx 0.2.1.0（联网下载、SHA-256 校验、VFX 1.3.1.0；Fedora 首次下载遇到一次
    curl HTTP/2 错误，重试成功）。安装后的二进制在 headless Weston 2560x1440 下
    VSR 2×、VFG 2×、TrueHDR 直入、VSR+TrueHDR+VFG 四种模式全部通过：
    `sdk=1.3.1.0`、VSR/VFG `bits=10`、TrueHDR 8-bit YUV `src=8-bit, input=10-bit`；
    组合链 VSR/VFG/TrueHDR 均 active；VSR dump 1280x720→2560x1440，干净窗口与
    VSR dump 的 MAE ≈0.28 LSB、max 1 LSB。Ubuntu 用 nvdec，Fedora 用 libopenh264
    （功能验证）。
  - 视觉/耗时 A/B 默认使用开发树 SDK 1.3.0.0；RGB8 fade 在 1.3.1.0 复测一致，容器
    验证使用 1.3.1.0。

仍未覆盖：真实桌面的 HDR/交互/输入验收、极端色带素材、`build_release.sh` 完整发布构建与
COMPONENTS 生成。容器重跑和实际联网下载已完成（见上）。

## 5. 已落地决策、边界与未覆盖项

- **PR #115**：已合并，本分支已 fast-forward 到 `08216f6` 后实现。
- **已有安装不会自动升级**：已按方案实现；`install.sh` 只在缺少 VFX 时下载固定
  0.2.1.0，旧运行时保持不动。需要 10-bit TrueHDR 的用户需按 wiki 手动更新或删除旧
  VFX 文件后重装。
- **版本门控**：探针确认 0.2.0.0 对 RGB10A2 输入 `Run=-7`，因此必须用
  `NvVFX_GetVersion >= 1.3.1.0` 判断；取不到版本时保守回退 RGBA8。
- **精确指纹固定**：版本、wheel 文件名与 SHA-256 都在 `scripts/install.sh`；NVIDIA
  若重新发布同版本文件会校验失败，需人工核对后更新常量。
- **X2RGB10**：当前链路不产出；实现按不支持处理（直通 + 一次性 WARN），不会误当
  RGB10A2。
- **8-bit 源 → 10-bit RGB 中间链路**：原 §3.2 的“不强行升到 10-bit”决策已按实测
  改掉（§3.2.1/§4.5）；VSR/VFG 的 YUV 与 RGB8 输入均走 10-bit，TrueHDR 的 YUV
  输入（含 8-bit）在 1.3.1 上也走 10-bit；PR #116 收编此行为。最终 SDR 输出仍
  为 8-bit。
- **验证范围**：容器重跑、实际联网下载、渐变/真实素材视觉 A/B、VSR/VFG 10-bit 引擎耗时
  A/B、RGB8 最终 8-bit 精度 A/B 已完成（§4.5；本地证据 `build/scratch/precision/`）。
  **未覆盖**：真实桌面/HDR/交互验收、极端色带素材、`build_release.sh` 完整发布构建与
  COMPONENTS/许可最终核对。
- 本方案不包含：F16 输出、自动更新 VFX、UI 新控件、Python 绑定、其他 VFX 效果
  参数/行为调整（上述 8-bit 源位深策略除外）、scRGB HDR 上屏实现。

## 6. 参考资料

- 本地方案证据（未入库）：`build/scratch/vfx-021/`
  - 真实 wheel：`nvidia_vfx-0.2.1.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl`
  - `oldmeta/METADATA`、`newmeta/METADATA`、`oldfiles.txt`、`newfiles.txt`
- NVIDIA Video Effects SDK 1.3.1 文档：
  - TrueHDR 输入/输出格式检测：<https://docs.nvidia.com/maxine/vfx/latest/Filters/TrueHDR.html>
  - 输入/输出图像格式：<https://docs.nvidia.com/maxine/vfx/1.3.1/API/Architecture/CreateandSetStateVariables.html>
  - `NvVFX_GetVersion`：<https://docs.nvidia.com/maxine/vfx/1.3.1/API/Reference/VideoEffectsFunctions.html>
- 当前源码：
  - `src/mpv/video/filter/vf_truehdr.c`
  - `src/mpv/video/filter/vf_vsr.c`、`src/mpv/video/filter/yuv_to_rgba.{h,c}`
  - `src/mpv/video/filter/vf_vfg.c`、`src/mpv/video/filter/vfg_proc.c`
  - `src/mpv/video/filter/vfx_loader.{h,c}`
  - `src/client/PlayerViewModel.cpp`（vfOption 链序）
  - `src/client/HdrOutput.cpp`、`src/client/main.cpp`（HDR 目标与 scRGB 状态）
  - `scripts/install.sh`、`scripts/gen-components.sh`、`scripts/build_release.sh`
