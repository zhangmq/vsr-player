# 进度条缩略图（seekbar thumbnail）调研与设计

> **实现演进**：最终实现使用独立的预览子进程（以 §11.8 为准），预览尺寸为短边 108、长边上限 258；前面“进程内第二个 libmpv”与旧的尺寸结论已被取代。

> 状态：**已实现**（2026-11-15，分支 `feat/seekbar-thumbnails`）。前两节是调研结论，
> §11 记录实现落地情况与偏离点。
> 来源 issue：<https://github.com/zhangmq/vsr-player/issues/57>
> 关联实测：本机 2026-11-09 用 `build/mpv/_build/mpv`（v0.41.0-dev-a3d4b59，
> 与发布包同源）在 `/tmp/thumb_bench.py` 里跑过取帧延迟与拼版生成。

## 1. 已拍板事项（用户 2026-11-15）

| 项 | 决定 |
|---|---|
| 形态 | **悬浮单帧** + 时间 + 章节名；另需显示**指针在进度条悬停位置的时间** |
| 拖动时整条缩略图带（filmstrip） | **不做** |
| 后台 storyboard 预生成（磁盘缓存） | **不做** |
| 引擎 | **内置解码器实时解**（= 进程内第二个 libmpv 实例）；子进程方案只作降级备选 |
| 缩略图尺寸 | **面板短边固定 108、长边上限 258 逻辑 px**、长边按画面宽高比（图片按 108×DPR 渲染），与窗口尺寸无关；**不开放 UI 修改**（RPC/测试可临时覆盖 16:9 等效宽度） |
| HDR 内容 | **强制 tonemap 到 SDR** 再显示 |
| 3D 内容 | 按当前 `layout`/`half` **裁单眼**；预览只在桌面 control 窗口显示 |

## 2. mpv 有没有现成支持（核查结论）

| 能力 | 结论 | 证据 |
|---|---|---|
| `--vf=thumbnail` 之类的内建缩略图滤镜 | **没有** | 上游 v0.33–v0.41 均无此文件（raw 404）；`mpv --vf=help` 无 thumbnail |
| OSC 的缩略图 UI | 只有**接口**，不含生成 | [DOCS/man/osc.rst:765](../third_party/mpv/DOCS/man/osc.rst)：OSC 只写 `user-data/osc/draw-preview`，画面由外部 thumbnailer 画 |
| 单帧导出（encode 模式） | 有 | `--ovc=rawvideo --of=image2 --ofopts=update=1 --o=x.bgra`；thumbfast 整套方案基于它 |
| 进程内取帧 | 有两条：`screenshot-raw`（需 VO）与 `MPV_RENDER_API_TYPE_SW` | [render.h:128](../third_party/mpv/include/mpv/render.h)、`video/out/libmpv_sw.c`（已编入本构建，[meson.build:247](../third_party/mpv/meson.build)） |
| 拼版（storyboard） | 有（lavfi `tile`） | 本次不用，仅记录可行性：233 s/1080p 出 8×8 拼版约 1.1 s |

**结论**：mpv 没有“进度条缩略图”这个成品功能，但取帧所需的原语齐全；“内置解码器实时解”
在我们这套技术栈里就等于**进程内第二个 libmpv 实例**（Haruna 就是这么做的：
`src/mpv/mpvpreview.cpp`，第二个 mpv + `vo=libmpv` + 暂停/静音/无音轨字幕 + `osd-level=0`）。

## 3. 引擎选型

| 方案 | 做法 | 评价 |
|---|---|---|
| **A. 进程内第二 libmpv + SW render**（选定） | 独立 `mpv_handle`，`vo=libmpv`，`MPV_RENDER_API_TYPE_SW` 渲进 CPU buffer → `QImage` | 无新进程、无 IPC/文件轮询、无 GPU 上下文；延迟 = 纯解码时间。mpv 文档提示它“不适合抽帧、HDR 要手工处理”，我们只出 320×180 单帧，HDR 本来就要插 tonemap 链，影响可控 |
| B. 进程内第二 libmpv + Vulkan render + readback | 用主实例的 VkDevice 建离屏 image，`vkCmdCopyImageToBuffer` | 能拿到 mpv 完整色彩管线（含 tonemap），但要第二套 render context + 同步，和主渲染路径耦合，320×180 不值当 |
| C. 子进程 `mpv-vsr`（thumbfast 配方） | `--idle --pause` + IPC `seek` + 轮询 BGRA 文件 | 实测成熟（热路径 10–85 ms），但多一个进程、IPC + 文件轮询、生命周期管理；**保留为降级备选**（若 SW render 有硬伤） |
| D. 直接用 FFmpeg 库自己解码 | — | 属于自行实现解码器，且要处理硬解/色彩/旋转，违反“尽量不自行实现” |

> **2026-11-30 变更**：A 的**取帧方式**保留，但整份实现（同一个 `PreviewThumbnailer`）
> 搬进了**预览子进程**（§11.8）——C 的"多一个进程"现在是我们**主动选的安全边界**
> （预览崩溃不带走播放器；DVD 另需绕开 libdvdread 的进程级后端），而不再是降级备选。

实测数据（`--hwdec=no`、宽 320、软件解码；子进程口径，进程内解码耗时相同、省掉启动与轮询）：

| 素材 | 冷启动每条 | 常驻后 exact seek | keyframe seek |
|---|---|---|---|
| 1080p h264 / 233 s | 122–163 ms | 10–85 ms（中位 ~25） | 12–21 ms |
| 4K HEVC / 20 s | 445–876 ms | 60–760 ms | 8–60 ms |

连续悬浮（30 次请求 / 20 ms 间隔）：中位 49 ms、p90 117 ms、最大 169 ms。
该片关键帧间隔中位 1.54 s、最大 5.34 s —— 这是“先出关键帧图、再精修”的依据。

## 4. 架构

```
ProgressSlider hover ──(sec)──► SeekPreview (QML，uiLayer 顶层 Item)
                                   │ 位置/时间/章节名/缩略图显示
                                   ▼
                        PreviewThumbnailer (C++)
                          ├─ 节流：同时只 1 个 seek 在途，新请求只记最新目标
                          ├─ 两级：keyframe seek 先回填 → 80 ms 静默后 exact 精修
                          ├─ 代次：每次请求 reqId+1；帧回来时旧代次照样显示（扫过
                          │  时要跟得上），但不代表请求完成，并立刻追当前目标
                          └─ 自有 mpv_handle（事件线程）+ SW render context（GUI 线程）
```

### 4.1 预览实例的 mpv 参数

`vo=libmpv`、`config=no`、`load-scripts=no`、`osc=no`、`input-default-bindings=no`、
`audio=no`、`sub=no`、`pause=yes`、`osd-level=0`、`ytdl=no`、
`demuxer-readahead-secs=0`、`demuxer-max-bytes=128KiB`、
`vd-lavc-skiploopfilter=all`、`vd-lavc-fast`、`vd-lavc-threads=2`、
`hwdec=no`（首版；4K 精修慢再评估 `nvdec`）、`sws-scaler=fast-bilinear`。

`vf` 链（顺序即语义）：

1. **3D 裁单眼**（仅 3D 且 `half=false`）：SBS → `crop=iw/2:ih:0:0`；TAB → `crop=iw:ih/2:0:0`；
   `half=true` 时源本身已是单眼宽高，不裁。
2. **缩放**：`scale=w=<previewWidth>:h=-2`（保持单眼 aspect，SW_SIZE 与它一致 → 无黑边）。
3. **HDR tonemap**（仅内容 HDR）：`lavfi=[zscale=t=linear:npl=100,format=gbrpf32le,
   zscale=p=bt709,tonemap=hable:desat=0,zscale=t=bt709:m=bt709:r=tv]`（具体参数实现时定）。
   先缩小再 tonemap，CPU 成本按 320×180 计。

旋转：传 `--video-rotate=<菜单角度>`（文件元数据自带旋转由 mpv 叠加，语义与主播放器一致）。

### 4.2 线程与调用纪律（照 AGENTS.md）

- GUI 线程**不调用**任何同步 mpv API（`mpv_get_property`/`mpv_set_property`/`mpv_command`）；
  命令一律 `*_async`，属性走观察器（回调在事件线程）。
- 事件循环独占一个 `std::thread`（`mpv_wait_event` 每个 handle 只能一个线程调）。
- `mpv_render_context_update()` / `render()` 只在 GUI 线程调（与主播放器的约定一致），
  SW 渲染 320×180 单帧约 1 ms 量级；渲完 `report_swap()`。
- 帧就绪 → 事件线程 emit（QueuedConnection）→ GUI 线程 render → `QImage` → QML。

### 4.3 请求策略（不做缓存）

- **每次请求 `reqId+1`**，两段 seek 打同一个目标毫秒：
  立刻 `seek <t> absolute+keyframes`（10–20 ms，mpv 自己落到 ≤t 的关键帧，先显示）；
  80 ms 内没有新请求再 `absolute+exact` 精修同一目标（1080p 25–85 ms，4K 0.3–0.5 s，后台替换）。
- **没有时间桶、没有图缓存**（2026-12-01 删除）：2 s 桶的命中率极低（64 项只覆盖 128 s，
  指针按像素量化、回扫几乎不落回同一桶），却把"某个桶曾经精修过"当成"这个 ms 已经有图"，
  于是同桶内换位置直接复用旧图、请求被取消 —— 那正是"悬停图和实际落点不一致"的根因。
- 唯一的新旧判据是代次：帧回来时它不是当前请求，就只当"临时图"显示，然后立刻去追当前目标；
  旧的 `busyReq_`/参数代次混在一起的写法也一并去掉了。
- 同一目标 + 同种 seek 重复请求：mpv 不会重新出帧，直接 `served`（这就是原 `cacheHits`
  计数的语义）。
- 无请求 30 s：卸载媒体（`loadfile` 空），实例保留；退出时先 `mpv_render_context_free()`
  再 `mpv_destroy()`。

### 4.4 生命周期/边界

| 场景 | 行为 |
|---|---|
| 本地文件 | 启用 |
| 直播 / 线性流（`isLiveSource()`，含不可 seek/仅部分可 seek） | **不启用**（不出图，只显示悬停时间） |
| 网络点播（HTTP/HLS VOD，可 seek） | 启用（2026-11-15 用户反馈：之前被过度拦截） |
| 纯音频（无视频轨） | 不启用 |
| 3D（presentation） | 预览只出现在**桌面 control 窗口**；不需要逐眼复制，缩略图本身裁单眼 |
| 主播放器 seek 门控 | 完全不受影响（预览用独立实例，从不在主实例上 seek） |
| 弹窗/右键菜单打开 | 不显示预览（避免与菜单叠层） |

## 5. UI

### 5.1 进度条悬停时间

`ProgressSlider.qml` 已有 `hoverX`（2 px 竖线）。新增：紧贴竖线的 `mm:ss` 文本，
左右夹取（不越出窗口），时间格式复用 BottomBar 的 `fmt()`（抽成单一函数，避免两处实现）。
即使没有缩略图（直播/音频）也显示。

### 5.2 预览面板

- 普通 `Item`（**不用 `Popup`**：不需要 grab/互斥，也不进 `PopupRegistry`），放在
  `uiLayer` 顶层、`z` 高于底栏；跟随指针水平居中，窗口边缘夹取，垂直固定在进度条上方。
- 样式沿用现有语言：底 `#d9111111`、radius 8、边框 `#22ffffff`（同 `PopupBase`），
  缩略图宽 = `previewWidth`（默认 320），高 = 宽 / 单眼 aspect；
  下方一行 13 px `#e0e0e0` 文本：`mm:ss · 章节名`（无章节则只有时间）。
  ⚠ **实现已改（2026-11-15 第二版）**：无边框、无圆角、图片铺满，文字黑底压在图片
  底部——见 11.2 第 7 条。
- 显示条件：指针在进度条上、有视频、非直播流、无弹窗打开；拖动中保持显示。

### 5.3 章节

当前客户端没有章节数据。需要 `PlayerViewModel` 观察 mpv 的 `chapter-list`
（`MPV_FORMAT_NODE`）→ 暴露 `Q_PROPERTY(QVariantList chapters)`，
QML 按悬停时间取“最近一个 time ≤ t 的章节标题”。

## 6. 配置

`QSettings` 键 **`previewThumbWidth`**（历史设计：默认 320，clamp 到 160–640）
**已弃用**。尺寸最终定为**面板逻辑短边固定 108、长边上限 258**（`kThumbLogicalShortEdge` /
`kThumbLogicalMaxLongEdge`，108 = 原 192 宽的 16:9 高度）、**渲染短边 = 108 × DPR**
（长边按画面宽高比算、超 2.39:1 时整体缩小保持比例，用户 2026-11-30 拍板）：中间曾按"窗口逻辑宽 × 0.15 夹 200–480"、再缩到 2/3（0.10 / 133–320），
最后**取消窗口比例**（见 `AGENTS.md` §进度条缩略图）。`set-preview-width` 只作**测试用
显式覆盖**（单位是渲染像素、跳过 DPR、clamp 160–640、不落盘）。**本期不加 UI**。

## 7. 风险 / 需要在实现阶段实测的点

1. **SW render 的帧时序**：暂停态 `seek` 之后是否稳定触发
   `mpv_render_context_update() & MPV_RENDER_UPDATE_FRAME`；不触发时的兜底（`frame-step`）。
2. **HDR 色彩**：mpv 文档明确 “HDR may not work properly, have to be manually handled”；
   用 4.1 的 tonemap 链实测，必要时加 `--sws-allow-zimg=yes`。
3. **4K exact 精修 0.3–0.9 s**：只作后台替换，不能阻塞已显示的关键帧图；
   若体验不可接受，再评估预览实例 `hwdec=nvdec`（多一个 CUDA 上下文，需测对主播放器 VSR/VFG 的影响）。
4. **CPU 抢占**：软解 1080p 单帧 10–40 ms，悬浮时每秒数次；4K 建议先 keyframe。
5. **进程内崩溃面**：预览实例与主实例同进程（Haruna 同款取舍）；若遇到解码器崩溃，
   退回子进程方案 C（配方已实测）。

## 8. 验证计划（实现后）

- RPC 钩子：`preview <sec>` → 返回 PNG；`get-preview-state`（尺寸/代次/在途）；
  `get-chapters`。沿用 `tests/hotkeys/rpc.py` 风格。
- 断言：尺寸 = 320×宽高比、非全黑、p50 延迟 <120 ms（1080p 本地）；
  悬停时间与 `time-pos` 一致；章节名匹配 `chapter-list`；
  3D 下缩略图为单眼（宽高比 = 单眼）；HDR 内容不惨白；URL/音频/直播不出图。
- 手工：悬浮/拖动/离开、窗口边缘夹取、3D 控制窗口 vs presentation。

## 9. 不做（Non-goals）

- 拖动时的整条缩略图带（filmstrip）。
- 后台 storyboard 预生成 / 磁盘缓存 / 大文件 IO。
- 缩略图尺寸的 UI 控件。
- 在 mpv 的 OSC 上画缩略图（`overlay-add`）：我们的 UI 是 QML、3D 下还在另一个窗口。

## 10. 许可

- 本项目 GPL-2.0；mpv 以 `-Dgpl=true` 构建（GPL-2.0+）。
- thumbfast 的配方（MPL-2.0）只作为设计参考；Haruna（GPL-3.0-or-later）**只借鉴思路，不拷代码**。
- 不新增第三方依赖（FFmpeg 库、libmpv 都已在包里）。

## 11. 实现落地（2026-11-15）

### 11.1 代码位置

| 文件 | 职责 |
|---|---|
| `src/client/PreviewThumbnailer.{h,cpp}` | 进程内第二个 libmpv 实例 + `MPV_RENDER_API_TYPE_SW`；两级 seek、请求代次、看门狗、CPU 旋转 |
| `src/client/PlayerViewModel.{h,cpp}` | 参数汇聚（路径/视频可用性/3D 布局/旋转/HDR）、章节镜像、QML 接口、`previewThumbWidth` 持久化 |
| `src/client/RpcServer.cpp` | `preview` / `get-preview-state` / `get-chapters` / `get|set-preview-width` / `debug-hover` |
| `src/client/ui/SeekPreview.qml` | 悬浮面板：缩略图 + `时间 · 章节名`；无图时退化成时间气泡 |
| `src/client/ui/ProgressSlider.qml` | 悬停位置/比例/时间、请求节流入口、测试用 `debugHoverMs` |
| `src/mpv/video/out/vo_libmpv.c` | **mpv 补丁**：SW 后端的 rect 计算忽略 `rotate`（见 11.3） |
| `tests/hotkeys/test_thumbnails.py` | 26 项运行期断言（取帧/同桶不复用/宽度/章节/面板/单眼裁剪/音频不启用） |

### 11.2 与调研设计的差异

1. **取帧尺寸不再依赖 vf `scale`**：SW 渲染器按 `SW_SIZE` 用 sws 缩放，尺寸取
   `video-out-params` 的 `dw/dh`（未旋转的显示宽高比）。少一层滤镜、也避免
   滤镜链与 VO 的宽高比打架。
2. **旋转在 CPU 上做**：mpv 的 `video-params/rotate`（= 文件元数据 + 菜单角度）
   在渲染后对 `QImage` 调 `QTransform::rotate`（320×180 级别 <1 ms）。原因见 11.3。
3. **half（源里每眼被压扁一半）**必须 `crop…,scale=iw*2:ih,setsar=1`：crop 会把
   像素宽高比改成 1:2 以保持显示比，漏掉 `setsar=1` 时 mpv 的 `dw/dh` 会再乘一次
   （实测 640×360 → 640×720，缩略图变成竖着的）。
4. **同目标 seek 不出帧**：mpv 对"目标与当前位置相同"的 seek 不产生新帧；两个
   后果都有兜底——
   - `exact` 阶段撞同一目标：说明关键帧已经落在该时间上，直接标记为精确；
   - `keyframe` 阶段撞同一目标（链/宽度变了要重渲）：目标 +250 ms 强制一次真 seek；
   - 另有 2 s 看门狗，清在途状态并重试一次（两次失败放弃，保留上一张图）。
5. **参数代次**：链/旋转/宽度变化时 `seekGen_++`，在途 seek 的旧构图帧直接丢弃，
   避免切 3D 布局时闪一帧错误裁剪。
6. **Wayland 无法程序化移动指针**（`QCursor::setPos` 无效）→ 加 `debug-hover <秒>`
   RPC + `PlayerViewModel::previewDebugHoverMs`，测试靠它驱动面板（同时把
   overlays 显示出来，否则抓窗口只有视频）。
7. **面板版式改了三轮（用户 2026-11-15）**：先按 5.2 做成"深色圆角面板 + 图下独立
   文字行"；第二版改成 **无边框、无圆角、缩略图铺满整个组件**（`PreserveAspectCrop`
   + `clip`，无内边距），`mm:ss · 章节名` 变成 **纯黑底文字块**、横向居中、**overlay
   在图片底边**、超宽 `elide` 右侧省略（同时整体缩到 2/3）；第三版按用户要求把
   **章节名从时间行拆出来**：章节名单独一条 **`#cc000000` 半透明黑底、占满图片宽度、
   贴图片顶部、左对齐**（无章节时整条不显示），底部只留**时间**（纯黑底、居中）。
   只有"取不到图"的退化气泡保留旧的小圆角深色底。
8. **尺寸最终定为"面板 192 逻辑 px + 图片 ×DPR"（用户 2026-11-15 第三、四版）**：
   先按 11.2-7 的比例方案做完，用户随即要求"取消按窗口尺寸的缩略图大小设置" → 删掉
   比例/上下限与"QML 上报窗口宽"整条链路（`noteWindowWidth`、`windowWidth_` 已移除）；
   固定值先试 **240**、随即改 **192**（"改 192 看看"）。紧接着用户点出**逻辑尺寸 vs 物理像素**：
   组件按 Qt 逻辑像素定尺寸，**图片按 `逻辑宽 × DPR` 渲染** → 新增 `noteDevicePixelRatio`
   （QML 上报 `Screen.devicePixelRatio`），`kThumbLogicalWidth = 192` 定面板，渲染宽 =
   192×dpr（本机 dpr=2 → 384×216 纹理，1:1 上屏不糊）。窗口缩放不再触发重算；换屏/缩放会。
9. **首悬停补发 + 失败重试策略（2026-11-15 实测定型）**：悬停在实例就绪前（网络流刚打开）
   会被搁置（`pendingPreviewMs_`），实例 `FILE_LOADED` / 刚变可用时补发一次
   （日志 `preview: replay deferred hover request`）；`FILE_LOADED` 只在没有滞留请求时
   才重置 `previewWanted_`。一次性装载失败后**不做后台定时重试**：失败后 3 s 内的悬停
   一律忽略（`kReloadCooldownMs`，日志 `thumb: reload suppressed`），过冷却后由**下一次
   悬停**触发重新 loadfile（`thumb: reload after load failure`），成功即清 `lastError_`。
   回归：`test_thumbnails.py` T12/T13。

### 11.3 mpv 补丁：SW 渲染器的旋转崩溃（必须保留）

`vo_libmpv` 的 driver caps 带 `VO_CAP_ROTATE90`，所以 mpv 不会插软件旋转滤镜，
而是把 `img_params.rotate` 原样交给渲染后端、并在 `mp_get_src_dst_rects` 里按
"已旋转"算矩形。GPU 后端（libplacebo）会真的旋转，**SW 后端不会**——它拿到的是
未旋转的帧、却按旋转后的 `src` 矩形去 `mp_image_crop`：

```
vsr-player: ../video/mp_image.c:607: mp_image_crop: 断言 "x1 <= img->w && y1 <= img->h" 失败
```

（实测：打开菜单旋转 90° 后取缩略图必崩，帧 1920×1080、src 矩形 1080×1920。）

修法（`src/mpv/video/out/vo_libmpv.c`，只在 `renderer->fns == &render_backend_sw`
时生效）：rect 计算前把 `rotate` 清零，帧原样交给调用方，旋转由
`PreviewThumbnailer` 在 CPU 上完成。主播放器（Vulkan）走原路径，不受影响。

### 11.4 RPC（测试/脚本）

| 命令 | 说明 |
|---|---|
| `preview <out.png> <秒>` | 请求并等待一帧，落盘 PNG，返回 `{w,h,latencyMs,serial}`；超时 5 s；无本地视频时明确报 `preview not available` |
| `get-preview-state` | `{ready,serial,loaded,path,latencyMs,frames,cacheHits,width,imgW,imgH[,error]}` |
| `get-chapters` | `[{time,title}]`（mpv `chapter-list` 镜像） |
| `set-preview-width <160..640>` / `get-preview-width` | 缩略图**渲染宽**显式覆盖（测试用，单位=物理像素、跳过 DPR、clamp 160–640、不落盘；默认 192×DPR） |
| `debug-hover <秒|off>` | 伪造进度条悬停（Wayland 测试用；会顺带显示 overlays） |

### 11.5 实测（本机，发布同源构建）

- 1080p h264：首次取帧 ~42 ms（引擎自报），480 宽 ~25 ms；同一目标重复请求 0 ms。
- 4K HEVC / 8 bit：keyframe 级 ~10–60 ms，exact 精修 0.3–0.9 s（软解，后台替换）。
- 旋转 90°/270°：+1 ms 级（QImage 旋转），输出 180×320。
- HDR10 源：自动插 `zscale/tonemap` 链，缩略图为 SDR 正常色彩。

### 11.6 已知限制

- 3D 的 eye 裁剪按**源帧轴**做（SBS 切左右、TAB 切上下）。若文件同时带旋转
  元数据（极少见），裁剪轴与旋转后的视觉轴不一致。
- 纯音频不启用（无视频轨）。**直播流不再预先排除**（用户 2026-11-30 定：直播的判据不可靠——
  实测 bilibili 直播 `seekable=yes`、`duration` 还在增长）；能不能出图只看取帧结果：seek 成功
  就出图（滑动窗口内能取到过去的画面），失败就退化成只显示时间的气泡。
- 光盘：蓝光按当前 playlist 预览，每次取帧要走 libbluray 定位（见 §11.7）；
  DVD 用 `dvd://<current-edition>/<device>` 打开正在播的那条 title（§11.8），
  盘菜单期间不喂。
- **所有源都跑在预览子进程里**（§11.8）：主进程不建预览 mpv，代价是每帧一次
  unix socket 传输（本地 <1 ms）；崩溃后下一次悬停重启。
- 预览实例软解：4K exact 精修成本 = 到前一个关键帧的帧数（实测 3840×1600 HEVC：
  85 帧中位 GOP → 放开线程 0.3 s；旧配置 `vd-lavc-threads=2` 是 0.85–1.5 s，会撞看门狗）。

（补充）RPC `set-preview-thumbnails <0|1>`：等价右键菜单「界面 → 缩略图」。

### 11.7 光盘缩略图：蓝光的 `bd://mpls` 入口（2026-11-29）

同进程里第二个 mpv 打开**光盘路径本身**会崩：libdvdread ≤ 7.1.1 的输入后端是进程级
全局函数指针，主实例与预览实例混用 builtin / libdvdcss 后端 → `dvdcss_seek(NULL)`
（根因与最小复现见 `AGENTS.md`「光盘」）。所以预览实例**永不打开光盘路径**，蓝光改走
一条不经过 libdvdread 的入口：

- 主实例在 `BD_EVENT_PLAYLIST` 变化时打一行 `MSGL_STATUS` 结构化日志
  `bd-playlist: <N>`（`src/mpv/stream/stream_bluray.c`）；客户端
  `PlayerViewModel::onDiscPlaylist()` 收下（`main.cpp` 的日志回调转发）。
- 预览源 = `bd://mpls/<N>/<device>`：`device` 由 `blurayDeviceFor()` 按
  `stream_bluray.c` 的 `bdmv_dir_stream_open` 规则归一（`.iso` / `BDMV` / 含 `BDMV`
  的目录；`bd://` 条目从 URL 里取）。预览实例只解 m2ts，纯 libbluray。
- 盘菜单期间（`discMenuActive`）不喂；正片开始时会再来一条 `bd-playlist:`。
- 键是 **playlist 号**，不是 title/edition：BD-J 盘会给 Java 程序播 `01xxx` 副本
  playlist（不在 title 列表里，`current-edition` 只能报合成「光盘菜单」）。
- `disc-menu=yes` 打开盘时首播（first-play）阶段也可能出 `bd-playlist:`；那时若用户
  正好悬停，预览会先开一次首播 playlist，进菜单后自动收回（缩略图面板随之隐藏）。
- 懒加载：网络源与光盘都懒加载（光盘首次悬停才开第二条 playlist，避免盘在播首播/菜单
  时多开一个 reading 会话）；本地普通文件仍然载入即预载。

待实测（要真实盘/镜像）：`bd-playlist:` 是否每次都到（含 playlist 0）、预览实例在同一
进程里开 `bd://mpls/<N>` 的失败模式、光盘 seek 延迟与首帧时间。

### 11.8 缩略图预览子进程（所有源，2026-11-30）

预览实例是第二份 libmpv/解复用，谁也不知道它还会踩到什么上游缺陷，而它崩掉不该
带走正在播放的窗口——所以 **2026-11-30 起所有源（本地文件 / 网络流 / 蓝光 / DVD）
的缩略图都在子进程里跑**（用户定）。这条对 DVD 另有硬理由：DVD 没有 `bd://mpls/<N>`
入口，预览只能打开盘本身，而同进程第二个 mpv 开盘必崩（§11.7 的 libdvdread 全局
后端；上游修复提交 `21ba2d46` 尚未发布）。

**形态**：`src/client/PreviewSource.h` 只是"子进程宿主 ↔ 取帧实现"的契约
（`setParams/request/cancel/image/hasSource/sourcePath/lastError/cacheHits` +
`imageChanged/stateChanged/served`）。客户端要的东西（`serial`/`imageSize`/
`servedEpoch`/`waitForServe`/`latency`/`enabled`）全在 `PreviewWorker` 上：
`PlayerViewModel` **只持有 `PreviewWorker`**，主进程不再创建任何预览 mpv 实例，
取帧那份实现（`PreviewThumbnailer`）只存在于子进程里。源本身由 `updatePreviewSource()` 决定（唯一一处）：

- 本地文件 → 文件路径；网络流 → 主实例的 `stream-open-filename`（`edl://` 自包含）；
- 蓝光 → `bd://mpls/<主实例当前 playlist>/<设备>`（§11.7）；
- DVD → `dvd://<current-edition>/<设备>`（见下）；
- 光盘菜单期间（`discMenuActive`）、直播/线性流、纯音频 → `path` 置空（不喂）。

**DVD 的预览源 = `dvd://<title>/<device>`（不是盘路径）**：`stream_dvdnav.c` 的
`open_s()` 解析 `dvd://[title]/[device]`，不带 title 时按 `--disc-menu` 从**首播
（first-play）**开始。本机测试盘实测：普通路径的时间轴是 33.8 s 首播，正片是第二条
title（1:50:00）→ 正片播放期间预览实例 seek 到 1:20:00 只会得到黑帧（整片缩略图全黑）。
title 号取自主实例的 `current-edition`（`demux_disc.c` 把每个 DVD title 建成一个
edition，最后一条是合成的「Disc Menu」），并且 **edition-list / current-edition
变化时要重算预览源**——否则第一次悬停会永远停在"没有源"（2026-11-30 实测：editions
在悬停之后才到，没有回调 → 34 s 内一次更新都没有）。宁可在 editions 未知时不出图，
也不要用错时间轴。

**served 与 frame 的顺序**：`publish()` 里 served 与 imageChanged 是同一调用栈先后
发出的。子进程如果先发 `served`，父进程会在帧字节到达前被唤醒（RPC `preview` 拿到空图
→ `save failed`）。所以子进程把 served 推到下一轮事件循环，只有"这一轮没有帧跟着来"
（同一目标重复请求，没有新图）时才真的发。

**进程**：`vsr-player --preview-worker <socket>`，`main()` 的**第一件事**（早于
`QGuiApplication`，只建 `QCoreApplication`）。父进程用 `QLocalServer` 先监听
（`$XDG_RUNTIME_DIR/vsr-player-preview-<pid>.sock`，拿不到退 `/tmp`），再
`QProcess` 拉起自己；子进程连上后才解第一帧，所以没有"连不上"的竞态。
子进程 stderr 用 `ForwardedErrorChannel` 直接进父进程日志（不读管道，日志不丢也不堵）。

**协议**（unix socket，二进制帧内联，**不走 JSON**：mpv 的 `screenshot-raw` 经 JSON IPC
会把 BYTE_ARRAY 写成空值，实测产出非法 JSON）：

```
父 → 子  set <w> <eye> <layout> <half> <rot> <hdr> <ytdl> <uaLen> <hdrLen> <pathLen>\n
         <ua><headers><path UTF-8>      （每次 updatePreviewSource 变了才发；空 path = 卸载）
         thumb <ms>\n / cancel\n / close\n（只 unload）/ quit\n
子 → 父  frame <ms> <w> <h> <stride> <len>\n<len 字节 BGRA>
         served\n                       （请求已满足但可能没有新图：同一目标重复请求）
         state <loaded 0|1>\n / err <len>\n<msg>
```

`served` 是为了让父进程的 `servedEpoch()`（RPC `preview` 的等待键）在"同一目标重复请求
不出新图"时也前进——`PreviewThumbnailer::noteServed()` 是它唯一的入口，同时发 `served()`
信号给子进程后端；它顺带把子进程的 `cacheHits` 报回来（父进程没有那份计数），
父进程把这次请求的时延记为 0（与进程内"同一目标重复请求"的语义一致）。

**网络源的停留门控（2026-11-30 用户定）**：网络源第一次悬停**不立刻拉流**——
`requestPreview()` 起一个 500 ms 单次定时器（`kNetworkPreviewDwellMs`），指针在进度条上
停住才 `previewWanted_ = true`、让子进程建第二路连接；扫过去（`cancelPreview()`）直接取消。
理由：每次悬停都会在远端多开一路连接并拉几 MB，扫一下进度条就建连既浪费、也像异常并发；
用户明确否掉了"缩短闲置关闭（30 s→5 s）"那条——频繁建连/断连比长连接更像爬虫。本地文件与
光盘不走这条（没有远端并发）。

实测（本地 Range 服务计数）：60 s / 6.4 MB 素材，一次播放里 3 次悬停 → **6 个 Range 请求、
9.1 MB**（每次 seek ≈3 MB）；**没有第二次 yt-dlp/取流 API 调用**——预览直接复用主实例已解析
的 `stream-open-filename`。所以对站点而言 ≈ "同一 IP 又开了一个标签页拖了下进度条"。

**生命期**（父进程侧，`PreviewWorker`）：懒启动（第一次真的悬停才拉进程）；崩溃/断连
→ 记 `worker connection closed` 并**在下一次悬停时重启一次**（不做后台循环重试）；
闲置 30 s（`VSR_PREVIEW_WORKER_IDLE_MS` 可缩短，仅诊断用）发 `close` 释放解码器，进程
保留；`aboutToQuit` 发 `quit` 并等 500 ms，再 `kill`。父死子死（socket 断开即
`QCoreApplication::quit()`）。

**实测**（本机，测试盘 ISO 在 SSD 上；`get-preview-state` 读数，不截图）：

| 场景 | 结果 |
|---|---|
| 子进程启动 → 首帧 | 父进程 901 ms 连接、921 ms 出帧（首帧延迟 10–130 ms） |
| 帧尺寸/时延 | 384×288 BGRA 442368 B，单帧 10 ms；第二帧 38 ms（两级 seek 的 exact） |
| 崩溃重启 | `kill -9` 子进程 → `loaded=false / unavailable=true / error=worker connection closed`；再悬停换新 pid 出帧 |
| 闲置释放 | 2 s 钩子：`idle 2000ms -> close` → `state loaded=0`；再悬停重新 loadfile 出帧 |
| 换源 | 光盘 → 普通文件：同一个子进程继续用，`path` 改文件路径、帧照常出 |
| 网络流 | 带 Range 的本地 HTTP 服务：`http://…/x.mp4` 取 20 s / 40 s 两帧 320×180，6 / 9 ms |
| 蓝光 | 子进程直接开 `bd://mpls/2//…iso`：1920×1080 载入，60 s / 100 s 各出一帧 |
| 缓存命中 | 同一时间桶重复请求：`serial` 不变、`cacheHits` 递增、`latencyMs=0` |
| 正片时间轴 | 主实例直接开 `dvd://1/<iso>`（正片）：RPC `preview` 取 1200 s / 3600 s 两帧，384×288、平均亮度 108.7 / 87.3（无黑帧），时延 3 / 9 ms |
| 退出 | 无残留 `--preview-worker` 进程、无残留 socket 文件 |

**已知限制**：盘菜单期间（`discMenuActive`）仍不喂缩略图；DVD 的 `duration` 在首播
阶段是首播视频的长度（33.8 s），正片要等菜单跳转后的新时间轴。子进程崩溃后**下一次
悬停**重启（不后台重试），期间气泡显示"无法获取"。IPC 成本实测每帧 <1 ms（帧走
socket 内联 BGRA，1280×720 级 0.4 MB/帧，本地 socket）。
