# AGENTS.md — vsr-player 项目记忆

> 本文件是项目级规则、长期约束、单一事实源与易复发坑的唯一入口。通用方法论、
> 本机硬件/设备/安装目录信息在 `~/.dsh/AGENTS.md`，不属于本文件。
> 引用技术事实前先对照代码或对应文档；详细调查与测量在 `docs/`，面向用户的说明在
> `README*.md` / `wiki/`，历史和被否方案在 `docs/memory/`。
> 本文件不记录一次性状态、待办、当前分支/PR/版本状态。

## 项目是什么

Linux 桌面视频播放器：**NVIDIA VFX SDK 实时超分/降噪、插帧和 SDR→HDR10**（`vf_vsr`、
`vf_vfg`、`vf_truehdr`，VFG 是默认后端；RIFE 是冻结的源码构建可选后端）。架构 =
`libmpv`（demux/decode/AV 同步/timing/VO）+ 本项目 mpv 滤镜 + Qt 6/QML 前端（Vulkan，
`vo=libmpv` 渲染到 Qt 场景图共享的 VkImage）。

滤镜链（`PlayerViewModel::vfOption()` 是真实来源）：

```
VFG 默认:  demux → decode → [deint] → [hwup] → [eye] → [rot] → [vsr] → [truehdr] → [vfg] → VO → Qt
VFG pre:   ... → [hwup] → [eye] → [rot] → [vfg] → [vsr] → VO（`--fruc-order pre`，不插 truehdr）
RIFE:      ... → [hwup] → [eye] → [rot] → [rife] → [vsr] → [truehdr] → VO
无 CUDA:   无 VFX 链；Dolby Vision 文件在 preload 钩子里另选 DV-only 链
```

`[deint]` 是 mpv 的 pre-filter；方括号里的其余项是本项目滤镜。GPU 帧保持在显存里，
NVDEC 硬解和软解上传后走同一条链。

## 工作铁律

1. **严格对齐 mpv**
   - 适用：修改 mpv 已存在的行为或接口（解码、VO、demux/播放列表、属性、日志、filter API）。
     先读 `third_party/mpv/` 对应实现，列出与当前实现的差异，再改。
   - 不适用：mpv 没有的项目自有功能（VFX 滤镜、Qt UI、VFX 安装器等）。
   - 不自行发明 mpv 没有的机制或"优化"；要偏离 mpv 语义，先向用户说明并获批。

2. **不用 QTimer 解决渲染/事件架构**
   - 适用：渲染唤醒、帧请求、媒体事件驱动。保持纯请求驱动：mpv update callback →
     queued wakeup → 条件 `requestRender()`，`QSG_RENDER_LOOP=basic`；不要加心跳、自主
     轮询或用 QTimer 推动渲染/事件。
   - 不适用：UI debounce、延迟保存、超时兜底等局部计时器（代码里已有这些用途）。

3. **字体样式冻结** — 不主动改 font family、size、粗细，除非用户点名。

4. **日志**
   - 默认 `all=info`；级别语义对齐 mpv（INFO=状态变更，VERBOSE=低频诊断，DBG=帧级）。
     调试用 `--msg-level all=v`（帧级 `all=dbg`），benchmark 用 `all=no`。
   - 不用 `log-file`（它把下限压到 DEBUG，绕过 `msg-level`）。
   - **本项目自己的日志一律英文**，不做 i18n；`third_party/mpv` 上游日志不改。
     UI/OSD 文案另走 `tr()/qsTr()`。

5. **视觉瑕疵先排除编码** — 遇到"涂抹/色块"先做 PNG 帧序列或 4:4:4 编码对照，再归因模型/引擎。
   yuv420p 色度下采样曾让三个引擎都被误判。

6. **不假设画面里"没有 X"** — 条件触发的处理项（抗色带、去抖、去噪、去块等）必须常开；
   "样本上看不出差别"不是关闭或省略的依据。要动这类项，只能用已知有该缺陷的最坏帧 +
   目标显示条件做并排比较。

7. **UI/QML 规则**
   - 适用：任何用户可见的 UI/QML 改动。纯后端逻辑改动不适用。
   - 只用项目已有设计语言、组件、配色和图标字形；项目里没有的形态先问用户。
     "只调色"不要顺手改几何或交互。
   - 弹窗用 `PopupBase`；**不加背景遮罩**（`Overlay.modal: Item {}`），调参时必须能看到画面。
     `modal: true` 只给必须独占输入的对话框（About、Url、TrueHDR 高级、VFX 安装提示等）；
     判断标准是"是否必须独占输入"，不要把它当成封闭名单。
   - 参数/选项弹窗不放解释句、状态说明或 SDK 默认值；系统决策对话框（如 VFX 下载）可以
     说明后果和许可。
   - 弹窗自己的表面要吃掉点击；点外部关闭弹窗的那一下也要吞掉，不能穿透到视频热区。
     现在由 `PopupRegistry.closed` + `videoClickArea` 处理。**不要靠把弹窗改成 `modal: true`
     解决**（会连 hover 一起挡，操作要按两次）。
   - 非矩形图形用 `Canvas`，不引可选的 `QtQuick.Shapes`（否则缺模块整窗白屏）。
     MDI 图标码点写成字面字符（> U+FFFF 不能写 `\uXXXX`）；组件宽度按内容算。
     QML 的目录 import 相对当前文件解析（`src/client/` 下写 `"ui/components"`）。
   - 新增/修改可见文案一律走 i18n（QML `qsTr()`，C++ `tr()` 且参数必须是字面量）。
     改完跑 `./scripts/update-translations.sh`，补 `vsr-player_en.ts` / `vsr-player_zh_CN.ts`，
     再跑 `./scripts/update-translations.sh --check` 和 `./scripts/precommit.sh`。
     lupdate 输入清单必须包含带 `QT_TRANSLATE_NOOP` 的 `FrucBackend.h` 和 `ui/components/*.qml`。
     验证以 .qm 中实际可查到为准，不只看 .ts。

8. **不做人类式工时估算，也不做"最小改动"式偷懒** — 不报"半天/两小时"等预算，不以
   "改动小"作为取舍标准；需要动几层就动几层。方案按依赖顺序拆成可验证步骤。

9. **PR 流程**
   - 适用：agent 创建或修改 PR 时。用户明确要求直接合并/推送时，以用户指令为准。
   - 一个 PR 一个主题；同一主题下为通过验收必须一起修的相邻问题在本 PR 收口，不能留半成品。
     确实必须拆分时，后继 PR 正文写清依赖关系、合并顺序与 `Depends on #NN`。
   - 有对应 issue 时正文写 `Closes #NN`；描述里贴可复现的验证命令与结果。
   - **不自行合并 PR**，不用 `--admin` 或 `--auto`；等用户明确批准/要求合并。

10. **版本号先对齐，再打 tag**
    - 适用：用户要求发版/打 release tag/改项目版本时。普通开发构建、`workflow_dispatch`
      测试构建不适用。
    - 先给出建议版本号与理由（功能新增 = minor，纯修复 = patch），**等用户确认后再打 tag**。
    - 版本号单一来源 = 根 `meson.build` 的 `project(version:)`；只在 GitHub Release/发布记录里
      留版本说明，不要往 AGENTS 写一次性版本状态。
    - release tag 必须打在 `master` 的提交上；不下 `workflow_dispatch` 测试时顺手创建 tag。

11. **发版说明（GitHub Release notes）**
    - 适用：准备/发布公开 GitHub Release。不适用于 commit message、开发记录或 handover。
    - 顺序：tag push → CI 构建并创建/复用 **draft** Release → 在 draft 里补/改 notes →
      人工检查后点击 **Publish**。notes 可以在 tag 之后才写好，但必须在发布前完成。
    - 发版说明的**唯一来源是 GitHub Release 正文**；不要在仓库里新增 `CHANGELOG.md` /
      `docs/release-notes/...`，也不要把全文复制到 README/wiki（只链接 GitHub Releases）。
    - 必须覆盖 `上一个 tag → 本次 tag` 的全部变更，不能只看最后一个 commit；squash 合并时
      以 diff 为准。
    - 必须中英文双语（先中文全文，`---` 后英文全文）。
    - 只写用户能感知的行为/结果/限制。每条"修复"必须在上一版能复现（`git checkout` 验证）；
      新功能过程中引入的问题写进"新功能"节。实现细节、Popup 生命周期、shader 调参等不写。
    - 包结构变化以产物为准（`tar -tJf`、生成的 `COMPONENTS.md`），不照抄上一版 README。
    - 工作流不写 notes、不发布 Release；已发布的 Release 不会被工作流修改。

12. **文档归档**
    - 适用：写入以后还要查的知识或一段工作交接时。
    - 归宿：用户决策/长期约束/易复发坑/单一事实源 → 本文件；调查过程/实测数据/参数区间/
      复现步骤 → `docs/<topic>-investigation.md` 或 `-research.md`；历史教训/被否方案 →
      `docs/memory/`；用户使用说明 → `wiki/`。
    - `docs/handover/` 只放临时交接，已被 `.gitignore` 排除，不随仓库分发。只有用户要求或被
      中断需要交接时才写；文件名带日期，过期就重写或删除。不要把长期知识留在交接里。
    - 交接的最小结构：一句话状态 → 仓库/分支/PR 现场 → 待办（谁做）→ 验证命令 → 下一步 →
      已知坑链接。新增长期结论时先按上面的分类归档，再在交接里链过去。
    - 不要写 `[[Obsidian]]` 式链接或指向被忽略路径的链接；公开文档不引用 `docs/notes/`、
      `docs/handover/` 这类本地目录。

13. **测试/调试的桌面资源授权**
    - **先问再做**：任何会启动播放器 UI、注入键盘/鼠标、抓取或切换窗口焦点、使用音频、
      占用副屏的测试/脚本（如 `tests/hotkeys/test_*.py`、`tests/fs_stress.sh`、交互式播放）。
      跑前说明测什么、占用什么（窗口/键鼠/音频/焦点）、大概多久，并等用户允许。
    - **不必再问**：用户明确要求做的验证/调试（只覆盖其指定范围）；构建、打包、CI/workflow
      调试；静态检查（`precommit.sh` 的 qmllint、`tests/hotkeys/check_keys.py`、check-deps、
      readelf、tar、sha256）；`--help`；隔离 HOME 的安装/CLI 冒烟检查。
      `check_keys.py` 是静态检查，虽在 `tests/hotkeys/` 下但不注入按键、不需要窗口。
    - 用户只说"确认产物可用"时，只做该范围内的检查，不擅自扩大到 UI 播放/GPU 画面测试。
    - 跑完只汇报结果；受控桌面测试失败就停下说明，不要反复重跑到看起来变绿。
      明确要求调试的构建/CI 失败则继续定位和修复（2027-01-01 用户确认这属于"调试"，不是
      本条的桌面测试），但不得借机运行未授权的桌面测试。
    - 不确定某个命令是否会占用桌面资源时，先按"需要授权"处理。

14. **临时产物**
    - 适用：我们生成的编译树、解包目录、探针、日志、下载、缓存等临时产物。一律放项目内
      `build/`（已 `.gitignore`），不要放 `/tmp`（本机 `/tmp` 是 tmpfs，重启即失）。
    - 例外：程序运行期的 IPC socket（如 `/tmp/vsr-player.sock`）、用户自己的文件不算。
    - 用完即清；需要长期保留的结论移到 `docs/`，不要让 AGENTS/文档依赖 `build/scratch` 里的证据。
    - **绝不 `meson setup --wipe build`**：它会清空整个临时产物根。要重建只对具体子构建树
      （如 `build/mpv`、`build/client-...`）执行 wipe，先 `ls build/` 看清内容。

15. **语言**
    - 新写/修改的代码注释、commit message、PR/issue/review、面向外部协作者的交流用英文。
    - 面向用户的 `README*.md` / `wiki` 保持双语；发版说明按第 11 条双语。
    - 本文件与内部 `docs/` 可继续用中文；历史中文注释不批量重写，只在改到那段代码时顺手翻。
    - 与用户的对话用中文。

16. **写操作/发布授权**
    - 只有用户明确要求才做：commit、`git push`、创建/移动 tag、创建或发布 GitHub Release、
      合并 PR、触发 `workflow_dispatch`。修改文件、只读调查、构建和静态检查不需要授权。
    - 一条授权只覆盖它指定的动作（"改完"不等于"可以推送/打 tag/发版"）；发版前还要满足
      第 10、11 条。

## 架构与单一事实源

- **mpv 基座 = v0.42.0**（`third_party/mpv/MPV_VERSION`、`scripts/build_mpv.sh` 的 pin
  `b0841e8c4d156b8403dc1876c6cbd9011eb583f3`）。`third_party/mpv` 是只读基座；`src/mpv/`
  是 overlay。改 mpv 代码只改 `src/mpv/`，然后 `./scripts/build_mpv.sh`（合并到 `build/mpv`）
  再 `ninja -C build`；只跑 ninja 会静默沿用旧副本。
- 上游 0.42.0 已把 `rgb10a2` 映射到 `IMGFMT_X2BGR10`；**没有**本地的
  `src/mpv/video/out/placebo/ra_pl.c` 补丁，不要恢复。
- **渲染**：GUI 线程同时是渲染线程。播放中不要在 GUI 线程同步调用 `mpv_get_property` /
  `mpv_set_property` / `mpv_command`（会与解码线程互锁）；用观察器缓存、事件线程读取或
  `*Async`。启动 idle（core 空闲、无解码线程）的同步调用可保留。
  `Video` 是纯请求驱动的 Vulkan 渲染；不要无条件 `update()`/post 帧请求。
  benchmark 的 `setBenchmarkUnthrottled()` 是唯一例外，不要接到正常播放。
- **终端输入 = 播放列表**：位置参数与 `--playlist <file|->` 按出现顺序登记；目录/ISO/BDMV
  的原生展开交给 mpv，不在客户端做目录扫描。播放列表条目名只来自 mpv；持久化用 m3u8
  快照（`#EXTINF` 名称），不要恢复客户端的路径→名称表。
- **单一事实源**：
  - 快捷键：`src/client/Keymap.cpp`（表）+ `src/client/KeyRouter.cpp`；QML 不声明
    `Shortcut`、不直接比较应用按键；`tests/hotkeys/check_keys.py` 与 precommit 检查一致性。
  - 时间文本：`src/client/TimeFormat.h`（≥1 小时 `h:mm:ss`，否则 `m:ss`）；QML 用
    `viewModel.formatTime(ms)`，不要另写换算。
  - 应用版本：根 `meson.build` 的 `project(version:)` → `vsr-version.h`/`appVersion`；
    不要手写版本号到 QML。
  - 应用图标：`data/vsr-player.svg`，`scripts/render-icon.sh` 生成 PNG，About 内嵌同一 PNG。
  - VFX wheel 版本与 SHA-256：`scripts/install.sh` 和 `src/client/VfxInstaller.cpp` 两处保持同步。
  - 滤镜链、默认值、后端选择：`src/client/PlayerViewModel.cpp`（`vfOption` 等）与
    `src/client/FrucBackend.h`；文档与注释不可替代这份代码。
- **桌面入口 Exec 必须使用 `%U`**（多文件/多 URL 一个进程）；不要改回 `%f`。
- **AppImage 的 `--` 语义**：uruntime 消费第一个 `--`，传 mpv 选项写
  `-- -- <mpv-opt ...>`；安装版/直接 AppDir 用单个 `--`。不要维护自定义 runtime。

## 关键子系统约束

### 插帧与 VFX 运行时

- **后端**：默认 VFX VFG（`VideoFrameGeneration`；UI 倍率 Off/×2/×3/×4，质量
  low/medium/high，`--fruc-max-fps` 48/60/120 **默认 60**，VFG-only）。
  RIFE（TensorRT）已冻结，仅源码构建可选：唯一引擎 full FP16，模型 4.26 v2，lite 已拆除；
  `--fruc` 对 RIFE 是目标帧率 40/48/60（及 benchmark 倍率 2/3/4），没有 max-fps。
  `--fruc-order pre` 会把 VFG 放到 VSR 前并**关闭 TrueHDR**；不要用"在链尾插帧"的方案。
- **无自动性能降级**：VFG 的输出帧率由显式 max-fps 控制；VSR/VFG 超预算时按已确定的
  丢帧策略运行，不按成本自动降档或自动关闭滤镜。完整历史见 `docs/memory/fruc-auto-degrade-removal.md`。
- **VFG 热更新**：输入尺寸变化必须重建引擎并作废上一帧（不能沿用未初始化缓冲）；VFG 的
  输入尺寸不能只 SetU32 热更新。VSR 则保留引擎：seek/切回 passthrough/切输出尺寸不要销毁
  引擎（软解换 context 的情况除外）。所有链重建必须恢复当前运行期选项（rot/eye 等）。
- **VFX 运行时**：可选、不随包分发。用户从 NVIDIA 官方索引下载固定
  `nvidia-vfx 0.2.1.0`（SDK 1.3.1.0，校验 SHA-256）；安装器会先显示 NVIDIA 许可提示，
  GUI 也只在用户点击 Download 后下载，不代用户接受条款。包内不附带 VFX 许可文件；
  wheel 中的许可文件保存到用户目录。安装路径：`~/.local/lib/vsr-player/`、
  `~/.local/nvidia_vfx.libs/`、`~/.local/share/vsr-player/licenses/nvidia-vfx/`（AppImage 相同）。
  再分发边界：按随 wheel 的 SLA §8.5/§17.12 与 AI Product-Specific Terms §1.1.3/§1.7，
  相关限制/随附要求针对包含或分发 Software 的 Customer Product；当前不捆绑因而不触发，
  但任何未来捆绑/再分发必须先重新评估。不要把 NVIDIA 许可文件复制进本项目发布包。
- **VFX 提示**：不要把 VFX 叫成 "optional" 来弱化核心能力；提示要表达"播放器不下载也能用，
  但 VSR/FRUC/TrueHDR 不可用"。不要在启动时静默下载。启动提示的跳过选项会持久化，
  手动打开 VFX 面板仍可重新下载。
- **CUDA 动态加载**：`src/mpv/video/filter/cuda_dyn.c` 以同名符号转发 dlopen 的
  `libcuda.so.1` / `libnvrtc.so.13`；`libmpv.so.2` 不得 NEED libcuda/libnvrtc。不要加回
  `-lcuda`/`-lnvrtc` 或静态链接。`vfx_loader` 同样 dlopen VFX 库；无 NVIDIA 驱动时整条链直通。
- **VFX 失败策略**：SDK 缺失 → 直通 + 禁用 VFX 面板；资源不足/驱动错误/引擎失败 →
  停止播放并显示失败卡（除非该引擎错误按当前空闲显存判定可直通）。不做预防性显存检查，
  不静默降级，不对主机 OOM 做兜底。失败日志用结构化 `vfx-error` 行。

### HDR、TrueHDR、Dolby Vision

- **10-bit**：VFX 1.3.1 的 VSR/VFG 以 RGB10A2 处理，8-bit YUV 源在滤镜内提升；TrueHDR
  的 YUV 输入也转 RGB10A2。8-bit RGB 直入 TrueHDR 保持 8-bit；RGBA/F16（scRGB）输出未接。
- **HDR 上屏**：只在内容 HDR × 显示 HDR 的 Vulkan 路径切 HDR10（10-bit；SDR 输出仍
  tonemap 为 8-bit）。显示能力读 Wayland surface preferred 描述，不用 Qt 的 HDR 判定；
  mastering/max-CLL 元数据来自 mpv，不把合成器亮度当 max_luma。相关测量和细节见
  `docs/hdr-pipeline-investigation.md`。
- **TrueHDR**：默认关闭、用户显式开启；SDR 屏也能开（结果仍会 tonemap 回 SDR）。SDK 1.3.1
  起支持 RGB10A2 输入；旧 SDK 回退 RGBA8。失败/不适用时不能声称已生效；OSD
  `Source` / `Output` / `TrueHDR` 各行语义不能互相越位。
- **Dolby Vision**：RPU reshape 必须在第一次 YUV→RGB 时做（`vo_gpu` 本身忽略 DV）。四条
  路径：有 CUDA 走 NVRTC；无 CUDA 走 `vf_dovi_vk`（dmabuf）→ lavfi libplacebo → `vf_dovi`
  软件。算法与 profile 无关；输出固定 PQ/BT.2020 并清掉 dovi 元数据；自建输出帧必须
  ref `mpi->dovi` 并重设 `params.repr.dovi`；reshape 不做 tone mapping。DV 的预览/缩略图
  不要用 `dovi_vk` 导出帧（tiled dmabuf 不能按线性读）。细节见该主题文档与代码注释。
- **色彩/显示能力**：`*_dovi`、HDR 输出、OSD 等由代码中的单一判定驱动，不要另处重算。

### 3D 与单眼

- 片源布局/全半是**片源属性**，不持久化；`J/K/L` 分别切布局、眼序/选眼、全半。
  输出方式（关闭 / 眼镜 3D / 单眼 2D）、片源格式、选眼三项互相独立（不联动）；
  眼镜模式下的换眼只走 `K`，不放菜单。
- 单眼 2D 必须先在链前裁成单眼（CUDA `vf_eye`；无 CUDA 用 mpv `video-crop` +
  aspect override），VSR/VFG 再按单眼画幅工作。单眼 `full/half` 的缩放语义见 wiki；
  不要仅靠像素宽高比，因为 VSR auto 仍按源帧尺寸算。
- 3D 双窗口：presentation 窗口只出画面；control 窗口负责 UI/输入/菜单。窗口层级与
  focus 处理见 `main.qml`/`StereoController`；不要把 presentation 窗口当作 UI 主窗口。
- 3D 两屏测试的目标屏必须是非主屏；测试工具会抢窗口/键鼠，遵守第 13 条。

### 客户端状态与交互

- **无参数启动 = idle**：恢复上一次播放列表（只排队、不载入媒体）；按播放才载入并续播。
  命令行给媒体、`--playlist` 或显式 `--pause=yes` 才立即载入。不要恢复"启动即载入再暂停"
  的旧行为。状态见 `mediaPhase`（`0 idle / 1 opening / 3 failed` 实际都在用；prewarm 也走 1）。
- **移除/清空**：播放列表前进由 mpv 的 `playlist-remove` 决定；空列表/idle 不能"复活"
  已删除条目。`playlist-clear` 保留当前项，清空必须另删；删除文件走 `gio trash`，失败则
  保持列表并记错。启动 idle 的历史见 `docs/memory/startup-idle-policy.md`，其余以代码/测试为准。
- **连续 seek 门控**：方向键/进度条 burst 不等同于逐键执行；客户端用播放重启事件 +
  运行期 seek marker 协调，保证每步出帧。不要改回只依赖 `seeking` 属性或原生关键帧 seek。
  marker 不能在首个目标帧立即清除（mpv 会回喂帧）。细节与实测在代码注释/历史记录。
- **重建继承**：会改变输出尺寸的 rot/eye 选项最近一次运行期值必须在滤镜实例重建后继承；
  链串只作初值，不能把当前运行期状态覆盖回去。
- **设置/记忆**：全局 QSettings 存 VFX/TrueHDR 参数、音量、循环、界面开关等；
  `speed` 不持久化（session-only）；`watch_later` 只记 `start`；按文件记忆在
  `track-memory.json`（aid/vid/sid/sub 外部字幕/延迟/网络流等，LRU 10）。旧设置键在启动时迁移/清理。
- **网络视频**：yt-dlp 流的自动匹配默认开启（不超过主屏物理短边的分辨率、优先 GPU 可硬解
  编码）；自动降质是显式 opt-in，不要恢复无条件自动降级。预览复用主实例已解析的流信息，
  不第二次跑 yt-dlp。
- **光盘**：0.42 起 `.iso`/BDMV 是一个播放列表条目，盘内 title 作为 edition 出现在
  「标题」面板；BDMV/HDMV 和 BD-J 菜单用 mpv 能力。**不做内建 MVC 解码**（3D 蓝光先离线转
  SBS/TAB）；转换脚本以 3D wiki 页的公开 gist 为准，仓库里没有 `tools/mvc2sbs`。
- **缩略图**：悬停单帧预览；不做 filmstrip、不做 storyboard 预生成。预览在子进程
  （`--preview-worker`）运行，父进程保留主播放；范围和限制在 `docs/seekbar-thumbnail-research.md`
  （其早期进程内方案已被取代）。面板/DPI/重试等以现行代码为准。
- **反交错**：使用 mpv 原生 `--deinterlace=no|yes|auto` 与 `send_field` pre-filter
  （硬解走 bwdif_cuda）；不要另写反交错。`auto` 可能把逐行误判为隔行；判断是否生效看输出
  帧率（隔行场率会翻倍），不要只看日志瞬间的 filter graph 警告。UI 三档为 Off/Auto/Force。
- **UI 层叠**：普通 Item 只靠声明顺序；Popup 的 z 只在 Popup 间比较。ToolTip 必须高于面板。
  同层不要为微小差别拆 z。额外层级规则见 `src/client/ui/` 代码与注释。

## 构建、打包与发布

- **公开产物只有两个**：standalone 压缩包（薄包）和 x86_64 AppImage。`--variant=full` 的
  构建路径仍留在 `build_release.sh` 里作历史/内部用途，**不再分发，也不得在 README、wiki、
  安装器或错误提示里推荐用户下载/使用 full 包**；缺库/缺 FFmpeg/缺 Qt 时指向 AppImage 或源码构建。
- **发布环境**：两者都在一次性标准 Arch 容器里构建（基线 x86-64，不用 CachyOS 的 x86-64-v3
  主机）；使用 Qt 官方 6.12.1。standalone 必须清掉构建期的 `/opt` Qt RUNPATH、不得捆 Qt；
  AppImage 自带 Qt/FFmpeg/Mesa/用户态栈。源码构建可用 Qt 6.11+，预编译 standalone 需宿主 Qt 6.12+。
- **构建命令**：
  - 源码构建是优先路径（产物天然匹配本机库）；预编译包供不想编译的用户使用。
  - `./scripts/build-from-source.sh`：依赖自检 → 构建 → 安装到 `~/.local` → 记录快照；系统库
    升级后重跑它。
  - `./scripts/build_release.sh --variant=standard`（默认）产出 standalone 压缩包；
    `./scripts/build_appimage.sh` 产出 AppImage；`./scripts/appimage-check.py <AppDir>` 做静态门禁。
  - `scripts/build_mpv.sh` 合并 overlay 并构建 mpv/filters；`ninja -C build` 只编客户端，
    不会重建 mpv。
  - `./scripts/check-deps.sh` 检查构建快照与系统库漂移。
- **AppImage**：quick-sharun + uruntime；固定版本见 `scripts/build_appimage.sh` 头部。包内不带
  NVIDIA 驱动/VFX；宿主只保留内核/固件、NVIDIA 驱动、桌面/音频服务、系统 CA。硬依赖硬件
  Vulkan 1.4，**不做软件 Vulkan/llvmpipe 回退**。`scripts/appimage-check.py` 检查 NEEDED 闭包、
  glibc 组件、NVIDIA/VFX 库缺失和 ISA 基线；构建容器需要官方 Qt、CUDA 13.5.1、libdvdread
  7.1.1、无 LLVM 的 Mesa（具体以 workflow/脚本为准）。`AppDir/.env` 必须导出
  `LC_NUMERIC=C`（mpv 库要求；GUI 进程内会设，但 `mpv-vsr` CLI 和预热子进程靠环境继承）。
  **系统文件选择器**：`QtQuick.Dialogs` 在 Linux 通过平台主题取 native helper；AppImage
  必须带官方 Qt 的 `plugins/platformthemes/libqxdgdesktopportal.so` 并设
  `QT_QPA_PLATFORMTHEME=xdgdesktopportal`，KDE/GNOME 才会走 xdg-desktop-portal 的系统选择器
  （见 `appimage-check.py`）。`Qt.labs.folderlistmodel` + `libQt6LabsFolderListModel.so.6`
  仅作无 portal 桌面的 Qt Quick fallback，不要把它当作系统选择器方案。
- **Qt 6.12.0 补丁**：只有宿主 Qt 恰为 6.12.0 时才把打过补丁的 `libQt6Quick`/`libQt6Gui`
  放进 standalone；Qt ≥ 6.12.1 跳过。只有实际捆绑修改库时才把
  `licenses/QT-MODIFICATION-NOTICE.md` 放进包。
- **GitHub Actions**（`.github/workflows/linux.yml`）：只有两种触发——
  `workflow_dispatch`（手动测试）和 `push` 的 `v*` tag（发布；build 前验证 tag 指向的提交在
  `master` 上）。分支 push、PR 和其他 tag 都不触发。两种触发都构建 standalone + AppImage
  （同一 Arch 容器，AppImage 复用 standalone 的 mpv/client 构建树）。
  `release` job 只在 tag push 后运行：若该 tag 无 Release 则自动创建 **draft**；已有 draft
  则复用并保留 notes；上传 2 个包 + 2 个校验和（4 个文件）。不写 notes、不发布；已发布的
  Release 拒绝修改。没有 `environment` 审批门（人工 publish 就是审核点）。
- **Release notes**：见第 11 条；不存仓库，不在 workflow 中生成或同步。发布前在 GitHub
  draft 里填写/修改。
- 打包说明/组件清单以构建产物（`COMPONENTS.md`、`tar -tJf`）为准，不要抄旧 README 的版本/
  体积数字。

## 验证与调试

- 调试日志默认 stderr；需要逐帧时用 `-- --msg-level all=v`（AppImage 用
  `-- -- --msg-level all=v`）。`--benchmark` 无窗口、静默（`all=no`），用于吞吐测量；
  其启动会禁用 preview worker，避免第二个解码进程污染结果。
- 不需要上屏的检查优先走 RPC/命令行；e2e/RPC 的入口与测试清单见 `wiki/Development*.md`、
  `tests/` 目录及 `scripts/precommit.sh`。提交前按第 7 条运行 `precommit`。
- 产物验证：用 `build/scratch/` 解包，用隔离 `HOME`/`XDG_*` 安装或启动，不覆盖真实
  `~/.local`；检查 sha256、`tar -tJf`、`readelf`/`ldd`、`--help`、隔离 HOME 的 `--no-vfx` 安装。
  运行播放器/UI、注入键鼠、占音频的测试按第 13 条先问。
- 需要长期保留的实测结论放 `docs/`；不要只在 `build/scratch` 留证据后在文档里引用它。
- 本机 GPU/驱动/显示器/输入样本等事实放全局 `~/.dsh/AGENTS.md`，不写进本文件。

## 文档地图

- `README.md` / `README_zh.md`：用户功能、安装、前置要求；发布内容链接到 GitHub Releases。
- `wiki/`：用户手册（安装、用法、视频处理、3D/单眼、蓝光、排查、开发）；源文件在
  `wiki/*.md`，由 wiki 发布。
- `docs/`：工程调查与设计记录；带"历史/已取代"标记的旧结论以当前代码和本文件为准。
  `docs/memory/README.md` 是历史档案索引。
- `docs/third-party-setup*.md`：源码构建时准备 NvVFX/mpv/TRT 等第三方材料；VFX 运行时不由
  项目分发。
- `docs/notes/` 与 `docs/handover/` 被 `.gitignore` 排除，是本地临时/交接资料；不要从公开
  文档链接它们。
- 发版操作：GitHub Release draft + workflow；现状与限制由 `README`/`wiki` 指向 Releases。
