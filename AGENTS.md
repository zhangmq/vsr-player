# AGENTS.md — vsr-player 项目记忆（DeepSeek Harness 版）

> 本文件由 DeepSeek Harness 转写：来源 = 开发机上的 Claude Code 会话记忆（已筛选：保留知识/经验类 6 个主题，移除过程性/过期记录；清洗隐私/密钥后拉入仓库 `docs/memory/`）+ 原 `CLAUDE.md`（已于 2026-08 删除，信息脱节），并已对照 master 代码（`7bae9ce`）修正其中的失效/冲突信息。
>
> **本文件是项目的唯一权威指令**。原 CLAUDE.md 含未同步的过时内容与幻觉断言历史（modeset、Wayland embedding 两处已被证伪），删除后不再有冲突源；引用任何技术事实前，仍先对照代码验证（通用"证据优先/结论先验证"原则见 `~/.dsh/AGENTS.md`）。

## 项目是什么

Linux 桌面视频播放器：**NVIDIA VFX SDK 实时 AI 超分 / 插帧 / SDR→HDR10 上变换**（VSR / VFG / TrueHDR，默认链路）+ **冻结的 RIFE 插帧后端**（TensorRT，仅源码构建可选）。架构 = **libmpv**（demux/decode/AV 同步/timing/VO 全交给 mpv）+ 自定义 mpv 滤镜（`vf_hwup` 软解上传、`vf_vsr` 超分、`vf_truehdr` 上变换、`vf_vfg` 插帧）+ Qt 6/QML 前端（Vulkan，`vo=libmpv` 渲染到 Qt 场景图共享 VkImage）。很可能是首个直接调 VFX SDK（非驱动级 RTX VSR）的开源 Linux 播放器。

滤镜链：`demux → decode → [deint] → [vf_hwup] → [vf_rot] → [vf_vsr] → [vf_truehdr] → [vf_vfg] → VO (libmpv) → Qt scene graph`
（`deint` = mpv 自己的反交错 pre-filter；`rot` = 我们自己的 CUDA 零拷贝旋转，见「旋转」一节；冻结的 RIFE 构建用 `hwup → rot → rife → vsr`，链尾不加 vfg）

## 工作铁律（用户明确要求，违反会被纠正；通用方法论已迁移至 `~/.dsh/AGENTS.md`，此处仅项目特定规则）

1. **严格对齐 mpv 参考实现**——改任何逻辑前先读 `third_party/mpv/` 对应源码，列出差异再改；不自行设计、不加"优化"。mpv 没有的东西不加（除非用户明确要求）。
2. **不用 QTimer 解决渲染/事件架构问题**——业务触发器不解决架构问题；唤醒/驱动走框架生命周期钩子。
3. **字体样式冻结**——不主动改 font family/size/bold，除非用户点名。
4. **日志纪律**——默认只输出 info 及以上（`all=info`）；级别语义对齐 mpv（INFO=状态变更/VERBOSE=低频诊断/DBG=帧级）；调试用 `--msg-level all=v`（帧级 `all=dbg`），benchmark 用 `all=no`。**不要用 `log-file`**（下限 MSGL_DEBUG 会绕过 msg-level 刷屏）。
   ⚠ **日志一律用英文，不做 i18n**（用户 2026-10-22 明确要求）：日志是给 issue/bug 报告和跨语言 grep 用的，
   跟着桌面语言变会让上游反馈里出现无法检索的中文；OSD/UI 文案仍走 `tr()`/`qsTr()`。改动范围 =
   我们自己的日志（`MLOG_*`、滤镜里的 `MP_INFO/WARN/ERR/VERBOSE/DBG`、`fprintf(stderr, …)`、
   `CudaProbe`/`HdrOutput` 里拼进日志的 reason 串）；**mpv 上游自己的日志不动**（`third_party/mpv`）。
   注释与提交信息自 2026-11-20 起也用英文（见第 15 条）；历史部分不批量重写。
5. **视觉瑕疵先排除编码**——任何"涂抹/色块"先出 PNG 帧序列/444 编码对照，再归因模型/引擎（yuv420p 色度下采样曾致 3 个引擎全被误判）。
6. **不假设画面里"没有 X"**（2026-10-18 用户纠正）——我们处理的是视频，逐帧逐镜头变化：**条件触发的处理项**（抗色带/去抖/去噪/去块等）必须常开，恒定成本+条件收益是设计意图；"样本上看不出差别/逐位无差异"**不构成**关闭或省略的依据。要动这类项，只能用**最坏帧**（已知有该缺陷的素材）+ 目标显示条件下的并排结果来判。
7. **UI 不自由发挥**（2026-10-18 用户要求）——做界面只用项目里**已有**的设计语言/组件/配色：弹窗用 `PopupBase`、
   两态开关用分段按钮（本项目没有 Switch）、滑块配色照 `ProgressSlider.qml`（轨道 `#44ffffff`／已填充
   `#e0e0e0`／滑块 `#ffffff` 14×14 r7）、图标用项目图标字体里**已存在**的字形（先查 cmap 再选）。
   项目里没有的形态**先和用户沟通**，不要自行发明；"仅调配色"就是只动颜色，不要顺手改几何/交互。
   ⚠ **弹窗一律不加背景遮罩**（用户 2026-10-18 要求）：`PopupBase` 里 `Overlay.modal: Item {}` ——
   调参弹窗必须随时能看到画面效果，半透明调暗层会干扰判断；`modal: true`（挡外部点击）保留。
   ⚠ **弹窗的点击不能漏到窗口的"画面点击热区"**（2026-12-01，用户报"关右键菜单顺手把播放切成
   暂停"）。两条规则：① **弹窗自己的表面**（背景/内边距/行间空白）用 background 里的 MouseArea
   吃掉点击（`PopupBase`、`ContextMenu` 主面板与二级面板、`PlaylistPanel` 各一处）；
   ② **点外部关窗的那一下**用一次性标记吞掉——Qt 在把 press 交给下面 item 之前就关掉了弹窗
   （`qquickpopup.cpp: handlePress → tryClose → blockInput`），按下时 `popups.anyOpen` 已是 false，
   所以由 `PopupRegistry::closed` 同步打标记，`videoClickArea` 在 onPressed 里拒掉本次按压。
   ⚠ **不要为此把弹窗改成 `modal: true`**（2026-12-01 复核）：Qt 的 `blockInput()` 连 hover 一起挡，
   而且所有弹窗会变成"点一下只关窗"的墙——音量弹窗开着时点画质按钮、调参时拖进度条都要按两次。
   `modal: true` 只用于 About/Url/TrueHDR 高级弹框这类确实要独占输入的场景（它们靠空 Item 遮罩
   保持"不压暗画面"）。
   ⚠ **码点写成字面字符**：`\uXXXX` 只吃 **4 位**十六进制，而 MDI 码点普遍 > 0xFFFF
   （`mdi-tune` = U+F062E）→ 写 `"\uF062E"` 会解析成 U+F062 + 字母 "E"（现象：按钮里
   一个豆腐块 + E）。查图标用 `docs/icon-cheatsheet.html`（MDI v7.4.47 全表，可搜索/复制字形）。
   ⚠ **组件宽度按内容算**：`SegToggle` 内部是两个 56 宽按钮（+6 间距 = 118），调用处写
   `width: 88` 会让视觉内容**溢出到相邻控件**（实测：高级图标按钮与开关重叠）。
   ⚠ **非矩形图形用 `Canvas` 画，不要引 `QtQuick.Shapes`**（2026-12-01）：Shapes 是**可选**
   QML 模块（Debian 等发行版单独分包 `qml6-module-qtquick-shapes`），standard 包依赖系统 Qt，
   引它等于给用户加一条装不上就整窗白屏的依赖；Canvas 属于 QtQuick 本体（`import QtQuick`
   即得）。先例 = 进度条悬停的三角箭头（`ui/ProgressSlider.qml`，10×5，`antialiasing: true`）。
   ⚠ **QML 的目录 import 相对**当前文件**解析**（2026-12-01 踩过）：`src/client/ui/*.qml` 写
   `import "components"` 对（同目录下有 `components/`），但 `src/client/` 下的文件必须写
   `import "ui/components"`——写错不会编译失败，而是运行期 `module "components" is not
   installed` → **整个组件加载不出来**（3D 热键帮助面板就这么整块消失，OSD 还照常显示，
   看着像"被别的层挡住"）。`precommit.sh` 的 qmllint 步骤已把这类 import 错误列入致命项。
   ⚠ **弹窗里不写说明文案**（用户 2026-10-18）：项目其它选项也都没有解释性文字——
   只留控件标签/标题/单位；"SDK default xx"、"following panel"、状态解释句这类全部去掉，
   参数含义与默认值写在代码注释/文档里。tooltip 也保持项目风格的一句话（如 "Advanced"）。
   ⚠ **新增 UI 文案必须走 i18n**：QML 里一律 `qsTr()`；改完跑
   `./scripts/update-translations.sh`（= `lupdate -no-obsolete` + 完整输入清单），再补两份译文并
   `ninja -C build`（meson 的 custom_target 跑 `lrelease` → `<build>/src/client/*.qm`，`main.cpp`
   按 locale 经 `VSR_TRANSLATIONS_DIR` 载入；日志会打 `translation: vsr-player_zh_CN`），最后
   `./scripts/update-translations.sh --check` 验收。
   ⚠ **提交前主动跑 `./scripts/precommit.sh`**（用户 2026-11-02：不要 git 钩子，由 agent 主动查）：
   它一把跑完 lupdate → 检测 .ts 是否被改动（改动 = 有新增/变更文案，必须补译文）→
   `ninja -C build`（lrelease 刷 .qm）→ `--check` → 用 `lconvert` 反查 .qm 里新文案是否真的编进去。
   只看 .ts 不够：`vanished`/漏 lupdate 输入的条目在 .ts 里查得到但 .qm 里没有，运行期静默回退英文。
   ⚠ **输入清单必须包含带 `QT_TRANSLATE_NOOP()` 的头**（当前 = `src/client/FrucBackend.h`）：
   C++ 侧用 `tr(变量)` 翻译档位标签（`frucModel`/`frucQualityModel`/`frucMaxFpsModel`），
   字符串靠 `QT_TRANSLATE_NOOP("PlayerViewModel", "…")` 标记——lupdate 没吃这个头就看不到它们，
   条目会 `vanished` → 不进 .qm → **运行时静默回退英文**（2026-10-22 用户报"UI 里插帧选项
   没做 i18n"：Off/Low/Medium/High 与各档位标签全英，就是这么漏的）。脚本的 `--check`
   会拿源码里的 `tr("…")/qsTr("…")/QT_TRANSLATE_NOOP(…)` 字面量逐个对 .ts，比数 vanished 更准。
   ⚠ 别漏 `ui/components/*.qml`：新组件（SegToggle/ParamSliderRow）是**独立 context**，
   lupdate 不给这些文件就永远没有译文。lupdate 会顺带刷新所有 `<location line=…>`（diff 大是正常）。
   ⚠ **`tr()` 的参数必须是字面量**：写成 `tr(t)`（t 是形参）lupdate 扫不到 → 该条目被标
   `type="vanished"` → **lrelease 不编进 .qm** → 运行时 `tr()` 查不到 → 回退英文。
   2026-10-18 实测（用户报"插帧的 UI 国际化没做干净"）：`osdTextString()` 的 `tag()` 用
   `tr(t)` 收标签 → 整个 OSD 标签（源/输出/超分/**插帧**/解码器…）全英文，而 .ts 里译文
   其实一直有（只是 vanished）。修法 = 在**调用点**写 `tag(tr("FRUC"))`，lambda 只做宽度对齐；
   改完必须跑 lupdate（条目会从 vanished 复活并保留原译文）+ lrelease，用
   `lconvert -i x.qm -o -` 反查确认译文真进了 .qm（**不能只看 .ts**）。
8. **不做人类式工时估算，也不做"最小改动"式偷懒**（2026-10-27 用户要求）——你是按 token
   写代码的 agent，不是人：
   - **不说"半天/一天/约两小时"**，也不用"工作量"来给方案排序或劝退；
   - **不以"改动小/省事"为取舍标准**：不跳过需求里的部分、不留下半成品路径、不为了少改
     几个文件而把逻辑塞进不合适的位置。需要动几层就动几层（滤镜/客户端/UI/文档一起对齐），
     实现要对得起规格；
   - 方案只按**依赖顺序**拆成可执行步骤，每步给出**可验证判据**（能跑的命令 / RPC / 日志行），
     做完即报结果。

9. **PR 流程（2026-11-03 用户明确纠正）**——PR 开好就**停**，不要自己合并：
   - **不许** `gh pr merge --admin` 绕过 `REVIEW_REQUIRED`，也不许 `--auto` 抢跑；
   - 等用户 review/批准后再合并（合并动作由用户点头后的那一步做）；
   - **PR 描述里必须写 `Closes #NN`**（2026-11-16 教训）：PR #60 只在正文提到 #57、
     没写关闭关键字 → 合并后 issue 既没自动关闭、也没建立 PR 关联；事后把
     `Closes #57` 补进**已合并** PR 的正文，关联能补上（实测有效）。
   - **一个 PR 要把主题内的连带问题一起解决完**（2026-11-29 用户明确要求）：
     同一个主题下发现的相邻缺陷、文档、文案、测试、安装/打包影响，都在**这个 PR**
     里收口——不许留"下个 PR 再说"的尾巴，也不许只改一半就让别人 review。
     自检标准：**用户照着 PR 描述验收时，不会因为缺一块而必须再开一轮**；
     描述里写了的行为，代码/文案/测试/文档四处都得对得上。
   - **确实必须拆分的例外（2026-11-29 用户补充）**：只有在改动面/风险确实要分开时才拆
     （例如行为修复与需要单独长测的架构改动）。这时后继 PR **必须在描述里写明前置条件**：
     依赖哪个 PR/分支、合并顺序、以及"在本 PR 合并前不能单独合并/发布"，正文放一行可检索的
     `Depends on #NN`。不写前置条件的拆分 = 让人以为它能独立合并，等于把连带问题丢掉。
   - 一个 PR 一个主题，描述里贴验证输出（测试命令 + 关键断言结果）；
   - 当天就犯过：L1/L2 键位重构的 PR #55 建好 2 分钟内用 `--admin` squash 合并，
     分支保护本来就是"必须 review"，绕过它等于把 review 这一步删掉。

10. **版本号先对齐，再动手发**（2026-11-03 用户纠正：我在对话里说过发 0.5.1，
   实际按自己的判断发了 0.6.0）：
   - 打 tag / 建 release **之前**先说出这一次的版本号与理由（功能新增 = minor，
     纯修复 = patch，口径照历史：0.4.0 功能、0.4.1–0.4.3 修复、0.5.0 功能）；
   - **不要只在对话里说版本号**——定下来的写进发布说明/这条规则里，否则过几轮
     就只剩"我记得好像说过 xx"；
   - 已经和用户说过的版本号要兑现；真要改口，先说清楚再发。

11. **发版说明（release notes）的两条硬规则**（2026-10-27 用户要求，违反会被打回）：
   1. **必须覆盖"上一个版本 tag → 本次 tag"的全部变更**，不能只看最新一个 commit
      （哪怕最后一步是 squash 合并，也要把区间内的所有 PR/提交都过一遍）。
   2. **必须中英文双语**（先中文全文，`---` 之后英文全文；不是逐句对照）。
   - 取范围：`git log --oneline <上一个 tag>..HEAD`（注意 fetch --tags，本地 tag 可能不全）；
     squash 合并会让区间只剩几条提交，这时**以 diff 为准**
     （`git diff --name-status <上一个 tag>..HEAD`），并翻每个中间提交的正文找细节。
   - 内容顺序：头条一句话 → 新功能（按用户可感知的能力分节）→ 修复（用户报的现象 + 根因一句话）→
     包结构/安装变化（如果有，必须单独一节对照表）→ 文档 → 升级提示/已知限制 → 验证方式。
   - **不写内部实现细节与"丑事"**（用户 2026-10-27 明确要求）：发版说明只写用户能感知的
     行为、结果与限制；Popup 生命周期、换屏 hack、shader 判眼方式这类实现坑一律不写，
     留在代码注释 / AGENTS / `docs/` 里。
   - **每条"修复"必须能在上一个 tag 上复现**（2026-12-02 用户纠正）：实现新功能过程中自己
     踩的坑不是修复（0.8.2 就把"关弹窗顺手暂停""点进度条跳一下"写成了修复，而 0.8.1 点画面
     根本没有行为）。新功能带来的行为写进"新功能"一节，用陈述句；只有 `git checkout v<prev>`
     能复现的才放进"修复"。详见 `docs/memory/release-notes-scope.md`。
   - 写"包结构变化"时以**产物**为准（`build/release-staging/COMPONENTS.md`、`tar -tJf` 列目录），
     不要照抄上一版 README 的表格（0.5.0 就踩过：薄包改造后旧 README 还写着"自带 FFmpeg ×7"）。

12. **文档按分类归档，接手文档（`docs/handover/`）只做会话交接**（2026-11-15 用户要求）：
   - **`docs/handover/<YYYY-MM-DD>-<主题>.md` 的唯一定位** = 一段工作日结束时的
     **临时交接**：当前状态、待办与负责人、验证命令、下一步。它**有保质期**
     （文件名必须带日期；隔几天再开工先按代码核对，过期就重写或删掉）。
     该目录**不纳入 git**（`.gitignore` 已列），不随仓库分发、不进 PR。
   - **不要把长期资产写进接手文档**。它**不是**设计文档、不是实测数据仓库、
     不是决策记录、也不是用户手册；这些一旦写进去就等于把长期知识扔进一次性文件。
   - **归档去向（写完当场分流，接手文档里只留一行指针）**：

     | 内容类型 | 归宿 |
     |---|---|
     | 用户决策、长期约束、易复发坑、口径/命名 | 本文件 `AGENTS.md` 对应小节 |
     | 调查过程、实测数据、参数区间、复现步骤 | `docs/<主题>-investigation.md` / `-research.md` |
     | 历史教训、被否决方案、当时的权衡 | `docs/memory/` |
     | 面向用户的功能与用法 | `wiki/` |
     | 一次性交接（状态/待办/验证） | `docs/handover/`（不追踪，见上） |

   - **接手文档的最小结构**（照抄这个骨架，不要自创章节）：
     `一句话状态` → `仓库/分支/PR 现场` → `待办（谁做）` → `怎么验证（可复制的命令）`
     → `下一步` → `已知坑（只给 AGENTS/docs 的链接，不复述）`。
   - 触发归档的判据：写下"以后还要用"的结论（根因、参数、决策、踩坑）时，
     **先按上表归档，再在接手文档里链过去**；接手文档里出现第二个可复用结论就是没分流。

13. **跑测试必须先问、得到允许再跑**（2026-11-16 用户明确要求）——测试会抢窗口/键鼠/音频/焦点，
   用户必须腾出时间：
   - 动手前先说清楚：**要跑哪个测试、会占用什么（窗口/键鼠/音频）、大概多久**，并请用户不要操作；
   - **未经允许不得运行测试**，包括 `tests/hotkeys/*`（会注入按键、抓窗口）这类"看起来只读"的用例；
   - 跑完只汇报结果；失败就停下说明，**不自行重复跑到看起来变绿**（2026-11-16 的教训：T9 偶发红，
     我先跑了一次通过就当作"偶发"，没先说明就直接跑了 4 次）。


14. **临时产物一律放项目内 `build/`，不要放 `/tmp`**（2026-11-19 用户再次强调）——本机
    `/tmp` 是 **tmpfs（内存盘）**，放大东西等于吃内存，重启还全丢。编译树、解包目录、
    最小复现程序、日志/抓包样本、诊断脚本一律放 `build/`（`build/` 已在 `.gitignore`，
    不进 PR）；要给后人留的结论进 `docs/`，一次性交接进 `docs/handover/`。用完即清，
    别把几十 GB 的构建树长期堆在内存盘上。
   ⚠ **绝不要 `meson setup --wipe build`**（2026-11-26 我踩过）：`--wipe` 会清空
   **整个** `build/` 目录，而它同时是本仓库的临时产物根（`build/mpv*`、`build/client*`
   全部构建树、`build/bluray-probe/` 这类探针、本地留的 release tarball）。Qt 大版本
   升级后要重查依赖时：`meson setup --wipe build/<某个子构建树>`，或删掉那棵子树重建，
   **不要对 `build/` 根动手**；动手前先 `ls build/` 看清里面有什么。重定向日志也别写进
   即将被 wipe 的目录（当时 `> build/bluray-probe/…` 在 `--wipe` 前被创建，随后随目录消失）。

15. **开发沟通类信息一律用英文**（2026-11-20 用户要求）——本项目希望外部协作者能直接读懂，
    英文更通用。范围：**新写/改动的**代码注释、git 提交信息、PR 标题与描述、issue 与评论、
    代码评审意见；日志本来就是英文（第 4 条）。**例外**：面向用户的文档保持原有双语形态
    （README.md + README_zh.md、wiki），发版说明（release notes）仍按第 11 条中英双语。
    **不做全库重构**：历史中文注释保持原样，只在正好改动那段代码时顺手翻成英文，不要为了
    统一语言单独提一个全库翻译 PR。

## 已修问题的两个易复发点（2026-10-26，用户报"像是修过的 bug 复现"）

### 1) 播放列表清空后画面停在最后一帧

- **根因不在 mpv**：清空（`playlist-clear`+`playlist-remove 0` 或逐个删到空）后
  mpv 确实 `idle=yes`、`core-idle=yes`，但**我们的渲染循环是"有新帧才画"**
  （`Video::requestRender` 判 `mpv_->update()>0`）：idle 之后不再有新帧，
  `rtImage` 里留着最后一帧，合成节点每帧照旧采样它 → 画面永远停在最后状态。
- **修法**：`Video::blank_` + 合成 shader 的 `blank` 标志（`CompositeParams.h`
  与 `composite.frag` 的 push constant 各加一个字段）。`PlayerViewModel` 在
  **列表非空 → 空**的跃迁和 `stop()` 上发 `playlistEmptied()` → `Video::setBlank(true)`
  → 请求一次重绘，shader 直接输出 `vec4(0)`；`MPV_EVENT_FILE_LOADED` 时复位。
  这样**任何一次重绘**（包括锁屏后解锁、切窗口）都是黑的，不依赖 mpv 清帧。
- ⚠ 不要改成"靠 mpv 自己清 rtImage"：`mpv_render_context_render` 在没有帧时
  是否清屏取决于 vo/gpu 内部状态，实测清空列表后窗口仍是最后一帧。

### 2) 重启后点播放无反应（概率性）

- **根因**：`playlist` 观察器在 `files.isEmpty()` 时无条件清
  `lastPath_`/`idlePlayIndex_`（那是为"移除后别复活"加的）。但**启动 idle**
  时 `restorePlaylistIdle()` 先把重播目标设好，随后观察器投递的**初始空快照**
  会把它抹掉 → `play()` 的 `!fileLoaded_` 分支无目标、直接 return。事件与启动
  代码的先后不定 → 表现为**概率性**（用户："似乎存在一定几率触发"）。
- **修法**：只在**非空 → 空**的跃迁上清（`PlayerViewModel::playlistCount_`
  记录上次条目数）；初始空快照不再算"用户清空了列表"。`play()` 的早退分支
  会记 `play: nothing to resume (...)`，下次复现直接看日志。
- 验证：连续 3 次"重启（idle，count=1/pos=-1）→ 点播放"→ 每次都 `pos=0`、
  `path` 正确、`video-params/w=1920`。

### 3) stop 也走同一条置黑路径

`stop()`（`stop keep-playlist`，列表保留、媒体卸载）以前同样停在最后一帧，
现在也 `emit playlistEmptied()`；重播时 `FILE_LOADED` 复位。实测
`stop → video: blank` / `play → video: content`，并回到原条目。

### 4) VFX 超预算时显示帧率掉到个位数（2026-12-26 已修）

- **现象**：50fps 源上 VSR/VFG 单帧总耗时超过 20ms（如 VSR 1.5× Ultra 23ms，
  或 VFG 2× 目标 100fps 时总成本超限）后，`vsr-status` 仍按约 40fps 正常出帧，
  但实际渲染/上屏 fps 掉到 8–10；与横竖屏无关。
- **根因**：音频主时钟（50fps）下滤镜链产出跟不上，所有帧在 mpv 的 VO 被判过期；
  mpv 的 [`vo.c` 丢弃路径](third_party/mpv/video/out/vo.c) 用
  `now - prev_vsync < 100ms` 钳制丢帧节奏，即注释里的 "degrade to 10 FPS rather
  than freeze"，所以显示掉到约 10fps（VSR 仍满速跑，算力全浪费）。
  默认 `framedrop=vo` 下丢弃发生在滤镜之后；lavc 的 `framedrop=decoder` 只改
  `skip_frame`，本机 nvdec 路径并没有真正删掉输出帧（`decoder-frame-drop-count=0`）。
- **修法**：`src/mpv` overlay 新增 `filters/f_decoder_wrapper.c`，当 mpv core 的
  decoder framedrop 预算（`attempt_framedrops>0`）生效时，在送入 VFX 链**之前**
  显式丢弃解出的视频帧（计入 `dropped_frames` + `mark_progress`）；
  `MpvController` 正常播放固定 `framedrop=decoder`（不能 `decoder+vo`：VO 仍会
  触发 10fps 钳制，实测只剩 24fps；也不能 `no`：视频慢放/音画漂移）。
- **实测**（RTX 5060 Ti，dev 构建，`ao=null`）：纯 VSR 23ms 由 8.3–8.7fps/≈40
  丢帧每秒 → **39.6–40.0fps、0 VO 丢帧**（decoder 提前丢约 11 源帧/秒，
  `time-pos`/`audio-pts` 1.0×，`avsync≈0.02s`）；VSR+VFG 2× 目标 100fps
  由 10–15fps → **59.8–60.0fps、0 VO 丢帧**（`avsync≈0.03s`）；
  未超预算 auto High 横屏保持 50fps、0 丢帧。不是自动降画质，只提前丢源帧。
  ⚠ 改 `src/mpv` 必须 `scripts/build_mpv.sh && ninja -C build`，且默认
  `framedrop` 不要改回 `vo`；测试用 `ao=null`，真实音频听感/设备仍需人工确认。

## 技术现状（已对照 master 代码修正）

### 插帧（VFG 默认；RIFE 冻结，仅源码构建）

- **引擎 = RIFE full FP16 唯一引擎**（`rife_full_fp16.engine`，动态 shape 7ch）——lite 已彻底拆除（FP16 连续推理 ~6 次后 NaN 退化，实证与 TRT 版本无关）；`--rife-model` 参数已删；`vf_rife.c` 无 variant/lite 残留。
- **模型 = RIFE 4.26 v2**（7ch `rife_v2` 变体，`third_party/rife/rife_v4.26_v2_fp16_all.onnx`）——**不是 4.25**（旧记忆仍写 4.25，过时）。切换理由：质量全档胜出（合成 GT PSNR +1~4.6dB，中位移优势最大）。构建：`bash tests/fruc/build_rife_full_engine.sh`（系统 trtexec，动态 profile FP16，`--hardware-compat on` 跨架构 ampere+）。
- **TRT 版本绑定**：引擎内嵌构建时 TRT 精确版本，升级 TRT 后必须重建引擎。当前系统 = **TRT 11.2.1.2**。
- **闪回问题已解决**（`vf_rife.c:622-694`）：整数倍率 ≥2 用 vs-mlrt `Interleave([src, interp])` 语义——源帧总保留、插值帧在相对时间点 t=i/k（tval 恒 i/k，无极端 tval）；**PTS 打在帧的内容时间**（mid 在 `t_prev + tval·(t_cur−t_prev)`、cur 副本在 `t_cur`）——严格单调、无重复无空洞（音频同步下视频间隔=源间隔/k，与音频时钟零漂移）。⚠️ 旧方案（绝对网格 `t0+n/out_fps` + llround 锚定，每对固定 k 帧）在源帧率不是网格整数倍时（如 29.97→60 比例 2.002）会周期性重复/空洞网格点 → mpv `Invalid video timestamp` + 16s 级 desync + 持续丢帧（2026-08-18 test.wmv 播放速度异常，已修）。非整数倍率（<2× 或 24→60=2.5）保留绝对网格（floor 半开区间，无重复但 VFR 源有极端 tval 风险，可接受）。根因背景：绝对网格在 VFR 源（goose 33.0/34.0ms 交替 PTS）上使 tval 摆到 ~0.01–0.99 → 极端 tval 插值 + 源帧被吞 → 内容抖动（此问题由固定 tval 内容解决，与 PTS 方案解耦）。极端 tval（<0.05/>0.95）复制近端点。
- **UI 档位 = [Off, 40, 48, 60]**（`QualityPopup.qml`）——30 已移除、48 已添加；CLI `--fruc` 接受 `off/40/48/60/2/3/4`（2/3/4 为 benchmark 倍率）。**`--fruc 30` 已不接受**。
- **VFG 输出帧率上限 `max-fps`（2026-10-20，仅 VFG）**：用户显式上限而非性能自动降级。
  `QualityPopup` 的 "Max interpolation frame rate" 排（48/60/120 fps，默认 **60**；`--fruc-max-fps` /
  RPC `set-fruc-max-fps` / 持久化键 `frucMaxFps`；RIFE 分支该排隐藏、参数忽略）。
  filter 判据（`vf_vfg.c` 直通判定）：`k × src_fps > max_fps` → `vfg-status: mode=
  passthrough reason=max-fps`；**恰好等于上限允许插帧**（24×2=48 @cap48、30×2=60 @cap60；
  已知帧率路径带 1e-6 相对容差，吸收容器帧率浮点尾数，如 goose 的 demux-fps=30.0000003）；
  **已知帧率路径的 max-fps 相对容差 1e-4（2026-10-25 修）**：容器
  `avg_frame_rate` 会有微小漂移（3D 测试片 `4024000/134133 = 30.0000745`，
  k=2 时输出 60.000149），旧的 1e-6 容差（60.00006）会把它误判成超过
  `max-fps=60`，整条插帧直通。改成 1e-4（0.01%，仍能拦住 30.1fps×2=60.2），
  并在 cap 状态变化时打 `vfg: max-fps engaged/released (src=… k=… cap=…)`。
  **src_fps 未知（直播/URL 流）时用输入帧 PTS 间隔的中位数估计**（2026-10-24 修：此前直接
  不判定，60fps 直播 + k=2 + cap=60 仍输出 120fps；现 31 样本窗口/15 预热、2% 死区 +
  30 帧进入 / 60 帧退出去抖；估计值只用于判据、不写回元数据）。
  ⚠ **例外（2026-11-26 修）：nominal 明显偏高时采信实测。** `nominal_fps` 可能是**场率**
  而不是帧率——1080i 的蓝光 title 报 59.94，实际解码交付 23.98–29.97（soft telecine）；
  mpv 的 bwdif（send_field）也会在链前把帧数翻倍。此时 `k × 59.94 = 119.88 > cap 60`
  → 整段直通，而真实片源只有 24fps（用户实测：盘上 24fps 片源、VSR 输出 24、VFG 直通）。
  修法：`p->est_fps` **始终**维护（不再只在 nominal 未知时），判据走
  `effective_src_fps()`：`nominal > 实测 × 1.5` 时用实测值，日志打成
  `max-fps engaged (src=23.98 measured, nominal=59.94, k=2 cap=60)`，`vfg-status` 的
  `src=/out=` 也用实测值。只往"更低"方向纠正（不拿它去处理直播抖动），nominal 正确
  （如 30fps 直播）时行为不变。上限在引擎初始化前判 → 被限制时不建引擎/不耗 CUDA；
  源帧率变化（换片/VFR）逐帧重估，回落即恢复插帧。默认 **60**（用户
  2026-10-20 定："对于视频来说，60 已经很高了"）：24×2=48、30×2=60 放行，
  24×3/×4、60×2+ 直通；要更高由用户显式选 120。
  ⚠ 这是**显式上限**，不是把 PR #19 移除的自动降级复活——不要再往"按实测成本自动切"走。
- **VFG 竖屏慢路径（2026-10-21 实测，SDK 内部行为）**：VFX 1.3 的 VideoFrameGeneration 对
  **竖屏/窄幅输入**有一条明显更慢的引擎路径，MEDIUM 受影响最大。探针
  `tests/vfg/vfg_timing_probe.c`（纯 NvVFX API，不经过播放器；构建/用法见文件头）实测
  MEDIUM 每 Run：1920×1080 **2.5ms**、1080×1920 **8.9ms**、1920×1920 **1.8ms**、
  1920×1921 **15.6ms**、1920×2160 **17.3ms**、1920×3328 **27–28ms**、
  3808×2160 **3.3ms**、3840×2160 **3.4ms**、3328×1920 **3.1ms**。
  即：正方形最省（≈0.5ms/MP）、横屏 ≈0.8–1.2ms/MP、**竖屏 ≈4.3ms/MP（4× 以上）**，
  且 1920×1920 → 1920×1921 有 **8.5× 阶跃**（宽度≤1920 时高度越过 1920 触发慢路径；
  宽 3808 的 2160 高不受影响——判据与宽度相关，具体公式在库内部）。
  **档位顺序在竖屏会反转**：1920×3328 的 LOW **5.8** / MEDIUM **27** / HIGH **8.4**（探针），
  播放器内实测同一文件（30fps k=2、VSR 关）MEDIUM **14.7–15.3**、LOW **4.0**、HIGH **5.5 ms/输出帧**。
  `AFGX_FLOW_RESOLUTION` 是编译期常量、**不是环境变量**（试 1..64 无任何变化）。
  → 竖屏内容应避开 MEDIUM：**HIGH 更快且质量更高**（少数"免费的午餐"），LOW 最省。
- **丢帧分支必须 `mark_progress`（2026-10-22 修：坏时间戳老片源卡死）**：`vf_vfg.c` 里
  "重复/倒序/缺 PTS → 丢弃 cur、保留 prev" 的分支原先 `talloc_free(cur); return;` ——
  **消费了输入却没写出输出、也没 `mp_filter_internal_mark_progress(f)`**：mpv 的 process()
  只由 pin 事件驱动（`filters/filter.h`：filter 内消费但无输出必须手动 mark_progress），
  于是本滤镜永远不会被再次调用 → 下游永远等不到帧。现象＝**画面定格在某一帧、
  `seeking` 一直为 true、`core-idle=yes`、没有任何 `<滤镜>-status` 行、seek 后能出画面
  但播放不走**。触发条件是坏时间戳片源：实测 `/home/zmq/视频/2.avi`（实为 **Ogg 容器
  装 mpeg4/XVID 640×480**，包里有大量重复 pts 与 `pts=N/A`，mpv 打 `Invalid video
  timestamp`）在第二个重复 pts 帧上必卡；`--fruc off`（VFG 直通）与 `--scale off`
  都正常，**只有 VFG 活跃时卡**。修后全链（VSR 2× + VFG 2×）正常播放、seek 0/30/90 s
  全部 `seeking=no`、丢帧 0。对照：`vf_rife.c` 的同款分支在 `for(;;)` 预取循环里
  `continue`（不返回），所以不受影响；`vf_vsr` 的 seek 丢弃是 drop loop，同理。
- 其他机制：场景切换直通（复制时间较近端点）；预取模型（vf_vapoursynth buffered-frames，每 process() 调用输出 1 帧）；EOF flush 最后帧；模式降级时丢弃预取帧防顺序倒挂；`syncVfOptions` 在 FILE_LOADED 后重放 vf 状态（链重建后 UI 修改不丢）。
- **首帧输出格式必须与后续帧一致（2026-11-27 修）**：`emit_pair_output` 的 i==k
  分支输出的是「cur 的 RGBA 副本」，但首帧分支原先直接 `mp_pin_in_write(源帧)`
  （YUV）→ 每个**文件的第一帧**是 NV12、其余全是引擎输出的 RGBA：VO 每开一个文件
  要按两种格式各配置一次。实测（编码模式）直接失败：A 的帧全是
  `Converting rgba -> yuv444p`，B 首帧回落 `VO: [lavc] … nv12` → `[encode] Encoder
  was reinitialized; this is not allowed`。修法：首帧也走 staging 副本（把它当 pair
  起点，`emit_i = k` 调 `emit_pair_output`）。修后两次都是 rgba，首帧内容与修前
  逐帧相同（同一帧 mean 72.84）。
- **VFG 的输入尺寸不能热更新，必须 re-Load（2026-11-27 验证）**：与 VSR 不同，
  VFG 的「输入」= 缩放后的画面尺寸（即 vsr 输出 / VO 尺寸），窗口 resize 就变。
  官方包装把 `InputWidth/InputHeight` 标为 requires_reload，但 C API 是否真的禁止
  「Load 后改」我们一直没验证（旧注释写着"未验证"）。2026-11-27 用纯 NvVFX 探针
  实测（排查用的一次性程序，未入库）：
  · 两个独立的新引擎喂同一对帧 → **逐字节一致**（0 字节不同，确定性成立）；
  · 2560×1440 Load → `SetU32` 到 3840×2160 + `SetImage`（**不 Load**）→ Run：
    `SetU32/SetImage` 都返回 **0（成功）**，但输出与"直接按 3840×2160 Load 的引擎"
    **99.79% 字节不同、mean|d|=143、max=255** —— 引擎仍按旧尺寸工作，**热更新无效**；
  · `SetU32` 后再 `Load()` 一次（官方包装路径）→ 与新建引擎**逐字节一致**。
  → `ensure_vfg` 的 destroy+init+Load 是必需的，保留现状；**不要**照 VSR 的
  `vsr_set_output()` 去写 VFG 的热更新（这条是"返回 0 但结果错"的静默失败，最坑）。
- **引擎 (re)init 必须作废 pair 调度（2026-11-27 修，白灰/花屏帧的根因）**：
  `ensure_vfg` 重建引擎后 `in_img[0/1]` 是**新的未初始化显存**，但 `have_prev` 仍为
  true → 下一对把未初始化缓冲当 prev 参与插值 → 1–2 帧「结构对、颜色错」的花屏。
  触发面：窗口 resize（链输出尺寸变）/ 位深变化 / 换片首帧格式不同。
  实测（`VSR_LOG_BLACK=1` 每帧读 rtImage 中心 32×32 均值，全屏切换两次）：
  修前每次 resize 后立刻出现单帧尖峰 `95.7→146.0→96.9` 与 `116.6→223.4→117.1`；
  修后两次都消失（只剩内容自身的跳变）。修法：`ensure_vfg` 成功 init 后
  `talloc_free(pending_cur)` + `have_prev = false`。
- **开始播放有 ~0.45 s 黑屏：保持现状，不做"首帧门控"（2026-11-27 定）**。
  实测：rtImage 建好并清黑 = mean 0.0 出现在 609–613 ms，首帧内容 1058–1101 ms ——
  中间是 VSR/VFG 的 `Load()`（VFG 无法热更新，见上一条）。**不是管线问题**：
  `player/playloop.c:1156 handle_playback_restart()` 要求 audio+video 都 `STATUS_READY`
  才放行，且在同一处一起启动 → Load 期间音频也不跑，开播后 A-V 从 0 开始，
  没有"丢帧追时钟"（`video.c:640` 的 first-frame delay 只用于中途起播）。
  消掉这 0.45 s 只有两条路：把窗口显示推迟到首帧（窗口晚出现，无收益），
  或给滤镜加 prepare 通道提前并行 Load（改动/风险大一档）。
  ⚠ **不要再加"首帧前保持 opening 卡片"那套客户端门控**（用户 2026-11-27：
  "这个之前加过，因为判断有问题后来拆掉了"）——纯显示层，收益不值那份状态机。
- **无性能自动降级**（2026-10-15 移除旧的分级降级：曾是"cost 超预算先降档 60→48→40→30，全档超才直通"）。移除理由：判据是**节点内自测**，只能看到 RIFE 自身 GPU 耗时，而真实短缺通常在该节点下游——VSR 按**输出帧**计费（k=out/src 次/对），加上 VO/渲染通路；实测 1080p29.97 + `fps=60` + `scale=auto` 实际上屏 17.5fps、丢帧 +52/s，而判据报 `cost=16.0ms < budget=21.4ms` 全程沉默。目前 `fruc-status` 的 `cost=` 仅作观测保留。⚠️ 移除的代价：4K 纯 RIFE 过载场景失去唯一有效的回退（24fps → 7.3fps）。**完整记录（现象/根因/同族缺陷/vf 节点能力边界/复现方法）见 `docs/memory/fruc-auto-degrade-removal.md`**（是否要做跨节点性能自适应由用户后续决定，别自己动手）。
- 插帧历史决策：NVOFA 硬件光流降级备选（repeat 率太高，有运动对成功率 9.7% vs RIFE 96.3%）；Nano = 两帧平均器已否决（flow 恒零实证）。

### 失败兜底（显存 / 驱动 / SDK，2026-11-28 落地）

**原则**（用户 2026-11-27 定，勿改）：出现显存不足或驱动错误 **直接停止播放并提示**（复用
`IdleScreen` 的空状态卡，`mediaPhase=3`）；**不做预防性检查、不静默降级**；SDK 缺失才允许降级
（直通 + 面板禁用）。主机内存不设兜底——系统会直接杀进程，没有"停止播放"可言（2026-11-28 用户明确）。

**链路**：滤镜 `src/mpv/video/filter/vfx_fatal.h` 的 `vfx_report_error()` 打一行结构化日志
`vfx-error: node=<vsr|vfg|truehdr> reason=<sdk|engine|resource|driver> err=<码> dims=WxH free=<字节> total=<字节>`
（free/total 是**失败当刻**在滤镜自己的 CUDA context 上 cuMemGetInfo 读的）→ 客户端
`PlayerViewModel::onVfxError()` 决策：

| reason | 处理 |
|---|---|
| `sdk` | 直通 + VFX 面板整体禁用（`vfxUnavailable`；Quality 按钮 tooltip 显示 "VFX unavailable"） |
| `resource` / `driver` / `engine` 且 `err <= -1000`（SDK 的 CUDA 失败码） | 停止播放 + 显存/驱动错误卡 |
| `engine` 其它码 | 当刻 free < 节点开销（vsr 900 / vfg 600 / truehdr 400 MiB，4K 上界）→ 停；否则直通（状态行带 `reason=`） |

- 卡片文案：`显存不足，播放已停止` / `播放已停止：图形驱动错误` + `文件名 · 详见日志`（`mediaPhaseTitle`
  由 C++ 给，IdleScreen 只负责显示；`vfxFatalStop_` 抑制随后的通用"无法播放"卡覆盖它）。
- VSR 引擎启动失败**不再 mark_failed**（旧实现会把整条链搞挂）：改为当次输入配置直通 + 一次
  `vfx-error`，输入尺寸/位深变化时重试；VFG/TrueHDR 原有的一次性直通（`engine_failed`/`failed`）保留。
- ⚠ **坑**：`MpvController` 事件循环原先只把 `level == "status"` 的消息交给 `logCb_`，ERR 级的
  `vfx-error` 根本到不了客户端（现象：真实的 -1002 失败只在 stderr 里，卡片不弹）。已改为所有
  转发消息都过 `logCb_`，stderr 转发行为不变。
- **标准包在无 NVIDIA 驱动的机器上起不来（2026-11-28 实测，`error while loading shared libraries:
  libcuda.so.1`）→ 已修（2026-11-29）**：`libmpv.so.2` 的 NEEDED 里只有 `libcuda.so.1` /
  `libnvrtc.so.13` 是我们自己的 VFX 滤镜带进来的（系统 FFmpeg 的 libavutil/libavcodec **不** NEED
  libcuda，mpv 的 cuda hwdec 本来就是 `dlopen` 的；VFX SDK 库也由 `vfx_loader.c` dlopen）。
  修法 = **同名符号前向转发**（`video/filter/cuda_dyn.c`）：它定义滤镜对象引用到的全部 25 个 `cu*`
  + 8 个 `nvrtc*` 符号，函数体是"首次调用时 `dlopen("libcuda.so.1")` / `dlopen("libnvrtc.so.13")`
  + `dlsym`"，库/符号缺失时返回 `CUDA_ERROR_NOT_INITIALIZED` / `NVRTC_ERROR_INTERNAL_ERROR`；
  meson 只留 CUDA **头文件**（自动探测 `CUDA_HOME`/`CUDA_PATH`/`CUDA_DIR`、`/opt/cuda`、
  `/usr/local/cuda`，`-I<root>/include`），不再 `-lcuda`/`-lnvrtc`；shell 侧共用
  `scripts/toolchain-paths.sh`（同时兼容 Fedora 的 `/usr/lib64/qt6`）。
  源码构建的 dev RPATH 会加入探测到的 CUDA lib 目录；`cuda_dyn.c` 加载 `libnvrtc` 后
  从同目录预加载 `libnvrtc-builtins`（它自己按名字 `dlopen` 时不继承 libmpv 的 RPATH）。
  `check-deps.sh` 对非 `--no-rtx` 构建硬性要求 CUDA 头文件 + `libnvrtc` + builtins。
  ⚠ 表里的 dlsym 名必须是 ABI 名（`cuMemAlloc_v2`/`cuCtxCreate_v4`/`cuMemcpy2DAsync_v2` …），
  `cuda.h` 的 `#define` 会把定义体里的公开名自动改写成它们；**漏一个就是链接期 `undefined
  reference`**（这是刻意的失败模式，别加回 `-lcuda` 掩盖）。`nm -u` 是核对清单。
  运行时自检：`cuda_dyn_probe()`（`CudaDynInfo`：库是否加载、驱动 API 版本、nvrtc 版本、错误串）；
  首次使用时打一行 `cuda-dyn: libcuda loaded (driver API 13.5, cuInit=0, 1 device)`，
  无驱动时打 `cuda-dyn: libcuda: ...` 然后整条链直通（客户端 `aiAvailable=false` 已禁用 VFX 面板，
  不需要滤镜再报 `reason=sdk`）。验证：`readelf -d libmpv.so.2.6.0` 无 cuda/nvrtc；
  `mpv --vo=null --vf=hwup,vsr:scale=2` 无显示环境下 init ok + NVRTC 编译成功；
  `CUDA_VISIBLE_DEVICES=999` 时 `cuInit=100` 且降级为直通不崩。
  `install.sh` 的 `libcuda` 检查已同步降级为**警告**（不改 `OK`、不中止），另加一条 `libnvrtc` 软检查
  （它已不在 manifest 里，缺失只影响超分）；**安装时不能按"有没有 N 卡"自动跳过 VFX 的询问/下载**
  （用户 2026-11-29 明确：独显被禁用/挂起时自动跳过会剥夺用户选择）。现在 VFX 是可选组件：用户可在
  install.sh 或应用 GUI 里拒绝/延后，之后可从 GUI 补装（见“AppImage 与可选 VFX 运行时”）。
  ⚠ 安装卫生：`deps.manifest` 只由**发布包**生成 —— dev 安装会删掉旧发布包留下的那份（否则缺
  libcuda/libnvrtc 的机器上会报假失败）；包/dev 安装都会清理"当前来源不再提供"的 `libmpv.so*`
  旧名字（`.so.2.5.0` 之类，SONAME 是 `libmpv.so.2`，它们不加载但会让人判断错版本）。
  ⚠ **任何 `.so` 复制必须走 `copy_into`（temp + rename）**：正在运行的播放器 mmap 着这些文件，
  `cp` 的截断式覆盖会让它 SIGBUS（VFX 库、cudart sibling、捆绑 Qt 都踩过这个口子，2026-11-29 修）；
  Qt 插件/QML 目录改为"旁路建好再整目录 rename"。空 `HOME` 直接拒绝（否则路径退化成 `/.local`、
  `rm -rf $VFX_SIBLING` 指向 `/nvidia_vfx.libs`）。full→standard 升级会移除旧的捆绑 Qt
  （否则 RUNPATH 顶替系统 Qt，跨 6.12.x 混装 = `QObjectPrivate … private API` 崩溃）。
  回归用例：`tests/install/install_cases.sh`（隔离 HOME；包含 VFX 可选的 non-interactive 跳过、假 curl 下载失败仍完成播放器安装等路径；具体环境差异见 AppImage 调查记录）。
  ⚠ 缺依赖时的指引 = `scripts/dep-hints.sh`（随包分发，只打印**绝不安装**）：优先问包管理器
  谁提供该 soname（`pacman -F` / `dnf repoquery --whatprovides` / `zypper what-provides` /
  `apt-file`），pacman 另有静态兜底表（用 `pacman -Qo` 实测出来的）；查不到就直接说"没有这个
  ABI，用 full 包或源码"。pacman 必须提示 `-Syu`（`-S` 是部分升级）。包内
  `lib/vsr-player/VSR-FFMPEG-MAJOR` 由 `build_release.sh` 从 libmpv NEEDED 生成 ——
  install.sh 的"运行时 FFmpeg major ≠ 构建 major"警告依赖它，此前是**双料死代码**
  （文件没人生成 + ldd 查的是去版本化名 `libavcodec.so`，而包里实际是 `libavcodec.so.63`）。
  ⚠ **FFmpeg 跨 major 根本不可桥接（2026-11-29 实测，推翻 2026-10-26 的 de-versioning 前提）**：
  FFmpeg 每个 major 有独立的**符号版本命名空间**（`libavutil.so.61` 只定义 `LIBAVUTIL_61`），
  而 libmpv 引用了 121 个 `LIBAVUTIL_61` + 59 个 `LIBAVCODEC_63` + …。把 NEEDED 去版本化、
  再建 `.so.63 → .so.61` 兼容软链后，加载器直接报
  `version 'LIBAVUTIL_61' not found`（用 Debian 13 的 FFmpeg 7.1.5 库实测，`ldd -r` 七个库
  全部同款）→ `soname-compat.sh` 的校验会回滚，用户看到的仍是缺库。所以扩大 standard
  覆盖面只有三条真路：**同 major / full 包（自带 FFmpeg）/ 源码构建**。
  现状：`soname-compat.sh` 把 FFmpeg 家族加入"拒绝跨 major"（只允许同 soname 换路径）；
  `dep-hints.sh` 遇到"本机有同族但不同 major"时直说装包无用、指向 full/源码，且**不再**
  建议 `pacman -S ffmpeg`（那会再装错一代）；`rewrite-needed.py --ffmpeg` 保持不调用。
  各发行版实测（2026-11-29 联网）：Arch/CachyOS、Debian sid、Ubuntu 26.04、Fedora 45、
  NixOS unstable、Tumbleweed(packman) = FFmpeg 9（`.63`）；Debian 13 = 7.1.5（`.61`）、
  Debian 12 = 5.1.9（`.59`）、Ubuntu 24.04 LTS = 6.1.1（`.60`）、Fedora 44 = 8（`.62`）、
  RHEL/EPEL 10 = 7.1.5（`.61`）、Alpine edge = 6/7（`.60/.61`）。
- 无 N 卡机器的测试构建：`NO_RTX=1 MPV_BUILD_DIR=build/mpv-nortx bash scripts/build_mpv.sh` +
  `VSR_MPV_BUILD=build/mpv-nortx bash scripts/install.sh --dev --no-rtx`（详见脚本头注释）。
- 验证（2026-11-28，dev 构建）：① 真实显存饥饿（`build/scratch/gpu_hog` 压到 free≈640 MiB，
  再 `set-vsr scale 4` 使 5120×2880 引擎分配失败）→ 日志 `node=truehdr reason=gpu-memory
  free=31MiB`、播放停止、卡片显示；释放后 `play` 恢复 phase=2。② 压到 free≈230 MiB 时会先在
  hwup 的 cuCtxCreate 拿到 700（CUDA illegal address）并在 mpv 自己的 `gpu_tex` 断言崩溃——
  极端饥饿下上游 Vulkan 路径先挂，不是本兜底能覆盖的（测试用例别再往 300 MiB 以下压）。

### VSR（超分）

- YUV→RGB 用自研 NVRTC CUDA 内核（`yuv_to_rgba.c`，NV12/P010/P016→RGBA U8 或打包 RGB10A2，D2D 全 GPU）——旧 CPU filter graph 方案已被取代（不可再回退）。10-bit 通路见下面的「10-bit（HDR）通路」。
- `vsr_set_output` 已确认：输入不变仅输出尺寸变化**无需重建 VFX**（SetImage 换输出缓冲）；输入变化由 mpv filter 链重建覆盖。
- VFX 对 TRT **零符号调用**（纯冗余，cudnn 仅 GetVersion）——只有 RIFE 需要 TRT 11。`third_party/nvvfx/lib` 无版本 TRT 软链已改名（TRT 10/11 冲突修复），`vsr_proc.c` 用版本化 `.so.10` 加载 TRT、无版本名加载 NPP/cudnn/ngx-vsr。

### Dolby Vision（2026-12-13 落地：CUDA / Vulkan / GPU / 软件四路）

**为什么必须在滤镜里做**：DV 的 RPU 是"逐帧元数据 + 分段多项式/MMR 重塑"，必须在**第一次 YUV→RGB 转换处**解开。
我们的 VO 是 `vo=libmpv` 的 **vo_gpu** 后端，`video.c` 进渲染器前会
`mp_image_params_restore_dovi_mapping()`——**vo_gpu 直接无视 DV**（按容器格式当普通 YUV 解），
所以 VO 侧无解（只有 vo_gpu_next 才有 `pl_shader_dovi_reshape`，0.42 的 libmpv 没有该后端）。

四条路径（**算法同一份，落点不同**；`pl_shader_dovi_reshape` 是参考实现，无 profile 分支）：

| 机器 | 落点 | 代价（1080p，实测） |
|---|---|---|
| 有 CUDA | `yuv_to_rgba.c` 的 NVRTC 内核（YUV→RGB 顺带 reshape，NVDEC 零下载） | ≈0（与普通解码同量级） |
| 无 CUDA，**`vf_dovi_vk`（首选）** | 自建 Vulkan 设备 reshape，结果按 DMA-BUF 交给 VO 直接采样 | 无下载/无回传；每帧只剩解码→滤镜一次上传（软解时）或零拷贝（vaapi） |
| 无 CUDA、FFmpeg 带 libplacebo 滤镜 | `lavfi=[libplacebo=...]`（GPU，mpv 把 hw 帧原样交给滤镜） | Z1 Extreme 6.4 ms/帧；Intel HD 515 ≈20–40 ms/帧 |
| 其它（无滤镜/探针失败/缩略图兜底） | `vf_dovi`（纯 C，多线程 + 4096 点 PQ LUT） | Z1 Extreme 22 ms/帧；m3-6Y30 **178 ms/帧** |

- **不按 profile 分支**：P5/P8/P7 走同一段数学（libplacebo `src/shaders/colorspace.c` 里
  `pl_shader_dovi_reshape` 只看 pivots/poly/MMR/矩阵，不看 profile）；`PL_COLOR_SYSTEM_DOLBYVISION`
  的输出恒为 **PQ/BT.2020**（PQ EOTF → LMS 矩阵 → PQ 反变换，与 BL 是 PQ 还是 HLG 无关）。
  P7 只解 BL（EL 不解码，日志 `base layer only`；mpv 的 `dovi_split` 会把 EL 拆成独立轨道）。
- **1:1（scale=auto 落到 1 / scale=off）也必须 reshape**——否则原始 IPT 码值直接进 VO。
- **输出必须标 PQ/BT.2020 并清掉 dovi**（`params_apply_dovi_output()`），否则下游会二次套用 RPU。
- ⚠ **任何自建输出帧的滤镜都要 ref `mpi->dovi` 并重设 `params.repr.dovi`**（照
  `vf_hwup.c`）：`mpi->dovi` 是 `AVBufferRef`，`params.repr.dovi` 只是指进它的指针；
  输出帧若只复制 `params` 不 `av_buffer_ref`，输入帧释放后 RPU 缓冲就没了，下游
  `dovi_from_image()`（`vf_vsr` / `vf_dovi_vk`）拿不到元数据 → **静默跳过 reshape**
  （现象 = 旋转/单眼后颜色修正失效）。`vf_rot.c`/`vf_eye.c` 的 2026-12-15 修复即此坑。
- **`vf_dovi` 无条件编译**（no-rtx 构建也要有），不能塞进 `if features['vsr']`。
- **无 CUDA 机器的链路选择是 per-file 的**：客户端在 mpv 的 **`on_preloaded` 钩子**里读
  `track-list/N/dolby-vision-profile`（demuxer 已开文件、视频链还没建，此时换链零代价），然后
  DV → `@dovi_vk:dovi_vk`（首选）/ lavfi 链 / `@dovi:dovi`，按本机能力三选一（见下条）；非 DV → **清空链**
  （软件滤镜留在链上会让 mpv 把每一帧硬解帧下载下来，
  吃掉零拷贝）。`on_load` 太早（demuxer 还没开，track-list 为空）。
- **`vf_dovi_vk` = 无 CUDA 机器的零拷贝路径（2026-12-13）**：
  - **何时被选**：`PlayerViewModel::vfChainForPreloadedFile()` → `dovi::vkChainAvailable()`，即
    `VulkanContext::dmaBufInteropEnabled()`（`VK_EXT_external_memory_dma_buf` 与
    `VK_EXT_image_drm_format_modifier` 都在）且 `VSR_DOVI_GPU` 未关。链路串 =
    `@dovi_vk:dovi_vk:vk-uuid=<32 位 hex>`（UUID = VO 那张卡，dmabuf 必须同卡）。
  - **机制**：自建 `pl_vulkan` 设备 → 输入 sw 帧按平面上传、hw 帧走 `av_hwframe_map` 得
    `AVDRMFrameDescriptor` 后逐平面 `pl_tex_create(import_handle=PL_HANDLE_DMA_BUF)` →
    `pl_render_image`（源 `repr.sys = PL_COLOR_SYSTEM_DOLBYVISION` + `repr.dovi` 才会走
    `pl_shader_dovi_reshape`；目标 = `rgb10a2`、PQ/BT.2020）→ 一张 `export_handle=DMA_BUF`
    的图像导出 dmabuf → 输出 `IMGFMT_DRMPRIME` + `hw_subfmt = IMGFMT_X2BGR10` → VO 的
    `drmprime` hwdec 经 `dmabuf_interop_pl` 直接采样（0 拷贝）。每帧 `pl_gpu_finish()` 之后才
    把帧交出去（跨设备同步）。
  - ⚠ **导出的图像是驱动选的 tiled modifier，而 FFmpeg 的 DRM 映射只会按 pitch 拷行** →
    任何软件消费者（`--vo=image`、`hwdownload`、缩略图的 `MPV_RENDER_API_TYPE_SW`）读到的都是
    花的。验证走 `VSR_DOVI_VK_SELFTEST=<dir>`（把每帧 blit 到一张 host_readable 的副本再 dump
    成裸 `X2BGR10`，与 `vf_dovi` 的 `--ovc=rawvideo` 输出逐通道比；导出图像本身**不能**要 host
    标志，见下条）。**缩略图继续用 lavfi 链**，不要把 `dovi_vk` 塞进 `PreviewThumbnailer`。
  - ⚠ **本滤镜只解码，不要 tone map**：`pl_render_default_params` 会动态测光并把 9861 nit 压到
    4108 nit（线性光暗约 25%，10-bit 码值差约 19）。必须 `tone_mapping_function = NULL` +
    `peak_detect_params = NULL`，显示映射交给 VO。**同一个坑在 lavfi 链上一直存在**
    （ffmpeg 的 `vf_libplacebo` 用默认参数）：但它与 CPU 路径的差**主要不是 tone map**，而是
    `vf_libplacebo` 的输出帧丢 HDR 静态元数据（`video-out-params` 里 `sig-peak=0`），VO 在
    `--hdr-compute-peak=no` 时按 PQ 名义 10000 nit 压 → 偏暗、降饱和；开峰值检测（默认，或
    `--hdr-peak-decay-rate=0` 固定）后 P8.4 上 vk vs lavfi 0.46/0.21/0.35、cpu vs lavfi
    1.03/0.79/1.43（8-bit 截图均值），但 P8 SDR base（p82）即便开峰值检测仍有 G≈7 残差（两台
    一致）。加 `tonemapping=clip` 后本滤镜与参考实现差 0.36/0.38/0.44 码（p99 4–5，10-bit
    满量程 1023）。
  - ⚠ **`hwdec_drmprime.c` 的格式清单必须加 `IMGFMT_X2BGR10`**（overlay 复制一份、加一行）：
    上游只列 NV12/420P/NV16/P010/P210，不加则 VO 报 `unsupported DRM image format` 并回退
    hwdownload（= 花屏）。
  - **输入位深**：sw 帧按**容器**选纹理（8-bit `r8`/`rg8`，16-bit `r16`/`rg16`），缩放交给 mpv
    自己算好的 `repr.bits`；但容器是 16-bit 时要把 `sample_depth` 重标成 16（planar 10-bit 是
    `{10,10,0}` 右对齐，不上调就暗 64 倍）。hw 导入相反：用 plane-compatible 的
    `rx10`/`rxgx10`（Vulkan 里 10-bit 在**高位**，P010 码 `<<6` 正合适；实测 Intel ANV 与 AMD
    RADV 上从 R16/RG16 导出的 dmabuf 按 rx10 采样，只差 ±1 取整），采样已归一化到 10-bit →
    `repr.bits` 清零。
  - **帧池**：最多 8 个 slot（惰性创建），每个 slot = 一张可导出图像 + 一个描述符；输出帧经
    `AVBufferRef` 的 free 回调把 slot 标记回空闲。`vk_ctx` 自带引用计数（同 `cuda_shared.h` 的
    思路），帧可以活过滤镜销毁。⚠ 描述符里的 fd **属于 libplacebo**（mpv 会自己 `dup`），别 close。
  - **失败 = 直通 + 一行 WARN**（颜色错，与 lavfi 探针要解决的是同一类静默失败），所以客户端
    只在设备真有 dmabuf 能力时才选它；`VSR_DOVI_VK=0` 强制关掉。
- **`vf_vkup` 把软件帧上传成发布的 DMA-BUF（默认开，`VSR_VKUP_CHAIN=0` 关）**：
  - 目的：这是 GPU 管线的**入口**，不是优化项：下游（`dovi_vk` / VO，以及后续 AMD 超分/插帧）
    只处理一种帧（已发布的 dmabuf），不依赖文件是软解还是硬解。硬帧（vaapi/drmprime）直通；
    软帧写成 NV12/P010，**不改色彩/元数据**。软解帧的上传是硬件管线固有成本，
    不能拿"没有吞吐增益"当默认关的理由。
  - **首选路径 = 自己建 LINEAR（modifier 0）导出图 + host-visible 内存，CPU 直接 memcpy 进
    dmabuf（零 GPU 拷贝）**（2026-12-15，RADV 与 ANV 都实测通过）：
    - 显式 `VkImageDrmFormatModifierExplicitCreateInfoEXT`（modifier 0），
      **`VkSubresourceLayout.rowPitch` 必须非 0 且 256 字节对齐**（RADV：0/128/192 都
      `vkCreateImage` FAIL，256 起 OK；此前说"RADV 不支持 LINEAR"是探针传了 rowPitch=0 的误判）。
    - 从 `HOST_VISIBLE`（优先 `HOST_COHERENT`）的兼容内存类型分配（带 DMA_BUF 导出 + dedicated），
      `vkMapMemory` 一次，逐帧 memcpy 行，`vkFlushMappedMemoryRanges`（非 coherent 时），导出 fd。
      无 GPU 命令、无 staging、无 blit。usage 只要 `TRANSFER_SRC|SAMPLED`，**不要 HOST_TRANSFER**。
    - 下游按 `rx10`/`rxgx10` + modifier 0 导入（`dovi_vk`/VO 现有代码即可），`VSR_VKUP_DUMP` 的
      src vs tex vs desc 逐字节一致；linear dmabuf 还能被 FFmpeg 的 DRM 软件映射读（tiled 不行）。
    - 进程退出/换尺寸清槽时由 `vkf` 原始函数 Unmap/Free/DestroyImage + close(fd)。
  - **为什么 libplacebo 的 host 路径不行**（根因，2026-12-15 查证）：Mesa 26.2 起 RADV 默认暴露
    `VK_EXT_host_image_copy`；libplacebo 创建 `host_writable` 纹理时会顺手加
    `VK_IMAGE_USAGE_HOST_TRANSFER_BIT`（只检查了内存类型，没按实际 modifier 校验）；而
    `radv_get_modifier_flags()` 里写着 "Unconditionally disable HOST_TRANSFER support for
    modifiers for now" → 格式属性查询 `FORMAT_NOT_SUPPORTED`。修法是照 FFmpeg
    `hwcontext_vulkan`（commit cc50be6d0d）按格式×modifier 探测后再保留该 usage；上游 libplacebo
    master 还没有这个修复（报 bug 待议）。
  - **回退路径**（LINEAR 探测失败时）：`vku_ctx_create` 的 host_writable 探针决定 Intel/NVIDIA
    直接 `pl_tex_upload`，否则 staging 纹理 + `pl_tex_blit`（RADV 旧路径）。⚠ 不要把 Intel 也
    统一成 staging+blit：ANV 上该路径产出的 dmabuf 被 `dovi_vk` 采样颜色错（导出图 dump 正确、
    跨设备小探针也正确），根因未定位；现在 LINEAR 路径已绕过它。
  - 验证（两块卡，linear 路径）：`VSR_VKUP_DUMP` 源/tex/desc 逐字节 0 差异、modifier=0x0、
    pitch 3840；`--vf=vkup,dovi_vk` raw dump vs `--vf=dovi_vk` 差 0.73/0.14/0.75（10-bit 码均值）；
    客户端默认链 A/B（对比 `VSR_DOVI_CHAIN=cpu`）与软件 reshape 差约 1 码。
    开销（120 帧 1080p P8.4，软解，`--untimed`）：vkup 节点从 ~3.4→**~1.8 ms/帧**（HD515）、
    ~1.1→**~0.5 ms/帧**（Z1 Extreme），硬解帧直通。
  - ⚠ 测试用 `mpv` 可执行文件**不链接** `libmpv.so`（各自编进同一批对象）：换构建后要同时拷
    `mpv` 和 `libmpv.so.2.6.0`，只拷 libmpv 时命令行测试仍跑旧代码（客户端才加载 libmpv）。
  - 测试素材：真实 DV 文件都带 `dvcC`/`dvvC`；mpv 只从 `AV_PKT_DATA_DOVI_CONF` 取 profile，
    裸流/无该 box 的样本不会进 DV 链（P8 SDR base 的 `dvvC` 里 `compat=2`）。P7 目前只解 base
    layer（EL=FEL/MEL 支持是独立功能，不在 reshape 路径里）。
- **滤镜可用性用"配置一张 64×64 图"探针**（`DoviGpu.cpp`，dlsym 拿 libavfilter 的 5 个符号，
  不新增链接依赖）：只查名字不够——滤镜存在但建不出 GPU 设备时，mpv 只会 `Disabling filter … because
  it has failed` 然后**静默播错色**。探针成本：Mesa 24–70 ms，NVIDIA 无 CUDA 时 ~555 ms（每进程一次）。
  `VSR_DOVI_GPU=0` 强制走软件路径（对比/逃生舱）。
- ⚠ **输出格式要 `x2bgr10`**：`format=rgb48le`/`rgb24` 在 Intel HD 515（Mesa ANV）上会让滤镜
  `Query format failed` 直接失败；`x2bgr10`（=我们的 IMGFMT_X2BGR10）和 `p010le` 正常。
- 缩略图同样吃这条链（`PreviewThumbnailer::buildChain()`，DV 且探针通过时用 GPU 链）：
  worker 的 seek 是"从关键帧解到目标"，`vf_dovi` 会对**途中每一帧**做完整重塑（m3-6Y30 上 178 ms/帧
  → 触发 3 s seek 看门狗、缩略图要重试才出来）；换 GPU 链后同一请求 ~1 s 出图。

### 10-bit（HDR）通路（2026-10-17）

**要点**：VFX 1.3 起支持 RGB10A2，10-bit 源不再被压成 8-bit 再进 AI；8-bit 源在 VSR/VFG 的 RGB 中间环节也以 10-bit 处理（2026-12-30，见下条）；**typemap 全链 10-bit，末端仍由 mpv tonemap 到 8-bit SDR 输出**（HDR 上屏是另一件事）。完整实测（位序、探针、逐通道对账、limited-range 修正）见 `docs/hdr-pipeline-investigation.md` §17-§19。

- **TrueHDR 10-bit 输入（2026-12-30）**：VFX SDK 1.3.1（wheel 0.2.1.0）起 TrueHDR 接受
  `RGB10A2/P32` 输入；`vf_truehdr` 只在 `NvVFX_GetVersion >= 0x01030100` 时对 YUV 源
  （含 8-bit）直接转 RGB10A2（X2BGR10 直接复制，YUV 由共用内核输出 10-bit）；
  **直入的 RGBA8（8-bit RGB 源）保持 8-bit**（源已是精确 RGB8，无中间转换可丢精度）；
  旧 SDK/取不到版本时回退 RGBA8。X2RGB10（R/B 位序不同）不接受。0.2.0.0 的 TrueHDR 对
  RGB10A2 输入会 Create/Load 成功但 Run 返回 -7，**必须按版本门控，不能试错**。
  `vfx_loader` 可选加载 `NvVFX_GetVersion`，启动日志带 `sdk=1.3.1.0`。
  **`RGBA/F16`（scRGB）输出未接**：当前上屏是 HDR10 10-bit，下游 VFG 只支持 8/10-bit，
  `HdrOutput` 的 scRGB 只有探测且策略不会选中；不要仅为这个能力改链路。
- **8-bit 源走 10-bit RGB 中间链路（2026-12-30）**：`vf_vsr`/`vf_vfg` 的 CUDA 输入
  一律 10-bit（`VFX_BITS_10`）：YUV 走 `yuv_to_rgba out=10`；8-bit RGB（RGBA/BGRA）
  用 `vfx_rgb8_to_rgb10()`（`NvCVImage_Transfer`，round(v*1023/255)）提升；10-bit RGB
  直接拷贝。TrueHDR 的 YUV 输入（含 8-bit）在 1.3.1 也转 10-bit，旧 SDK 回退 RGBA8；
  RGBA8（8-bit RGB 源）直入保持 8-bit。实测（12 平场，`build/scratch/precision/RESULTS.md`，
  最终 8-bit rtImage，SDK 1.3.0/1.3.1 数值相同）：VFG RMS 0.324→0.090、VSR 0.867→0.299、
  VSR+VFG 0.875→0.300；无滤镜 0.098 vs 0.100。YUV→RGB 内核 out=8 vs out=10 RMS
  0.236 vs 0.059（8-bit LSB）。RGB8→10 转换探针 + lavfi/hwupload_cuda 链（bits=10、
  输出 cuda[x2bgr10]）通过；旧“8-bit 源不强行升”决策由此反转。最终 SDR 输出仍 8-bit。
  位深按输入帧格式判断，不按 TrueHDR 是否直入；“直入”只描述该帧未经过上游提升。
- **位深判定**：`vfx_bits_from_imgfmt()` 按**单个分量的存储字节数**判定（NV12/RGBA=1B→8-bit，P010/P016=2B→10-bit，X2BGR10=强制 10-bit），是“源帧位深”口径；VSR/VFG 的引擎位深固定为 10-bit（见上条），TrueHDR 的 YUV 输入也请求 10-bit（旧 SDK 回退 8-bit），RGBA8 直入保持 8-bit。⚠ 不能用 `imgfmt_desc.bpp[0]`（整像素位宽，RGBA=32 会被误判 → 花屏）。
- **NvCV 常量**：`NVCV_RGB10A2=13`、`NVCV_P32=11`；`ImageEncodingMode=1` 必须在 `Load()` 前设，输入/输出格式一致。
- **位序**：打包字小端 `R bit0-9 / G 10-19 / B 20-29 / A 30-31` = `IMGFMT_X2BGR10` = `AV_PIX_FMT_X2BGR10` = `VK_FORMAT_A2B10G10R10_UNORM_PACK32`。⚠ 不是 `X2RGB10`（R/B 会互换）。
- **FFmpeg CUDA hwframes 不支持 x2bgr10** → 自建 `hw_frames_ctx` 的 `sw_format` 恒用 `RGBA`，10-bit 由帧参数 `hw_subfmt` 承载（`hwdownload` 软路径会退化成 8-bit，本应用 VO 有 interop 不走）。
- **mpv 的 ra 不认 X2BGR10** → 补丁 `src/mpv/video/out/placebo/ra_pl.c` 把 libplacebo 的 `rgb10a2` 标成 `special_imgfmt = IMGFMT_X2BGR10`（否则 CUDA interop 失败 → 4K 每帧回读）。
- **QualityLevel 语义**：1–4 = upscale 档、8–11 = 1:1 denoise 档，混用返回 -7；`vf_vsr` 的 `quality`/`denoise` 分别映射。
- ~~软解 10-bit 偏暗~~ 已证伪（同机逐像素 mean|Δ|=0）。

### HDR 上屏（2026-10-17 落地，细节见 `docs/hdr-pipeline-investigation.md` §10-§22）

**链路**：内容 HDR（mpv `video-params/gamma` ∈ pq/hlg）× 显示能力 HDR → 切 HDR10（rtImage / composite attachment / mpv wrap 全走 `A2B10G10R10_UNORM_PACK32`，mpv overlay 填 `ra_fbo.color_space`），否则保持 SDR。

- **只对 Vulkan RHI 生效**：Wayland 下 Qt 默认 OpenGL 时 `_qt_sg_hdr_format` 被静默忽略；本项目自建 Vulkan instance + 该动态属性。
- **色彩空间声明**：`QSurfaceFormat::setColorSpace(Bt2020+ST2084)` + 自建 `wp_color_management` 模块（`WaylandColorFeedback.cpp`）下发 parametric 描述；⚠ 一个 wl_surface 只能有一个 color management surface（show 前设 colorSpace 会与模块冲突 → 连接断开），所以描述一律在首帧后由 `syncTargets()` 下发。
- ⚠ **判据不能用 Qt**：`QRhiSwapChain::hdrInfo()` 在 Linux 是 Qt 硬编码默认值（1000nit/200）；`isFormatSupported()` 在 Wayland 是"合成器整体支持"（SDR 屏也 true）。**唯一可靠来源 = surface preferred 描述**：`gamut_area > 1.15×sRGB(0.112)` 或 transfer 是 PQ/HLG；读不到一律退 SDR。
- ⚠ **PQ 下 `set_luminances` 的 max_lum 被协议忽略（恒 min+10000）** → 内容峰值必须经 `set_mastering_luminance` + `set_max_cll`/`max_fall` 下发（来源 mpv `video-params/*`，合法性照 `cm_metadata_sanitize()`）；缺了它 KWin 按 10000nit 压 → 对比度变平。
- **目标色彩空间必须由宿主用 mpv 选项声明**（`target-trc=pq` / `target-prim=bt.2020`）：generic libmpv 路径自己拼 `ra_fbo` 会丢掉 backend 的 `color_space`，gl_video 把 PQ 烘成 gamma2.2 → 偏色。**不要**把合成器亮度填进 `ra_fbo.color_space.hdr.max_luma`（会预 tone map 到 203nit）。
- **`VSR_HDR_DECLARE=0`（不自己声明）在本机画面发灰**，默认 1；`VSR_HDR=off|auto|hdr10` 默认 auto，`hdr10` 仅用于诊断/逃生舱（SDR 内容会更暗），不暴露 UI。
- **OSD（2026-11-28 用户定的分工）**：三条各管一段，别再混——
  `Source` = 片源 + **内容侧 HDR 状态**（末尾 `· content 758nit` / `· content SDR` /
  `· content SDR → HDR10(400nit)` / `· content HDR not displayed (<原因>)`）；
  `Output` = 视口尺寸/渲染 fps + **真实输出/显示侧**（`· HDR10 · BT.2020/PQ · display 380nit`，
  取自探测而非策略意图）；`TrueHDR` = 上变换**开关 + 状态**（`on 400nit | mode=active cost=…`）。
  文本源：`hdr::contentText()` / `hdr::statusText()`（拆成两个函数就是为这条分工）。
  验 OSD 不用截图：RPC `get-osd` 返回整段 `osdTextString()`（GUI 线程取快照）。
  ⚠ **三个 VFX 节点（VSR/TrueHDR/FRUC）的状态段判据统一 = 滤镜自己报的 mode，不看设定**
  （用户 2026-11-28）：有报告就原样并入（`mode=active` 带 cost/fps；`mode=passthrough`
  带 reason），没有报告 = 节点不在链上/未跑 → 不显示。别再用 `scale`/`denoise`/`fruc`/
  开关这类设定值当判据（denoise 档就是 scale=-1 但滤镜在跑，曾因此丢掉 cost）。
- **⚠ 运行期切换的已知坑**：`applyMode` 里模式未变也要 `syncTargets()`（幂等），否则漏设 `target-trc`；`CompositeRenderNode` 必须在渲染阶段从 Video 读 pipeline（缓存句柄会绑定已销毁对象）；SDR↔HDR10 目标属性写已改为异步队列（`mpv_set_property_async`，2027-01-01），避免软解 + DR 等帧时 GUI 线程阻塞在 mpv dispatch lock 上。
- **`hdr-compute-peak`（mpv VO 的逐帧测光）默认就是 `auto`，我们不动它（2026-12-13 查证）**：
  选项定义 `video/out/gpu/video.c:489`（auto=0 / yes=1 / no=-1），`gl_video_opts_def` 没给
  `compute_peak` 赋值 → 零初始化 = auto；auto 与 yes 走同一判据，差别只在硬件缺 compute/SSBO 时
  auto 静默降级（yes 才 WARN）。判据（`video.c:2903`）= 内容 HDR ∧ **内容峰值 > 目标峰值**
  （目标峰值来自显示，`target-peak=auto`）——**没有"HDR→SDR 才跑"或"DV 就跳过"的分支**：
  HDR 内容投到亮度不足的屏（SDR 屏、或峰值低于内容的 HDR 屏）都会跑。
  实现是**tone-map pass 内的逐像素统计**（`video_shaders.c:613` `hdr_update_peak()`：每像素
  一次 `log()` + 两次共享内存 atomic（同一 workgroup 的所有线程争同一地址）+ barrier），按**目标
  分辨率**算，**无 CPU 回读**（值留 SSBO 给 shader 用）。
  2026-12-14 把这段单独抠出来测过（探针在 `build/scratch/gpu_hist/`，**实验代码已全部删除、
  overlay 已恢复成上游**；下面是留给下一次评估的事实）：

  - **上游的形状**：`pass_is_compute(p, 8, 8, true)` 把**整趟色彩转换 pass** 标成 compute
    （8×8 = 64 线程），直方图代码就长在这趟 shader 里，所以它和"缩放第二趟 + 色彩转换"焊死；
    每次 dispatch 有 7.4M 次 shared atomic（每像素 2 次）+ 3 次 barrier。
  - **孤立探针（3.69 Mpix / 2560×1440，一次 dispatch）**：纯遍历 0.36 ms；每像素 1 次原子
    （256 线程组）2.85 ms；**8 像素/线程 + 寄存器累加 + 每线程 1 次原子 0.92 ms**；
    64 线程组 10.2 ms（比 256 线程组慢 3.6 倍）；树归约/单 barrier 串行折叠反而更慢
    （9.1 / 7.6 ms）。→ 成本是 **shared atomic 的发射率**（Gen9 ≈1 原子/拍/slice），
    不是 `log()`（`log` 实测免费），也不是同地址冲突（分 16 槽无改善）。
  - **真实管线（`vo-passes`，`.245`，1920×1080 窗口，`--vo=gpu`）**：
    peak off 整帧 18.5 ms（末尾 `lanczos second pass + output to screen` 6.8 ms）；
    peak on（上游 8×8）该趟 **29.6 ms**、整帧 43 ms；**把块改成 16×16 该趟 13.5 ms、
    整帧 27.3 ms，客户端 benchmark 15.5 → 20.7 fps**（ally 上三档无差别）。
    → 同一个直方图在真实 pass 里比孤立探针贵 4 倍，差距来自"长 shader 里 barrier 等最慢 wave"，
    这一项**没有单独测过**。
  - **"拆成独立统计 pass"试过、结论是不成立**（代码已删）：把色彩转换入口切开、先物化缩放后的
    线性图（`finish_pass_tex` + `pass_read_tex`）**本身要 ~5 ms**（4.64 + 7.06 = 11.7 ms，
    对比融合时的 12.8 + 1.8 = 14.7 ms），统计再便宜也要 ~1 ms → 合计约 26 ms，和融合持平。
    所以除非能找到"不额外物化"的入口（例如直接读 scaler 的 `sep_fbo`），拆 pass 没有收益。
  - **"8 像素/invocation 融进同一趟"也试过、收益很小**（代码已删）：给 compute pass 加
    pixel-stride 后 `.245` 整帧 26.3 → 24.3 ms（stride 4），stride 8 反而更慢——这条 pass 是
    内存延迟受限的，砍线程数会把省下的原子时间吃回去（5060 Ti 上同一改动 1.0 → 8.3 ms）。
  - ⚠ 以上三项**都没有留在代码里**（用户 2026-12-14 决定删除后重新评估方向）。要复现实验，
    探针源在 `build/scratch/gpu_hist/`（`gpu_hist_probe.c` / `img_probe.c` + 各变体 .spv），
    记得先核对 dispatch 网格和 shader 的 `local_size` 一致（我第一版就是错在这里，
    所有数字虚高 4 倍）。
  - **64 槽分槽（每 workgroup 只打自己的槽、两级折叠）实现过、实测有效但已撤回**（2026-12-14）：
    `.245` 客户端 15.0 → 21.0/21.1 fps（该趟 pass 29.6 → 11.2 ms，直方图边际 24.5 → 5.8 ms）。
    撤回原因 = **不等价**：`frame_max` 精确，但平均值是 float 求和，分槽后累加顺序变了，
    末位不再与上游逐位一致，而它直接驱动 tone mapping；用户明确不接受不确定项，
    Intel HD 515 也不值得为它背这个代价。代码归档在 `build/scratch/peak-shard-reverted/`，
    要重新启用必须先做"上游 vs 分槽"的逐帧对账（并接受 ≤1 码差异的判据）。

  ⚠ 探针只复现了播放器里实测 delta 的一部分（`.245` 10.6 vs 23.7 ms；ally 0.58 vs 0.15 ms）：
  快机上是"富余算力把它藏进帧里"，`.245` 上是"更大的真实 shader（tone map + 采样 + 写图）
  里加原子后占用/寄存器压力更差"。**这 13 ms 的差额没有单独测过**，别当结论引用。

  实测（Intel HD 515/ANV，同一个 DV 片，播放器内 peak on/off 吞吐差）：
  rtImage 2560×1440 → **23.7 ms/帧**（66.8 → 43.1 ms，15.0 → 23.2 fps）；rtImage 1280×720 →
  3.7 ms/帧（30.8 → 27.1 ms）。像素 ×4 成本 ×6.4（超线性：共享 atomic 争用 + 低带宽）。
  → 结论：**这是"弱 iGPU 的 VO 逐像素开销"的一部分，不是可优化项**；.245 上唯一有效杠杆是
  rtImage 尺寸（同机 640×360 窗口 = 1280×720 rtImage，直方图开着也有 32.5 fps）。
  ⚠ 不要为了 .245 的帧率按"DV"或"弱 GPU"把它关掉：那是拿画质换帧率（母版 4000 nit 静态映射
  vs 实测逐场景峰值），用户 2026-12-13 明确**不要逃生舱**。
- **HDR10 输出下 Qt 自己的 UI 没有色彩编码（2026-11-28 实测；Qt 侧问题，不归本项目处理）**：Qt Quick 只把
  `_qt_sg_hdr_format` 用来选交换链格式（`QSGRhiSupport::applySwapChainFormat`），**不做
  任何 sRGB→PQ 转换**（`src/quick/` 全树无相关代码；QRhi 文档明确"HDR10 = ST2084 缓冲"，
  写 PQ 码值是应用的责任）。结果：UI 的 sRGB 码值被当 PQ 解释 → 中间调抬起（#808080
  128→≈170）、高光削顶（#e0e0e0 224→255）、暗部压黑；缩略图最显眼。视频侧
  （`CompositeRenderNode` 直接写 PQ）不受影响。换 scRGB 也不解决（实测同样写 sRGB 码值）。
  判定过程/数据/修法选项见 `docs/hdr-pipeline-investigation.md` §23；复跑脚本
  `build/scratch/ui_hdr_capture.sh`、`build/scratch/scRGB-probe/`。
  进度条缩略图**已单独修**：`PreviewImageProvider` 按该窗口真实格式把 QImage 预编码成
  PQ（`hdr::encodeSdrImageToPq()`，8-bit 量化误差 mean 0.13/p99 0.6 码值）。
  ⚠ **白点必须用合成器的参考白**（`DisplayInfo::refLuma`，本机 249 nit）：它按这个值把
  1.0 映射成屏幕上的 SDR 白；用 mpv 口径的 203 会整体暗约 9%（实测中位 112→101）。
  读不到描述才退 203。验证（spectacle 抓屏，同一冻结帧，SDR 输出 vs HDR10 输出）：
  HDR 片源 缩略图 mean 76.1→74.6 / p50 60→66；SDR 片源 124.6→120.1 / p50 112→110
  （残差 = 合成器 HDR→SDR tonemap），修前是中间调 +33% + 高光削顶。
  其余 Qt 绘制的 UI 仍是 sRGB 码值（Qt 侧限制）。
  ⚠ **抓图陷阱**：`grab-window` 的离屏回读在 HDR10 窗口上是**花的**（10-bit 缓冲被当
  8-bit 读，整窗噪声；屏幕本身正常）→ 验 HDR 窗口一律用 `spectacle -b -n -a -o x.png`
  抓屏；定位缩略图面板靠"有/无 `debug-hover` 两张抓屏的差"。

#### 渲染目标的布局契约（video layer 花屏的根因，2026-12-14）

`rtImage`（VO 渲染目标）在 mpv 与我们之间有一次"交接"，两边的布局约定必须对上：

- **mpv 侧**：`libmpv_vk.c` 每帧 `pl_vulkan_hold_ex(.layout = GENERAL)` 把图交给我们，
  下一帧 `vk_start_frame` 再 `pl_vulkan_release_ex(.layout = GENERAL)` **按 GENERAL 接管**。
  → 我们采样完必须把图**还原成 GENERAL**。
- **我们侧**：`CompositeRenderNode::render()` 把它转进 `SHADER_READ_ONLY_OPTIMAL` 采样
  （descriptor 里的 `imageLayout` 就是这个），画完再转回 GENERAL。

⚠ **这里曾经写成 `oldLayout = VK_IMAGE_LAYOUT_UNDEFINED` + `srcAccessMask = 0`**（= 让驱动
"丢弃旧内容、跳过写→读的缓存依赖"）。语义上不允许用在"内容要读"的路径上，但 NVIDIA 与
RADV 恰好容忍（数据已落显存，采样照样对）——**Intel ANV 会真的按"内容未定义"处理**：
静默播出一幅"结构可见、整片噪声/黑块"的画面。现象特征（2026-12-13 用户报 zmq-cachyos
`.245` 上"视频层花屏"）：**UI chrome 干净、只有视频层花；8-bit 640×480 SDR 也花**（与
DV/10-bit/搬运无关）；同机 `--vo=image`/`mpv screenshot-to-file` 都干净（那些不走我们的
合成节点）。

- 判据（二分用的工具，保留在代码里）：**`VSR_DUMP_RT=<dir>`**（+`VSR_DUMP_RT_MAX`，默认 3）
  在 `mpv_->render()` 之后、合成之前把**整张 rtImage** 读回落盘成裸 32-bit 字
  （`rt_NN_WxH_fmtF.raw`，行距 = width×4；SDR=RGBA8、HDR10=A2B10G10R10 小端打包）。
  dump 干净 ⇒ 问题在采样/合成侧；dump 也花 ⇒ mpv 写进我们这张 VkImage 的路径有问题。
  实测结论：花屏时 **dump 是干净的**，所以只需盯合成节点。
- 隔离实验（别省这一步）：只把 `ici.usage` 补上 `COLOR_ATTACHMENT`（mpv 确实把它当颜色附件
  用，少了就是 usage 说谎）**不能**修好（仍 43% 近黑像素）；改 barrier 才是根因。
  `COLOR_ATTACHMENT` 位仍然保留（规范要求），但它不是这次花屏的原因。
- 另外两处布局不动：`ensureRenderTarget()` 的建图清黑**以 GENERAL 收尾**（给 mpv 的状态），
  建图时的 `UNDEFINED → TRANSFER_DST` 是合法的（新图，无内容可保）。
- 回归面：三台都要看（**NVIDIA / RADV / ANV 行为不同**）。2026-12-14 实测：`.245`（ANV/Intel
  HD 515）修复后 SDR 与 DV(`drm_prime[x2bgr10]`) 都干净；ally（RADV）无回归；本机
  （NVIDIA）SDR 与 `VSR_HDR=hdr10` 强制的 HDR10（`fmt=64` = A2B10G10R10）都干净。

### SDR→HDR10 上变换（VFX TrueHDR，2026-10-18 落地，**默认关**）

**位置**：链上恒在 `vf_vsr` 之后（`hwup → vsr → truehdr → vfg`；`--fruc-order pre` **不插** → 记日志）。链串恒带占位 `@truehdr:truehdr:enable=no`（⚠ 不能写 `enable=0`，`OPT_BOOL` 只认 yes/no，写错整条 vf 解析失败）。开关 = 内容 SDR ∧ opt-in（`VSR_UPHDR=on` 或 UI）∧ 策略≠off ∧ 链上有滤镜；过滤器另有按帧 transfer 自守卫。细节见 `docs/vfx-truehdr-investigation.md` §8。

- **参数**（5 个，区间是硬约束且越界**静默失败** = SetU32 返 -7 但 Load/Run 仍 0，值不生效）：`Contrast` 100(0-200) / `Saturation` 100(0-200) / `MiddleGray` 50(**10-100**) / `Luminance` 650(**400-2000**，= 面板物理峰值) / `DebandingOff` 0（恒 0，抗色带常开）。三处区间夹取同步：`TrueHdrParams.h`、`vf_truehdr.c` 的 `M_RANGE`、`HdrOutput` 的 clamp。
- **热更新**：参数走 `NvVFX_SetU32`（实测与 destroy+create 逐位相同）；`DebandingOff` 变化 / SetU32 失败才重建引擎（≈25ms）。
- **尺寸变化也走热换图，不再重建引擎（2026-11-27 修，同时也是 GB 级显存泄漏的根因）**：
  TrueHDR 支持 Load 之后 `SetU32(InputWidth/InputHeight)` + `SetImage(SrcImage0/DstImage0)`
  热换尺寸——实测 1707×960 加载后换到 2560×1440，输出与"直接按 2560×1440 新建引擎"
  **逐字节相同（0.00% 差异）**，且省掉每次 ~13 ms 的 Load。`vf_truehdr.c` 的
  `engine_resize()` 就是这条路径，SetImage 失败才退回 destroy+create。
  为什么必须改：**播放中每次尺寸变化都重建引擎会持续吃显存、永不回落**——实测 720p
  内容 + VSR auto，全屏来回 8 次共 **+752 MB**（每个来回 ~125 MB），文件切换（720p/1080p/4K
  交替）每次 +85 MB 左右；用户的真实会话累计到 **13.2 GB**（16 GB 卡），最后 VFG/VSR
  引擎 Load 失败（-1002）→ 静默直通。独立 NvVFX 探针（create+Load+Run+Destroy 循环，
  含**交替尺寸**）**不泄漏**（空闲显存 13201→13246 MiB），泄漏只在"播放中重建"时出现。
  修复后同一场景：8 次全屏来回窗口态 4258–4262（平）、10 次文件切换各尺寸稳态一致
  （720p 4044–4099 / 1080p 4386–4400 / 4K 4668）、30 s 稳态 4032–4063。
  ⚠ 该泄漏只在 TrueHDR 开启（SDR 内容）时出现；TrueHDR 关时同样折腾尺寸不漏。
  ⚠ 热换图只解决尺寸；参数仍走 SetU32，`DebandingOff` 仍是 Load 期参数（必须重建）。
- **seek 时也要保留引擎（2026-11-27 修，第二条泄漏路径）**：`f_reset` 原先在**每次 seek**
  都 `engine_destroy`（下帧再 Load），这是"只是拖了几次进度条、显存就涨到 8.5 GB"的根因。
  实测：720p + VSR auto + VFG，20 次精确 seek → 进程显存 **1221 → 3127 MiB（约 +95 MB/次）**；
  同样 20 次 seek 但 TrueHDR 关掉 → **807 MiB 全程不变**。重复 `create+Load+Run+Destroy`
  的独立探针**不漏**，所以漏点仍是"播放中重建引擎"这条。修法：`f_reset` 只清
  `frame_count`，引擎保留（与 `vf_vsr`/`vf_vfg` 的 reset 同款理由：TrueHDR 是逐帧空间操作、
  无跨 seek 状态；尺寸变化由 `engine_resize()` 处理，参数变化由 `engine_params_apply()`）。
  修后同一场景：20 次 seek 1221→1205、6 次全屏来回 + 10 次 seek + 6 次来回 = 1359/1247/1359，
  `engine ready` 只有 1 次、`resize` 12 次。
- **输出**：`IMGFMT_X2BGR10` + `pl_color_space_hdr10` + `hdr.max_luma = Luminance`（对齐 mpv `vf_d3d11vpp.c`）；上变换生效时给合成器的内容峰值也用该 Luminance。成本 4K ≈ 4.9–5.8 ms/源帧。
- **UI**：`QualityPopup` 只放开关 + Advanced（`mdi-tune`）→ `TrueHdrAdvancedPopup` 四条 slider + Reset、Debanding 两态；Reset = SDK 默认，Luminance 例外（回面板峰值）；Luminance 有 Auto/Manual 覆盖（Auto 跟面板）。持久化键 `upHdrEnabled/LumOverride/Luminance/Saturation/Contrast/MiddleGray/Debanding`。
- ⚠ **同步 mpv API 死锁**：`mpv_set_property` 等 core dispatch lock，软解 + `vo=libmpv` 直渲时若 core 卡在等 DR 图像会循环死锁（gdb 实证）。已修：`setHdrTarget` 幂等、首帧 `reevaluate` 排队到 GUI 线程、运行期目标切换改异步属性写（2027-01-01）；**软解片源做 HDR 切换验收必须覆盖这一格**。

### 界面层级（z）约定（2026-12-01）

窗口内是普通 Item，弹窗/工具提示是 **Popup**（渲染在窗口 overlay 里，只和彼此按 `Popup.z` 排序；
普通 Item 的 z 不参与这个比较）。**同 z 的兄弟按声明顺序**：后声明的画在上面。

窗口内 Item（`main.qml`）：

| z | 内容 |
|---|---|
| 0 | Video，以及 `uiLayer` 里的 chrome：TopBar、CenterPlayBtn、IdleScreen、BottomBar（SeekPreview 是 BottomBar 的子项）——它们之间只靠声明顺序 |
| 90 | **所有 OSD 同一层**：3D 控制提示、3D 管线 OSD、消息 OSD（2D/3D）、音量 OSD、Toast（2D/3D）、进度 OSD |
| 100 | 3D 热键帮助（全屏面板；只有它需要压在其它 OSD 之上） |

Popup（窗口 overlay，按 `Popup.z` 排序）：

| z | 内容 |
|---|---|
| 0 | `PopupBase` 子类（音量/画质/TrueHDR/Speed/Aspect/Url/About/StereoPicker）、ContextMenu 与它的二级面板（二级靠"后打开"叠在主菜单上） |
| 10 | `PlaylistPanel`（Drawer） |
| **100** | **所有 `ToolTip`**（`IconButton` 的、播放列表条目路径的） |

规则：

- **工具提示永远高于面板**。Popup 默认 z=0，而播放列表面板是 z=10 → 默认值的 tooltip 会被面板
  盖住（2026-12-01 用户报"播放列表条目的 tooltip 被播放列表本身遮挡"），所以两处 ToolTip 都显式写
  `z: 100`。
- **同类浮层不要为细微差别拆 z**（2026-12-01 用户要求）：以前 OSD 分成 97/98/99，实际它们从不同时
  争同一块区域，纯属噪音——现在统一 90，顺序由声明顺序决定。只有"全屏帮助"这种确实要压在所有 OSD
  之上的才单独给一层（100）。
- 新增面板/浮层设 z 时，检查 tooltip 的 z 是否仍比它高。
- **小窗口下的弹窗定位（2026-12-21 用户报"VFX 面板在小窗口跑出窗口/显示不全"）**：
  `PopupBase.positionToTarget()` 的 x/y 必须夹在
  `[screenMargin, parentSize - popupSize - screenMargin]`；上界不能小于下界（弹窗比窗口
  大时只会钉在 margin 上，不能变成负数）。窗口 resize 或弹窗尺寸变化时要重新定位。
  内容超过窗口时由具体弹窗负责：`QualityPopup`/`TrueHdrAdvancedPopup` 宽度按窗口收窄，
  内容放进 `Flickable`（带 `ScrollBar`）滚动；`QualityPopup` 的按钮行用 `Flow` 自动换行。
  不要假设窗口至少 360×640；正常尺寸下布局与位置保持原样。
  ⚠ **自定义 `ScrollBar` 的 `contentItem` 后，Basic 样式自带的自动隐藏就失效了**（它写在
  默认 `contentItem` 的 `opacity` 里）；必须显式写 `visible: size > 0 && size < 1.0`，
  否则窗口够大时滚动条也一直可见（2026-12-21 用户报）。

### 渲染循环（Qt Quick）

- **纯请求驱动**：mpv update callback（按帧率推送；无活动时完全静默）→ QueuedConnection → 条件 requestRender（`mpv_->update() > 0 || renderRequested_`）→ updatePaintNode → render + reportSwap + vkQueueWaitIdle。**无心跳/无自主循环**——旧文档的"200ms 心跳"模型已证伪。
- `QSG_RENDER_LOOP=basic` 必须（threaded 每帧渲染饿死事件循环）。**绝不无条件 update()/postEvent**（渲染风暴回归教训）。`aboutToBlock` 兜底已删除（`Video.cpp:377` 注释确认）。
  ⚠ benchmark 例外：`Video::setBenchmarkUnthrottled(true)`（main 只在 `--benchmark` 设置）时
  `requestRender()` 每帧额外 post 一个 `UpdateRequest`，绕过 Wayland frame-callback 节拍（0.8.3
  删掉旧的全局 workaround 后，benchmark 吞吐会被显示刷新率封顶）。正常播放必须保持只 `update()`；
  不要把这个开关接到正常播放。
- 卡死归因：目录播放概率性卡死根因 = filter 每帧 `get_render_target_size` 持锁等渲染线程 → vo_libmpv.c 无锁读（__atomic relaxed）已修复。
- **Xid 109**（全屏切换 device loss）：根因 = `Video::ensureRenderTarget` 销毁 rtImage 前无 GPU 同步（Vulkan UAF）→ 销毁前无条件 `vkQueueWaitIdle` 修复（`tests/fs_stress.sh` 验证）。
- ⚠ **GUI 线程（= 渲染线程）不得同步调 mpv API**（`mpv_get_property` / `mpv_set_property` / `mpv_command` 都要等 core 的 dispatch 锁）：软解 + `vo=libmpv` 时 DR 帧分配**只由 GUI 线程**在 `mpv_render_context_update()` 里服务（`vo_libmpv.c:443`），GUI 一旦阻塞 → 解码线程等 DR、core 卡在 `send_packet` → 双向死锁（窗口完全无响应、只能杀进程）。**2026-10-24 实证**：v0.4.3 的 path 观察器回调里 `refreshCanDeleteCurrentFile()` 同步重读 `path`，软解启动 1080p h264/hevc 必挂（gdb：GUI 在 `mp_dispatch_lock`、core 在 `send_packet`、解码线程在 `dr_helper_get_image`）。规则：GUI 线程的属性读用观察器缓存/事件线程读，写与命令一律 `*Async`；启动/idle（core 空闲、无解码线程等 DR）的同步调用可保留（`restorePlaylist*`/`resumeLastPath`）。
- **损坏文件的硬解回退 = mpv 原生行为，接受**（2026-10-24 用户定）：`hwdec-software-fallback` 默认 3 连错（`AVERROR_INVALIDDATA` 也算）→ `force_fallback()` 永久软解；实测 h264 空洞冻结 9.2s（新软解器等关键帧）vs 保持硬解 4.1s。mpv 判据不区分"码流坏/硬件坏"，属上游设计；不做本地补丁，也不改 UI 的 "software-only" 判定（回退后按钮仍禁用，重开文件即恢复硬解）。


### 时间文本：单一事实源 `src/client/TimeFormat.h`（2026-11-29）

全 UI 的时钟文本只有一种格式：**≥1 小时用 `h:mm:ss`，否则 `m:ss`**（与光盘 title 行、
章节行一直以来的显示一致）。C++ 用 `TimeFormat.h` 的 `vsrClockFromMs/FromSeconds`，
QML 用 `viewModel.formatTime(ms)`（Q_INVOKABLE，薄封装）。
覆盖：底栏 `当前 / 总长`、进度条悬停气泡、OSD 的 `Time` 行、章节行、3D 音量/进度条、光盘
title 枚举日志。
⚠ **不要在任何文件里再写一遍同样的换算**（改之前有 4 份：`formatTime` 只有 `m:ss` 导致
1:37:47 的片子显示成 `97:47`、OSD 用零填充 `HH:MM:SS`、章节行与 3D 条各写一份 QML 版）。
OSD 以前是 `00:03:12 / 01:18:30`，现在与其它处一致（`3:12 / 1:18:30`）。

### 启动与会话行为（2026-10-17）

- **命令行输入 = 播放列表（mpv 语义，2026-10-18）**：位置参数与 `--playlist <file|->` 按**出现顺序**登记（`Options::Input`）；`--playlist` 的内容在展开时插入它出现的位置。多条 → 首条 `loadfile`（replace + 播放）+ 其余 `loadfile … append`（`MpvController::appendFile`）。播放列表文件 = m3u/纯文本（跳过空行与 `#` 注释，去行尾 CR），`-` = 从 stdin 读到 **EOF**（ff2mpv wrapper 的 `--playlist=-` 就是这条；交互式终端下别用，会一直等）。给了输入就**不**走 idle 恢复、也不恢复上次列表；展开后为空 → 不载入媒体（对齐 mpv 空列表 → idle）。展开在读入时做（`main.cpp: expandInputs()`），`Options::parse` 保持纯字符串解析、不做 I/O。
- **桌面入口的 Exec 必须是 `%U`（不能是 `%f`），否则 Dolphin 多选打开会起多个实例（2026-11-29）**：
  KDE 的"多选 → 右键 → 打开方式"走 `KFileItemActions` → `KIO::ApplicationLauncherJob`，它按
  `urls.count() > 1 && !KService::allowMultipleFiles()` 决定起几个进程（kio `applicationlauncherjob.cpp`），
  而 `allowMultipleFiles()` 只在 Exec 里出现 **%U/%F** 时为真（用 KService 探针实测：`%f` → false，
  `%U`/`%F` → true）。写 `%f` 就会每个文件起一个播放器。命令行从 0.3.0 起就按 mpv 语义接受多个位置
  参数（首条播放、其余入队，目录交给 mpv 展开），`file://` URL 在 `PlayerViewModel::openFiles` 里经
  `toLocalPath()` 转成本地路径，所以换 `%U` 之后多选 = 一个进程 + 一条播放列表。`data/vsr-player.desktop.in`
  里也写了这段理由，别"简化"回 `%f`。
- **无参数启动 = idle**：只恢复上次播放列表（`restorePlaylistIdle()` 全 `loadfile … append`，mpv 无 current 条目 → 不解码、不建滤镜链、不 Load 引擎、不做续播 seek），按播放才 `resumeLastPath()` → `playlist-play-index` 载入，mpv 用 watch_later 自动恢复上次进度。命令行给了文件、或显式 `-- --pause=yes` → 立即载入（mpv 语义）。
- 起因：曾有"启动暂停"实现（`pause=yes` 选项 + 启动即载入），但 mpv 精确 seek 会把"关键帧→目标位置"的帧**过完滤镜链再丢掉**（实测 `start=12.302`/关键帧 6.25s → 142 源帧、VFG 570 输出帧白跑、海报晚 1.6s）；日志里那批 `vfg-status` 是丢弃帧不是播放。完整测量与被否方案：`docs/memory/startup-idle-policy.md`。
- idle 时 mpv 的 `pause` 初值为 false → `pause` 观察器按 `updatePlaying(!p && fileLoaded_)` 判定，否则 UI 未载入就显示"播放中"。
- **引擎预热只对"有 AI 设备"的机器生效，且预热期间要显示正确的空状态卡（2026-11-29）**：
  冷启动预热（`main.cpp` 的 `warmupProc`）在 `~/.nv/ComputeCache` 为空时用随包 `mpv-vsr`
  跑 4 帧把内核编译掉，并把 `loadFile` 推迟到子进程退出（异步：`QProcess` + `finished`，
  **不阻塞**；`FailedToStart` 时 Qt 不发 `finished`，必须另接 `errorOccurred`，否则只能等
  90 s 兜底）。判据必须是 `aiAvailable && cache 为空`——无 CUDA 的机器上 `~/.nv` **永远
  不会出现**，只看缓存会让每次启动都白等（zmq-ally / AMD 核显实测 2.1 s），且这期间
  `mediaPhase` 为 0 → 窗口显示"拖文件进来"的 idle 卡；用户 2026-11-29 报的"打开网络视频时
  仍显示 idle 弹窗"就是它，**与网络路径无关**（本地文件同样复现）。
  现在 `mediaPhase` 三态齐用：`0 idle / 1 opening / 3 failed`；预热推迟期间调
  `PlayerViewModel::notePrewarm()` 进 1，空状态卡显示 "Opening… / 首次运行：正在编译 AI
  内核…"；从 idle 打开任何源（`openFiles` / `resumeLastPath`）也进 1 并显示源名，出口 =
  `FILE_LOADED`→2、`END_FILE`/失败→3、`stop`→0（不会停在 1）。文案走 i18n（`Opening…`、
  `First run: compiling AI kernels…`）。
- **`--audio-wait-open` 自 mpv 0.33 起就是空操作（0.42 / master 仍如此，2026-11-27 复核）**：
  选项 → `opts->audio_wait_open`，唯一消费者在 `player/audio.c:496` 把它写进
  `ao_chain.ao_resume_time`（声明 `player/core.h:201`），**全树没有任何读取者**。
  v0.32.0 里还有读点（`audio.c:833`：未到时间就 `mp_set_timeout()` + return，真的压住音频）；
  2020-08-28 上游 `b74c09efb`（"audio: refactor how data is passed to AO"，随 v0.33.0 发布）
  把 `fill_audio_out_buffers()` 拆成 `check_audio_start()`/`audio_start_ao()` 时**只搬了按
  A/V pts 差延迟，没有搬 wait_open 语义**，字段和写入被遗留至今（`DOCS/man/options.rst:2497`
  仍宣传这个等待效果 → 上游死选项 + 文档脱节）。想"等音频设备就绪再起播"不能靠它；
  复核命令：`mpv --no-config --no-video --ao=null --audio-wait-open=30 --audio-stream-silence=yes tone.wav`
  （2 s 素材：有效实现要压 30 s，0.42 实测 2.1 s 播完，与 `=0` 差 5 ms 噪声；`ao=null` 默认是
  **timed**，所以这组有判别力——`ao=pcm` / encode 模式是 untimed，就算修好也按设计被忽略）。
  **上游状态（2026-11-27 联网核实）**：0.42.0 tag = 2026-11-05（不含修复）；2026-11-22 有人提了
  [PR #18890 "Fix --audio-wait-open with silent lead-in on open"](https://github.com/mpv-player/mpv/pull/18890)
  （open、0 review、1 提交 +58/−22）：开 AO 即流静音（新增 `AO_INIT_WAIT_OPEN`），并在
  `fill_audio_out_buffers()` 里用 `mp_set_timeout()` 压住 `STATUS_READY` 直到 `ao_resume_time`
  （patch 里那句 `- if (ao_c->ao && mp_async_queue_is_full(...))` 正是 0.42 缺读点的位置）。
  即上游也认定这是 bug、症状是「HDMI/eARC 接收机锁流时前 0.4–1.5 s 被吃掉」——与我们那个
  「首 1–2 声静音」同属一类。想真要这个效果：等它合并后升 mpv，或本地移植该 patch。
- **播放列表条目名 = 交给 mpv，不在客户端做名字表（2026-10-27）**：
  （0.42 起一张盘在播放列表里只有一条条目（ISO 的路径），盘上 title 改成
  「标题」面板里的 edition —— 见「光盘」一节；"名字一律来自 mpv" 这条原则不变。）
  - 症状：ISO 展开的 title 全显示成 iso 文件名；**关掉再以无参数启动**（idle 恢复列表）
    之后又变回 iso 文件名。
  - 根因（两段）：① `PlaylistModel` 只按路径推导显示名（`bd://mpls/N//…` 的 basename
    就是 ISO 名）；② 启动恢复是逐条 `loadfile bd://mpls/N//…`，**这些条目没有 title**
    （title 只在 mpv 展开 ISO 时才生成），于是名字又丢了。
  - 结论：**名字的唯一来源是 mpv 的 playlist 条目 `title`**
    （`player/command.c` 的 `{"title", SUB_PROP_STR(e->title)}`），客户端只负责显示。
    曾经试过在客户端维护"路径→名字"表和 `bdisc::labelFor` 注册表，被用户否掉
    （"正确的方法不是从 demux 那块入手吗"）——确实是 hack：既重复了 mpv 的能力，
    又要在"空 title 不覆盖旧名字"上打补丁。
  - **落地做法**：播放列表持久化成 **m3u8 快照**（`~/.local/share/vsr-player/last-playlist.m3u8`）：
    ```
    #EXTM3U
    #VSR-CURRENT:<当前索引>          ← 自定义注释，mpv 忽略
    #EXTINF:-1,Title 6 · 1:18:30    ← 条目名（mpv 给的 title）
    bd://mpls/00003//home/…/x.iso
    ```
    恢复时用 mpv 原生 **`loadlist <快照> [append]`** → `demux_playlist` 的 m3u 解析器
    把 `#EXTINF` 变成 `e->title`（`parse_m3u`，与 ISO 展开同一套机制）；
    条目名再经 `PlaylistModel::setSnapshot(paths, current, titles)` 显示。
    `restoredFiles()` 直接解析这份快照（缺文件时回退旧 `playlist`/`playlistCurrent`
    settings 键，兼容老安装）。
  - 结果：`bdisc::labelFor/registerLabel/urlFor` 与 `BlurayTitle::label` 已**全部删除**；
    `PlaylistModel::displayName()` 回到"只用 basename"，名字一律来自 mpv。
  - 验证钩子：RPC `get-playlist` 打印 mpv 侧 `title/filename`（带 `*`=current、`P`=playing）
    与模型侧 `model.display`。实测：ISO 会话与无参数重启都显示
    `Title 1 · 0:00:00 … Title 6 · 1:18:30`；普通视频列表仍显示文件名，索引也随快照恢复。
  - ⚠ **恢复后的 bd:// 条目一开始点不动（2026-10-27 修；2026-11-26 已随基座更新撤销，
    见「光盘」一节——现在按 mpv 默认行为拒绝本地列表里的 `bd://` 条目）**：`bd` stream 的
    `stream_origin` 是 **UNSAFE**，mpv 的 origin 检查只放行 DIRECT 来源；m3u 快照
    是本地文件（FS 来源）→ 里面的 `bd://` 条目被拒。而 `stream_create()` 的循环把
    UNSAFE 当 NO_MATCH 继续，最终**报成 "No protocol handler found"**（很容易误判成
    "URL 存错了"）。修法（`src/mpv/demux/demux_playlist.c`）：本地
    播放列表（`demuxer->stream_origin == STREAM_ORIGIN_FS`）里以 `bd:`/`bluray:`
    开头的条目逐条提升为 `STREAM_ORIGIN_DIRECT`；**远程列表仍按 mpv 原始策略拒绝**。
    验证：重启→列表有 title→点任一 title 正常播放（日志 `Playing: bd://…` 后直接出
    音频/视频流，无协议错误）。
- **打开文件夹 = mpv 原生目录展开（2026-10-21）**：`openFiles` **不扫描目录**，目录路径原样交给 mpv `loadfile`（`main.qml` 的 FolderDialog 用 mode 0，与拖入窗口的 DropArea 同一条通路）。mpv `demux_playlist` 按 `--directory-mode`（默认 lazy）与 `directory-filter-types`（默认 video/audio/image/archive/playlist）展开：顶层媒体成条目（文件在前、目录在后，`mp_natural_sort_cmp`）、**子目录作为条目留在列表**、点击时再展开（`playlist-play-index` 后目录条目原地替换为其内容，`PlaylistModel` 前缀 diff 照常处理）。旧实现（mode 3）用 Qt `QDir::entryList` 只扫顶层固定扩展名表 → 子目录/图片/播放列表全丢，与拖放不一致，已删除。证据：测试目录（2 媒体 + 1 子目录 + 1 软链目录 + txt/srt）装载后 mpv 与播放器均 4 条目，点目录条目展开为其中文件。
- **播放列表面板"空白"根因与修法（2026-10-21）**：`PlaylistPanel` 是 `Drawer`（Popup）。关闭时 popup 内容从场景树摘除；**关闭期间**播放列表增删（换片/追加/目录展开）后，ListView 的 delegate 保持旧几何（实测 120→20 条重开后 delegate y 仍是 4326..4872，而 contentHeight=840）→ 视口内没有任何条目 = 面板空白，且**不自愈**（第一次滚轮才跳回）。修法：ListView 放进 `Loader`，`onOpened` 创建 / `onClosed` 销毁（每次打开都是全新布局）；另加 `clampScroll()`（`contentHeight/height/count` 变化时 `Qt.callLater` 夹 contentY，`boundsBehavior: StopAtBounds`）与滚轮 handler 对**全部** wheel 帧 `accept`、写入前 `cancelFlick()`（避免手写 contentY 与 Flickable 的 wheel flick 两套滚动互相打断）。验证：修复前重开截图为空，修复后显示 20 条；120 条滚到底 contentY=4368、末条 120 可见。新 ListView 全新建局 → 每次打开都会重建；`onLoaded` 里 `positionViewAtIndex(currentIndex, ListView.Center)` 把当前播放条目居中（实测 index 61/120 → contentY=2205，前后各 ~16 条可见），无 current（`currentIndex<0`）时回到顶部。
- **两个拖放区（2026-10-21 确认）**：A = 窗口级 `DropArea`（`main.qml`）→ mode 0，**完全重置**播放列表（首条 replace 播放、其余 append 排队）；B = `PlaylistPanel` 的 `DropArea` → mode 1，**追加**（不打断当前播放）。面板打开时 B 在 popup overlay（`QQuickOverlay` 是 contentItem 的子项、创建在 QML 根之后）里叠在 A 之上，Qt 的拖放投递按 `paintOrderChildItems()` **从上到下找第一个接受者**（`qquickdeliveryagent.cpp: deliverDragEvent`），所以两个区不会同时触发。**追加目录**同样走 mpv 原生语义：`loadfile <dir> append` 只留一个目录条目、点击才展开（实测：追加后列表 = `[/tmp/vsr-dir-test]`，点击 → 4 条目并播放首条）。
  菜单侧同语义（2026-10-21）：右键菜单 = "Add files to playlist"（FileDialog mode 1）+ "Add folder to playlist"（FolderDialog mode 1，同一 `folderDialog` 实例靠 `mode` 属性区分标题与 `onAccepted`）；"打开文件/文件夹"仍分开（平台对话框不能同时选文件与目录），但两者与追加共用 `openFiles` 单一入口，目录路径一律交给 mpv。

### 设置与按文件记忆（2026-12-22）

- **全局 QSettings**（`~/.config/vsr-player/vsr-player.conf`）：VFX/TrueHDR 参数、`loopMode`、`aspect`、`deintMode`、`rotMode`、`volume`、`discMenuBoot`、界面开关、`stereoScreen`/`stereoOutput` 等。**`speed` 不再持久化**（session-only；启动默认 1.0，`-- --speed` 可作初始值），旧 `speed` 键启动时删除。**`volume` 是全局**，退出/音量弹窗关闭时保存。
- **`watch_later` 只记位置**：`MpvController` 设置 `watch-later-options=start`；其余 per-file 选项（volume/speed/edition/aid/vid/sid/sub-delay/sub-visibility/deinterlace/aspect/rotate/crop…）不再由 mpv 读写。旧 watch_later 文件里的非 `start` 选项在 `PlayerViewModel::loadSettings()` 启动迁移时剥掉（保留 `start=` 和注释/redirect 行）——mpv 读取旧文件时不会按新列表过滤，不迁移会在升级后第一次播放被旧值覆盖。
- **按文件记忆 = `track-memory.json`**（LRU 10）：`aid/vid/sid`、外部字幕 `subs/sel`、`subVisible`、`subDelay`、`audioDelay`、手动网络流 `edition`。`subVisible` 现在真的保存/恢复（之前只存在 watch_later 且注释与实现不符）；`edition` 只记网络流手动选择（自动流不记；光盘 title 不持久化，保持 disc-menu 启动策略）。`clearSubtitleMemory()` 走 `trackMem_`/JSON，不再碰旧 QSettings 键。
- **`blurayDevice` 删除**：v0.5.0 遗留的全局兜底（只读不写）；当前 ISO 直接交给 mpv 展开、条目 URL 自带设备，不再兼容旧裸 `bd://` 快照。
- **`volume` 的全局语义**：`watch_later` 不再存 volume，mpv 不会按文件覆盖；`onFileLoaded` 仍用 mpv 实际音量同步 `requestedVolume_`（兼容 `-- --volume`）。

### 无参数启动"概率性自动播放"（2026-11-15 报告 + 当天定位并修复）

**现象**（用户报）：**不给任何命令行输入**启动播放器（应 idle：只恢复列表、不载入媒体），
**有几率**自己开始播放。

**根因**（2026-11-15 定位）：`main.cpp` 的启动分支按"有没有 watch_later 存档"二选一——
`idleStart = !explicitPause && 有存档`。**缺存档**（新文件、播到接近结尾、存档被删）时会走
`viewModel.restorePlaylist()`，而它用的是 **`loadlist`（不带 append）**：mpv 的
`cmd_loadlist` 对 `LOAD_TYPE_REPLACE` 会 `mp_set_playlist_entry(第一条)` → **直接开播**。
所以"自动播放"取决于存档在不在，表现为概率性；与缩略图/菜单改动无关。

**修法**：`idleStart` 改为 `!benchmark && opts.inputs.empty()`——**无参数启动永远 idle**，
只 `loadlist … append` 排队条目，绝不载入媒体（存档在不在都一样）。
验证：无参数启动 → `idle-active=yes`、`playlist-count=2`、`time-pos=None`、`mediaPhase=0`。

### 当前条目的移除 / 删除（2026-10-23）

两类动作共享同一套"前进"语义，**只差一条 `gio trash`**：

| 动作 | 快捷键 | 菜单项 | 是否动磁盘 |
|---|---|---|---|
| 从播放列表移除当前条目 | `Delete` | Remove from playlist（从播放列表移除） | 否 |
| 删除当前文件 | `Shift+Delete` | Delete file（删除文件） | 移到回收站 |

**前进语义全部由 mpv 的 `playlist-remove` 决定**（`player/command.c: cmd_playlist_remove`
→ `common/playlist.c: playlist_remove`；2026-10-23 实测四条）：

- 移除**当前**条目：`current` 指向后一条 + `PT_NEXT_ENTRY` → mpv 自己载入下一个；
- `pause` 是**全局属性、跨曲目保持** → 暂停状态下新条目载入但不播放（`time-pos` 不动），
  正是"当前暂停时下一个不立即播放"；
- 没有后继且 `loop-playlist=no` → `count=0 / pos=-1 / idle-active=yes`（停止并保持 idle）；
- `loop-playlist=inf` 且移除最后一个 → 回到剩余第一条继续（不 idle）。

因此客户端只发一条 `playlist-remove <playlist-pos>`，**不自己判断"有没有下一条/要不要停"**。
实现：`PlayerViewModel::removeCurrentFromPlaylist()`（读 `playlist-pos`，-1 则忽略）、
`deleteCurrentFile()`（先 `gio trash -- <path>`，成功才移除；失败保持列表不动并记 ERR）。

**可删条件**（`canDeleteCurrentFile`）：`path` 非空、不含 `://`（URL/流没有"文件"可删）、
`QFileInfo` 为常规文件且可写；相对路径按当前工作目录解析。菜单里 delete 项用
`hasMedia && canDeleteCurrentFile` 控制可见（`ContextMenu` 新增 `visibleWhen` 支持，
隐藏行**不占高度**，二级菜单 `subY` 的累加也要跳过隐藏行）。

⚠ **移除/清空后不能"复活"（2026-10-23 用户实测报的 bug）**：`play()` 的
`!fileLoaded_` 分支会走 `resumeLastPath()`，而 `resumeLastPath()` 在列表里找不到
`lastPath_` 时执行 `loadfile <lastPath_> append-play`——于是"移除最后一个条目/清空列表"
之后点播放，**刚被移除的文件又被追加回列表并播放**（现象：画面只是停住，再点播放又回来）。
修法：`playlist` 观察器在**列表变空**时清 `lastPath_` / `idlePlayIndex_` / `videoInfo_`，
并让 `play()` 在"既无 lastPath_ 也无 idlePlayIndex_"时直接返回。

⚠ **`playlist-clear` 不真清空**：mpv 的 `cmd_playlist_clear` 注释写明
"Supposed to clear the playlist, **except the currently played item**"——它保留当前项
（实测：2 条 → 清空后 count=1，当前文件继续播）。所以 `playlistClear()` 先
`playlist-clear`（其余条目删掉、当前项归位 index 0）再 `playlist-remove 0`，
才得到 count=0 + idle。面板的"清空"与条目 X 都走这条路径（X = `playlist-remove <index>`，
作用于当前条目时与菜单"从播放列表移除"完全同一条命令）。

⚠ **`gio trash` 在 tmpfs（`/tmp`）上会失败**（"不支持在系统内部挂载上的丢弃到回收站操作"）
——此时按设计**不改播放列表**（文件还在），只记 ERR。测试要用 `$HOME` 下的文件。
⚠ RPC 同步提供 `remove-current` / `delete-current`（测试与脚本用）。


### 快进/快退（连续 seek 门控，2026-10-21）

- **键位**：Qt Quick 自己处理（`main.qml` 的 `Keys.onPressed`，**从不把按键喂给 mpv 的 input 层**）：`←/→` = ±5 s，`Shift` = ±10 s；mpv 默认是 `seek ∓5`（相对、**关键帧**精度）+ `Shift` = ±1 s exact + `↑/↓` = ±60 s（`third_party/mpv/etc/input.conf`，编译时嵌入）。
- **mpv 的既有机制**：`cmd_seek` 恒带 `MPSEEK_FLAG_DELAY`；`execute_queued_seek()`（`player/playloop.c`）只在"上次 seek 起 0.3 s 内且还没出帧"时延后，超时就丢弃在途 seek 按最新目标重启；相对 seek 在 `queue_seek()` 里**累加**。`--hr-seek` 默认值 2（`default`）= **绝对 seek 走精确（HR）、相对 seek 走关键帧**。
- **按住不放的真实行为（实测，720p av1 470 s 素材）**：mpv 自带（IPC `keydown RIGHT`，默认 200 ms/40 Hz）1 s 内执行 34 次 seek、只出 **15 帧**、位置 +224 s（一次跳 12–43 s）；25 Hz/600 ms（= KDE 默认重复率）2 s → 36 次 seek / **29 帧** / +255 s。本项目同 25 Hz、无滤镜：50 发 / **29 帧** / +245 s → **两者同量级**，即"按住 = 整段跳画面"是 mpv 语义本身，不是我们跑偏。滤镜一开（VSR 2×）单次 5 s 精确 seek 要 **200–770 ms**，于是 2 s 内只出 1 帧、位置跳 30–40 s。
- **当前实现（2026-10-21，含 bug 修复）**：完成信号 = **`MPV_EVENT_PLAYBACK_RESTART`**（`main.cpp` 事件线程 → `PlayerViewModel::notePlaybackRestart()`），**不能用 `seeking` 属性观察**——libmpv 对观察属性做**值去重**（`player/client.c: send_client_property_changes()` 只在当前值与上次下发的不同时才发事件），连续 seek 时 true/false 互相抵消，最后一条完成通知可能根本不送达。实测症状：**拖进度条（一次拖动会连发多个绝对 seek）之后再按方向键永久卡在同一位置**（`seekInFlight_` 卡住，5 s 兜底也会被后续按键不断重置 `seekIssueMs_` 而失效）。事件流不去重、逐次到达；回调里再用 `seeking` 复核一次（新 seek 已开始 → 忽略迟到的旧完成事件）。`seekAbsolute()` 发出即置位 + 记 `seekIssueMs_`；`seekRelative()` 在途期间**直接丢弃**本次步进（不排队、不累加）。兜底：5 s 超时放行（不可 seek 的流），`isLiveSource()` 直播流不参与门控。
- **验证**：VSR 2× + 25/60 Hz 连发 2 s → 50/120 次请求里只执行 5 步、每步严格 +5 s（samples 51.1→56.1→61.2→66.2→71.2→76.3），此前同样条件为 1 帧、跳 30–40 s；无滤镜 25 Hz → ~27 步/2 s（≈ 重复率上限，与 mpv 的 29 帧一致）。间隔 100 ms 的两次点按只前进 5 s（第二次在途被丢弃，符合"过程中的 seek 抛弃"），间隔 900 ms 两次 = +10 s；暂停态步进、后退、恢复均实测正常。**回归**：进度条拖动 burst（10 次绝对 seek @15 ms，含重复值）后 +5 正常（修复前卡死）；绝对 seek 后 30 ms 内的 +5 仍被正确丢弃（不会提前放行）。
- **注意**：这是**客户端门控**，不是 mpv 内置能力（mpv 自己的 0.3 s 合并窗口做不到"每步出帧"）。`currentTime_` 仍是乐观更新（发出即更新 UI），门控保证它和落点一致，因为精确 seek 落在目标时间戳上。
- **seek 固定开销的构成（2026-10-21 实测 + 修复）**：1080p 29.97 素材、精确（HR）绝对 seek，**耗时与跳多远无关**（+2/+10/+30 s 同值）——mpv 的 hr-seek framedrop 在解码器层丢掉目标前的帧，滤镜不处理它们。分配置中位数：无滤镜/`set-vsr off` **35 ms**、仅 VFG(k=2) 42 ms、仅 VSR 330 ms、VSR+VFG 366 ms。日志每次 seek 都有 `vsr: reset (engine destroyed)` → 根因是 **`vf_vsr.c` 的 `f_reset` 每次 seek 都 `vsr_destroy`（销毁引擎）+ 下帧重建**；`vf_vfg.c`/`vf_rife.c` 的 `f_reset` 明确**保留引擎**（"重新 Load 代价高"）。修法 = vf_vsr 的 `f_reset` 同样保留引擎（只清 `frame_count`/`status_emit`），位深/尺寸变化仍由 `ensure_vsr` 触发重建、CUDA context 变化仍由 `ensure_cuda` 处理；顺带把 `vsr: init` 从 VERBOSE 提到 INFO（与 `vfg: init` 一致）。**效果：仅 VSR 330→180 ms、VSR+VFG 366→220 ms**。剩余 ~145 ms **不在 vf_vsr 内**（临时插桩实测：reset 后首帧 3–4 ms 到达、单帧处理 6 ms；而 VSR off 只要 35 ms）→ 在滤镜之后的 VO/渲染路径（VSR 输出 2560×1440 CUDA 帧）。
- **passthrough 不再销毁 VSR 引擎（2026-11-27 修）**：passthrough 分支原本
  `vsr_destroy(&p->vsr)`——从初始提交 `4b70753`（2026-08-04）起就没动过，而
  2026-10-21 那次"保留引擎"只改在 `f_reset`（seek）这一处。于是 `scale=auto` 在
  窗口缩小到 1:1 时进 passthrough（引擎被销毁）、窗口放大回来又要 **init + Load +
  warmup**（4K ≈0.2 s 画面停顿，2026-11-27 用户实测报"缩放后明显停顿"）。
  修法：passthrough 只标记状态、**保留引擎**；回来时 `ensure_vsr()` 的
  `in_same && !out_same` 分支走 `vsr_set_output()`（`VSR: output … (engine kept)`，
  与重建逐字节一致，PSNR 999 dB）。**软解帧（sw_input）例外**：context 可能已换/消失，
  引擎缓冲在旧 context 里，仍需销毁。实测（30 s 素材 + 4 次全屏来回）：只有首次
  创建引擎出现一次 `vsr: init`，之后每次都是 `VSR: output … (engine kept)`。
  代价：passthrough 期间仍占显存（引擎 + in/out 图）。VFG 那边每次仍必须 `Load`（见上一条）。
- **两个被实测否掉的"优化方向"（2026-10-21，用户提出）**：① **seek 期间暂停播放**——不符合 mpv 用法（mpv seek 时内部就是 seeking 状态：不显示新帧、清音频缓冲，但**不改 `pause` 属性**），而且实测**暂停态 seek 与播放态同值（~177 ms）**，无收益；副作用是 `pause` 观察器/播放图标/watch-later 状态抖动。② **seek 期间 VSR/VFG/TrueHDR 全直通**——省不掉那 145 ms（它不在滤镜里），且 VSR 直通=输出尺寸 1×（vs 1.33×/2×）→ 滤镜链 + `vo=libmpv` 共享图/合成纹理每步重建，还会显示未超分帧；引擎重载那部分已经用"保留引擎"从根上解决。
- **seek 目标之前的帧被喂进滤镜链 → 已修（2026-10-21，把 seek 从 212 ms 降到 ~40 ms）**：A/B（1080p29.97、精确 seek、VSR+VFG）：VSR auto **212–216 ms**、`set-vsr off` **40–47 ms**、固定 `--scale 2` **265 ms**；无音频同样 207–227 ms（排除音频）。**不在 VO 侧**：`VSR_LOG_VIDEO=1` 逐帧日志显示 seek 期间只渲染 2 帧且 `rnd≈0.2 ms`（无新帧）。**根因**：`vf_vsr` 里临时打印 `mpi->pts` 看到——seek 到 45 s 后滤镜处理的是 **pts=40.04、40.11…**（demux 落到的关键帧、目标之前）的帧，每 6.2 ms 一帧连续进 VSR 直到越过目标；这些帧最终在 VO 被丢弃（画面正确）但 VSR 白跑。`hr_seek_framedrop` 只在解码器层按 packet 丢，对这条链不生效/不充分。**实现**：`vf_vsr` 加 `skip_before_pts`（`vf-command vsr seek-target <秒>`，0=清除）；`f_process` 在**同一次调用里循环拉取**丢弃 `pts < target-5ms` 的帧（早先每帧 `mark_progress`+return 绕图一圈，实测每帧框架开销 ~0.3 ms；改成 drop loop 后单帧只剩解码成本），首个 `pts >= target` 的帧照常处理，但**标记不在此清除**（见下一条）。⚠ 若不 `mark_progress`/不循环直接 return，下游取帧请求落空 → 整条链卡死在 `seeking`（踩过）。客户端 `seekAbsolute()` 在 seek 命令**之前**发该命令；**不要在 `notePlaybackRestart()` 里从事件线程补发清除**——跨线程的 async 命令顺序不保证，清除可能插到下一步的 marker 之后把那一步的跳过抹掉；滤镜侧只在 3 s 过期 / 下一次 seek-target 时清，直播流客户端不发 marker。**效果**：VSR 开启时精确 seek 典型 **40–130 ms**（原来 212 ms；按住 25 Hz 实测 ~9 步/3 s vs 修复前 ~2.5 步/3 s，VSR 直通上限 ~15 步/3 s）。
- **marker 必须留到过期，否则"偶发特别慢"（2026-10-22 实测更正）**：一次 seek 里 mpv 会把目标之前的帧**喂两遍**——第一遍驱动到目标（marker 生效，drop loop 丢 297–450 帧），随后 `vsr: reset`（链 reset）之后再从更早的位置喂 60–130 帧（0.5–2 s 的量）。早先实现"首个 >= 目标的帧就清 marker"，这批迟到帧便逐帧进引擎（2.8 ms/帧）→ 单次 seek 多 **200–400 ms**，正是按住方向键时"连续几次快必有一次特别慢"。**修法**：marker 只在 3 s 过期或下一次 `seek-target` 时清除，正常播放零影响（每帧只多一次 pts 比较）。**实测（catlove_470s，60 fps，VSR auto 2×）**：单步中位 **53 ms**（p90 137 / max 167），按住 25 Hz 3 s → **29 步 / +148 s**（修前 12 步 / +64 s），与 `set-vsr off` 的 29 步 / +149 s 持平；60 Hz → 33 步 / +168 s（VSR off 46 步 / +234 s）。⚠ 之前"剩余慢步 = 精确 seek 固有解码成本（VSR off 同样慢）"的结论**作废**：那次 VSR off 的 324 ms 也是迟到帧 + 当时的系统负载所致，与 VSR 无关。
- **不改用关键帧 seek（实测否决）**：mpv 原生相对 seek（`seek +5 relative`，即其方向键语义）在按住 25 Hz 时**累加**目标，3 s 内位置 +439 s（画面整段飞过），60 Hz 直接冲到文件尾并回绕；它的"每帧看着正常"只是因为画面在整段跳。门控 + 精确绝对 seek（每步严格 +5 s、落点精确）在修好 marker 之后速度已与关键帧同级，因此保留现语义。

### ⚠ 运行期选项"重建继承"（2026-10-27 修：关掉旋转后重播仍是旋转的）

**现象**（用户报）：播放中把旋转切到 90° 再关回 Off，之后每次播放**开始瞬间画面仍是旋转的**。

**根因**：链串（`vfOption()`）是**加载时**的快照，而运行期状态走 `vf-command`。二者不一致时：

1. mpv 重建用户滤镜链（解码器重配/换片/格式变化）→ 用**链串旧值**建实例（angle=90）；
2. 客户端在 reconfig 后又把当前值推回去（angle 0）→ 输出尺寸 1080×3840 ↔ 3840×1080 来回变；
3. 尺寸变化又触发重配 → 回到 1 —— **无限重建 + 尺寸翻转**（实测日志刷出几十轮
   `rot: 90 deg … -> angle 90 -> 0`，每次 `kernels compiled` 都是新实例）。

**修法**：滤镜实例重建时**继承"最后一次 vf-command 的状态"**（进程内 static，
`vf_rot.c` 的 `g_last_angle`、`vf_eye.c` 的 `g_last_mode/layout/half`），而不是回到链串值。
这样重建后立刻就是当前状态，尺寸不再翻转 → 循环消失、启动瞬间也不再闪旋转。

**验证**：配置里预置 `rotMode=90` 启动 → 播放中 `set-rotate 0` → `stop`/`play`：
重播瞬间尺寸就是 3840×1080；`rot: kernels compiled` 计数从几十次降到 **1** 次。

⚠ 这套 static 只对**会改变输出尺寸**的选项（rot / eye）是必需的（不改尺寸的选项
链串与运行期不一致最多影响一帧画面，不会形成重建循环）。`vf_vsr` 的 scale 实测不改
链串、也不触发重建循环（`vsr: init` 2 次，`vsr: reset` 0 次）。

### 旋转（vf_rot，CUDA 零拷贝，2026-10-25）

- **链上位置**：`hwup → rot → vsr → truehdr → vfg`（VFG 链；RIFE 链为
  `hwup → rot → rife → vsr`）。`@rot:rot=angle=N` 常驻链串（angle=0 直通），
  运行期 `vf-command rot angle N` 只改实例选项、不重建链；持久化键 `rotMode`
  （0|90|270；180 只给 vf-command/手工用，UI 不暴露）。
- **实现**（`src/mpv/video/filter/vf_rot.c`）：NVRTC 编译 `rot_u8/u16/u32` 三个
  kernel，直接读写 `IMGFMT_CUDA` 的 NV12/P010 平面——**零拷贝**，无
  hwdownload/hwupload。Y 平面按元素宽 1/2 字节；UV 平面按 **pair** 整体搬运
  （NV12 一对 U/V = 2B、P010 = 4B），否则 U/V 会互换。输出帧新 cuMemAlloc，
  hwctx = **旋转后尺寸**的 CUDA/NV12|P010 frames ctx（`mp_cuda_ensure_frames`；
  hwdownload 按 hwctx 尺寸解析，借用源尺寸会错乱/崩溃）。上下文借上游共享结构
  或 hwdec 帧（cuda_shared.h 同一套）。
- **语义**：90/270 为顺时针（270 = 逆时针 90°），90/270 交换 w/h 与 p_w/p_h；
  文件 rotate 元数据原样带出（菜单角度**叠加**在它之上，与 `--video-rotate` 一致）。
- **UI**：右键菜单 "Rotate" 二级面板 Off / 90° / 270°（与反交错共用同一个二级
  面板机制，`subIndex` 区分展开项）；RPC `set-rotate 0|90|270` / `get-rotate`。
- ⚠ 旋转在 VFG **之前** → 横转竖会让 VFG 输入变成竖屏（如 720x1280）走慢路径
  （见插帧一节的竖屏实测），竖转横则相反。这是"VFX 之前旋转"的固有代价。
- **非 CUDA 路径的旋转走 mpv `video-rotate`**（没有 CUDA 时链上没有 `vf_rot`）：
  `PlayerViewModel::setRotMode()` 在 `!aiAvailable` 时设 `video-rotate`（不改滤镜链；
  VO 采样时旋转，软/硬解帧都零拷贝，语义 = 菜单角度叠加文件 rotate 元数据）。
  `FILE_LOADED` 后强制重放（`applyVideoRotate(true)`）以保证全局旋转生效；
  CUDA 路径在 `FILE_LOADED`
  把它重置回 `no`，避免 `vf_rot` 与显示层旋转叠加。缩略图本来就使用同一选项。

### 3D 下的 VSR auto 倍率（2026-10-26，**按每眼算**）

**结论**：`scale=auto` 在 3D 下必须按"**单眼视口 vs 单眼源像素**"算，不能用整帧 vs
整块 framebuffer（那是 2D 的算法）。

```
eyeW = outW/2, eyeH = outH          （输出 framebuffer 恒为 SBS）
imgW/imgH（单眼源像素）:
  SBS 全: (srcW/2, srcH)      SBS 半: (srcW, srcH)
  TAB 全: (srcW, srcH/2)      TAB 半: (srcW, srcH)
need = min(eyeW/imgW, eyeH/imgH)    → 再按 SDK 支持集取档（4/3,1.5,2,3,4；≤1 → 1×）
```

- **SBS 全与 2D 公式代数等价**（`min((outW/2)/(W/2), outH/H) = min(outW/W, outH/H)`）
  → 历史上只用 SBS 全测试，所以一直没暴露。
- **TAB 全会偏软**：源每眼只取半高，2D 公式按整高比 → 实测 960×720 TAB 在
  3840×1080 上应 2.0×，旧公式只给 1.5×；1440×1080 TAB 应 1.33×，旧给 1.0×。
- **半幅会偏大**（源已沿 split 轴拉伸到整帧）：1920×360 SBS 半 应 1×，旧公式 2×。

**实现**：`vf_vsr` 两个选项 `stereo-layout`(-1|0|1) / `stereo-half`(0|1) 进**链串**
（所以链重建后自动恢复），运行期 `vf-command vsr stereo <sbs|tab> <full|half>|off`
热切（不重建链）。客户端由 `PlayerViewModel::setStereoMap()` 在
`StereoController::stateChanged`（含 J/K/L）时推。

⚠ **链重建会抹掉运行期 vf-command**：mpv 在解码器软硬切换/格式变化时用
**加载时的 vf 选项串**重建用户滤镜链（不只是 3D——rot/truehdr/vfg 的运行期值同样
受影响）。实测 3D 倍率在软硬解码切换后回到 2D 公式。修法 = 客户端挂
`MPV_EVENT_VIDEO_RECONFIG` → `replayStereoMap()` 补推（链串里也带值，双保险）。

**实测（本机 3840×1080 framebuffer，30fps 源 + VFG×2 → 60fps；目标 1080p@60）**：

| 场景 | 倍率 | VSR cost | 实测 fps | 丢帧 |
|---|---|---|---|---|
| 3840×1080 SBS 全（1080p 每眼） | 1.00 | passthrough | 60.0 | 0 |
| 3840×1080 SBS 半 | 1.00 | passthrough | 60.0 | 0 |
| 1920×1080 SBS 全 | 1.00 | passthrough | — | 0 |
| 1920×2160 TAB 全 | 1.00 | passthrough | 60.0 | 0 |
| 1280×720 SBS 全 | 1.50 | 3.4 ms | **60.00** | 0 |
| 960×720 TAB 全 | 2.00 | 2.3 ms | **60.00** | 0 |
| 640×360 SBS 全 | 3.00 | 1.0 ms | **60.00** | 0 |

GPU 占用：1080p 每眼 SBS（VSR 直通）+ VFG×2 @60fps = **13%**（RTX 5060 Ti）。
即 1080p@60 在 3D 下有大把余量；VSR 真正活跃的只有低于 1080p/眼 的 3D 片源，
最贵一档（1.5×）也只有 3.4 ms/源帧（×30 = 约 10% GPU）。

⚠ 测试钩子（无眼镜时也能测 3D 路径）：`set-stereo-map off|<sbs|tab> <full|half>`
（走客户端同一入口、会被重放）；另有通用 `vf-command <filter> <cmd> [arg]`。
测 3D 的 framebuffer 尺寸时用 `resize 1920 540`（DP-3 是 dpr 2 → framebuffer 3840×1080）。

### 3D 输出（OSD + 视频映射，2026-10-25，分支 feat/stereo-osd-prototype）

- 入口/流程：右键菜单 3D 三态 **Off / 3D片源 / 2D转3D**（运行期、不持久化，默认 Off）。
  3D片源 → 选择器（QScreen `model` + `name` + **物理分辨率**；**不假设 1080×2/
  不按宽高比猜眼镜**；屏幕记忆只做默认选中，不自动切屏/启动）→ Start。
  2D转3D 本期只弹提示，不启动。
- ⚠ Wayland 下 `QScreen::geometry` 是**逻辑**尺寸（VITURE 报 2844×800，物理
  3840×1080）；选择器通过 `kscreen-doctor -j` 的 `currentModeId` → mode `size`
  取物理分辨率；非 KDE 的 Wayland 从 `/sys/class/drm/card*-<connector>/modes`
  读内核首选模式（niri 等没有 kscreen-doctor），最后才退回 QScreen 尺寸。
  `QScreen::devicePixelRatio` 在 Wayland 分数缩放下也不可靠（niri 1.5× 时
  geometry=1440×960、dpr=2.0，物理是 2160×1440）。`QScreen::model`
  （VITURE/DELL/LG）用于显示名称。
- 菜单/选择器关闭顺序：`ContextMenu` 二级项**先发 subSig 再 close**——
  close 会拆 popup 的临时 grab/内容，之后 `root[subSig]` 的动态调用可能不生效
  （2026-10-25 实测 3D 二级项点击无反应）；主 QML 在 `onStereoSelected` 里
  **先 `contextMenu.close()`，再 `Qt.callLater` 打开选择器**，不能依赖
  “打开另一个 popup 自动关旧的”。`StereoPicker` 的 Start 仍先 close 再
  `stereo.start`。选择器打开时不再同步跑 `kscreen-doctor`（屏幕列表由
  screenAdded/Removed/geometryChanged 维护），避免点菜单后卡顿。
- ⚠ **Popup 生命周期（2026-10-25，不是 Qt 屏 bug）**：`ContextMenu`/`StereoPicker`
  都是默认的 **`Popup.Item`**，内容项被 reparent 到窗口 overlay，不是独立窗口；
  打开另一个 popup **不会**自动关前一个，`uiLayer.visible=false` 也**不会**隐藏
  overlay 里的 popup。所以打开选择器前必须显式关菜单；`stereo.active=true` 时
  主 QML 关闭主窗口所有 popup（context/playlist/picker 等），否则它们会跟着
  主窗口一起移到眼镜屏。Qt 文档/源码（`qquickpopup.cpp` 的
  `adjustPopupItemParentAndWindow`、`qquickpopupwindow.cpp`）与社区报告
  （QTBUG-67684、QTBUG-35261）都是这个语义，不是 QScreen/合成器放错屏。
- **3D 选择器支持键盘**（2026-11-03 用户要求）：`↑/↓` 选屏（循环）、`Enter` 开始、
  `Esc` 取消。实现 = `contentItem` 里一个 `focus: true` 的 Item + `Keys.onPressed`
  （弹窗打开时键位表整体让位，所以弹窗自己接键——与右键菜单同一套）。
- **瞬态 OSD 必须按眼各一份、各自画在自己那一半**（2026-11-03 用户报"比例 OSD
  没有左右眼分别显示"）：`StereoVolume.qml` / `StereoProgress.qml` 的写法是
  delegate 宽 = 窗口一半、面板在本半居中、`±12px` 交叉视差。`StereoMessage.qml`
  原先写成"两份都在窗口中心、只偏 ±12px"——面板横跨中缝，每只眼只看到半个面板。
  新增这类 OSD 直接抄 `StereoVolume` 的 Repeater 结构。
- **Context menu 仅 UI 窗口可用**（2026-10-25 用户要求）：`MouseArea` 与
  `ContextMenu.enabled = controlMode || !stereo.active` —— 2D 用 main 窗口，
  3D 用 control 窗口（桌面主 UI）；presentation 窗口禁用右键/菜单。
- **Context menu 及时关闭**：选 3D 片源时 `onStereoSelected` 先
  `contextMenu.close()` 再 `Qt.callLater` 开选择器；`stereo.active` 变 true、
  `uiLayer.visible=false`（自动隐藏/进 3D）、`window.active=false`、
  `window.visible=false` 都显式 `contextMenu.close()` + `stereoPicker.close()`；
  打开其他 popup 仍走 `uiLayer.closeOtherPopups()`。
- 3D active 期间 `Escape` Shortcut 禁用（主窗口被合成器聚焦时 Esc 退全屏会切回
  焦点屏）；退出用桌面 3D → Off。
- **主 UI 始终在桌面**：KWin 把新窗口放到当前活动输出——用户鼠标在眼镜屏时
  主 UI/右键菜单会开到眼镜上。`main.cpp` 在 `view.show()` 后把主窗口移到
  `QGuiApplication::primaryScreen()`；`StereoController` 选 control 屏时若
  主 UI 原来就在目标（眼镜）屏，改用 primary/其他非目标屏。control 窗口用
  `show() → setScreen(controlScreen) → setGeometry()`（Wayland 初始放置看
  active output，show 前 setScreen 不生效）。`main.cpp` 另建一个
  `QQuickView controlView`，加载同一份
  `main.qml` 但 `controlMode=true` → `Video` Loader 不创建，只有 UI。2D 时它隐藏、
  主窗口（Video+UI）在桌面；3D 时主窗口去眼镜屏做 presentation，controlView 在主窗口
  原来的屏幕/几何上显示，主 UI 不消失。3D 快捷键只在 control 窗口启用（两个窗口都载入
  main.qml，避免 `Qt.ApplicationShortcut` 重复触发）。
- **⚠ 主窗口全屏时投不到眼镜屏（2026-10-26 用户报，已修）**：KWin 把**全屏窗口
  钉在它所在的输出上** —— 对全屏窗口调 `setScreen()` 被忽略，`showFullScreen()`
  又是 no-op（本来就是全屏），于是窗口留在原屏；`get-stereo` 会显示
  `out=3840x2160`（原屏）而不是眼镜的 3840×1080。**修法**：换屏前先 `hide()`
  （`showNormal()` 不够），再 `setFlags` → `setScreen` → `showFullScreen`；
  `stop()` 恢复正常屏幕时同理（否则退出 3D 后画面留在眼镜屏）。两处都要，
  只修 start 会出现"进得去、出不来"。实测（DP-3 3840×2160 全屏 ↔ DP-1 眼镜
  3840×1080）：`全屏 3840×2160 → 3D 3839×1080 → 退出 3840×2160`；窗口态
  `2560×1440 → 3839×1080 → 2560×1440`，可重复进出。
  ⚠ 日志只记屏幕名（`stereo: presentation window -> DP-1 (was fullscreen)`）：
  窗口 `geometry()` 在 `showFullScreen()` 之后还没稳定，记出来是旧值，会误判。
- **presentation** = 主窗口（Video/VO）：`setScreen(眼镜屏)` + `showFullScreen`，加
  `FramelessWindowHint | WindowStaysOnTopHint | WindowDoesNotAcceptFocus`，光标 Blank；
  主窗口 uiLayer 在 3D 时隐藏；3D 快捷键帮助面板是 presentation 内的 `StereoHotkeyHelp.qml` 覆盖层
  （Loader，z=100），不是独立窗口。`H` 只切覆盖层；`J/K/L` 改布局/眼序/全半。
  实测 KWin 下满屏置顶覆盖了任务栏/面板，无其他可见内容。停止时恢复主窗口 flags/
  光标/屏幕/几何，隐藏 controlView。
- **屏拆分在 VO/合成阶段**：`vf_*`（VSR/VFG/TrueHDR）链路不动，滤镜仍处理完整
  源帧；`CompositePipeline` 用 push constants 把输出窗口左右半映射到左右眼。
  实测 VSR 仍 active（scale 随 presentation 窗口自动变 1.5），VFG 的
  passthrough 是既有 `max-fps` 判定，不是 3D 改动。
- **映射语义**（用户 2026-10-25 定）：SBS=左右，TAB=上下；`L` 按 split 轴切
  **全/半**，全/半是**源眼输出宽高**的区别，不是 box：
  - **全**：源眼像素尺寸原样（SBS = srcW/2 × srcH；TAB = srcW × srcH/2），
    **不拉伸**；
  - **半**：源眼沿 split 轴拉成**源整帧像素尺寸**（srcW × srcH）：SBS 横向 2×、
    TAB 纵向 2×；
  - **最后统一按眼窗口 contain 等比缩放**：`scale = min(eyeW/imgW, eyeH/imgH)`，
    可放大/缩小、不拉伸，居中，余量留黑边。
  - 例 1920×1080 SBS：全 960×1080 → 960×1080，半 1920×1080 → 1920×1080；
    例 960×720 SBS：全 480×720 → **720×1080**，半 960×720 → **1440×1080**
    （眼视口 1920×1080）。
  目标屏按实际尺寸；输出 framebuffer 恒 SBS，因此**眼视口 aspect = outAspect/2**
  （曾误用 outAspect 导致画面窄一半，已修）。`StereoCompositeParams` 带
  `srcW/srcH/outW/outH`，全/半按源像素算（不是按眼视口缩放）。源帧在 rtImage 里是 mpv letterbox 后的
  内容，先算 contentRect 再取样。无红绿/anaglyph。
- **分屏必须整数化（2026-10-26，用户报"左右眼偏差"）**：Wayland 分数缩放下
  framebuffer 宽会是**奇数**（VITURE：逻辑 2844×800、scale 1.35 → 物理 3840×1080，
  但 `win->width()*dpr` = **3839**）。按 `uv.x < 0.5` 分屏时 eyeW = 1919.5：
  - 两眼采样网格差**半个像素** → 整幅画面恒定水平视差（等于给所有内容加了一个
    会聚偏移）；实测两眼的差异在±1 像素平移测试里最小值落在 0 与 1 之间；
  - 修法两层：① 渲染目标/合成视口宽度**向上取偶**
    （`Video::compositeWidth()` 3839 → 3840，多出的 1 列落在窗口外被裁掉），
    于是 `splitX = outW/2 = 1920`、眼 1920×1080、`scale = 1.0` → **1:1 像素、
    无重采样、无黑边**；② `composite.frag` 分屏按**整数像素**判（
    `px = uv.x*fbW; eye = px < splitX`，两眼都用 `splitX` 作眼宽、超界夹取边缘），
    不再有 `outW/2.0` 这种小数参与几何。
  - 验收（自造片：左右两半**逐位相同**的静态 SBS，`grab-window` 后逐像素比）：
    修前/修后 = 眼内 mean|Δ| 0.39 → **0.0003**、p99 14 → **0**（残余只剩画面
    最外侧 1–2 列 = mpv 对源帧边框的 clamp）；DP-3（偶数 3840 宽）对照组
    同样是 p99 = 0。满屏判据也从每眼 1919×1079（底部 1 行黑）变成 1919/1920×**1080**。
- **⚠ 暂停时切 3D 会只剩半屏（2026-10-26 修，用户"3840×1080 不能满屏"的真凶之一）**：
  rt 重建走"尺寸连续 `RT_STABLE_FRAMES`(10) 帧未变才重建"的节流，靠 updatePaintNode
  被反复调用推进；**暂停时没有新帧 → updatePaintNode 不再被调 → 计数器停在 1**，
  rt 永远停在旧尺寸（如 2560×1440）。此时 mpv 仍把 3840×1080 塞进 16:9 的旧 rt
  （画面只占中间 50% 高），而 composite 已按新窗口取样 → 看起来就是"不能满屏"。
  修法：① 尺寸未追平时在 updatePaintNode 末尾自我驱动 `update()`（到阈值即停，
  不会无界循环）；② 重建成功后 `renderRequested_ = true` **强制本帧重画**——新建的
  rt 是空图，暂停时 mpv 不会自己再画一次（只修①会得到"rt 对了但画面全黑"）。
  实测：暂停 + seek 后切 3D，日志出现 `render target 3840x1080` 且画面满屏。
- **3D 映射参数有 INFO 日志**：`stereo map: out=… splitX=… src=… layout=… half=…
  swap=… -> eye=… content=…`（参数变化时一行，`Video::stereoParams`）。
  用户报"不满屏/两眼错位"时先看这行：`eye` 是每眼视口、`content` 是实际贴图尺寸
  （= 眼视口 = 满屏；比眼视口小 = 有黑边，差值就是黑边）。
- OSD：默认显示；`Tab` 显隐；`J` 布局、`K` 交换眼、`L` 全/半；标题/键名 Bold、
  正文 DemiBold；左右面板 ±12 logical px 交叉视差（OSD 浮在画面前，独立于视频眼序）。
- **画质档位快捷键（2026-11-28 用户定）**：`Ctrl+1..4` = VSR off/×2/×3/×4、
  `Ctrl+0` = VSR auto；`Ctrl+Shift+1..4` = FRUC off/×2/×3/×4、`Ctrl+Shift+0` =
  插帧输出上限循环（48→60→120→48，只改 cap 不动倍率）；`Ctrl+H` = SDR→HDR10 开关。
  反馈走 QML `Toast`（底部小面板 1.5 s，2D 一份 / 3D 每眼一份），文案不翻译。
  ⚠ `Ctrl+0` 原来是字幕延迟归零 → 已挪到 **`Ctrl+Alt+Z`**（音频归零仍 `Ctrl+Alt+0`），
  `tests/hotkeys/check_keys.py` 的护栏同步改了。⚠ AZERTY/德语布局数字需要 Shift，
  这组键在那类布局上会和 `Ctrl+Shift+数字` 撞车（本机 QWERTY 无此问题）。
- **右键菜单的窗口适配（2026-11-28）**：主菜单**高于窗口时滚动**（▲/▼ 小三角 +
  Flickable，与二级面板的分组滚动同一套外观；键盘移动当前行会 `ensureMainRowVisible()`
  滚过去），不再被窗口裁掉；可视高上限 = 窗口高 − 8。`showAt()` 的纵向钳位在
  `height` 还没算出来（首次打开）时用**行模型估算高度** `estimatedPanelH()`，并在
  `onHeightChanged`/`callLater` 里再钳一次——否则 `height=0` 时钳位等于没做，菜单会
  按鼠标位置摆出去（历史现象：首次打开被裁、后续正常）。
  诊断：`get-menu-state player` 的 `pos=/size=/layer=/h=/estH=`（`h` 实际高、`estH` 估算高）。
- **右键菜单"3D 块"可关**：`Preferences → Interface → Show 3D menu`（持久化键
  `show3dMenu`，默认开）。关掉时 sep/header/三条入口整块隐藏（`visibleWhen` +
  `sepShown` 收敛相邻分隔线），只影响一级菜单，3D 状态/按键不受影响。
- **`Toast` 与 `StereoMessage` 的 `active` 语义**：`active` = 这一份是否值班
  （2D 主那份 / 3D 每眼那份），`perEye` = 左右两半各画一份。两者必须分开：
  早先共用 `active` → **2D 会画成左右两个半宽面板**（2026-11-28 加 Toast 时发现并修）。
- **测试钩子**：`get-vm <property>` 读 view model 的 Q_PROPERTY（`get_property` 只到
  mpv 属性树）；键位验收用 `key <seq>` + `key-log`（含 `scope=2d|3d`）。
- **弹窗导航也走同一张键位表**：右键菜单与 3D 选择器（`StereoPicker.qml`）都是
  `Keys.onPressed → keys.menuAction(key, mods) → menu-up/down/enter`，QML 里不再写
  `Qt.Key_*`（2026-11-28 统一；`check_keys.py` 有护栏）。**Esc 两边都不用自己处理**：
  `Popup.closePolicy` 默认带 `CloseOnEscape`，Qt 自己关（`StereoPicker` 原来那段
  `Qt.Key_Escape → close()` 是多余的，已删）。

- **3D 快捷键帮助面板（HotKeys，2026-10-25/26）**：**两列、一键一行、无分组名**。
  左列 3D：H / J / K / L；右列播放器：Space / ← / → / Shift+← / Shift+→ /
  ↑ / ↓ / Ctrl+← / Ctrl+→（方向键、Shift+方向键、音量上下、上/下一个都各占一行）。
  `HotkeyRow` 的键名列**统一 100px**，状态/说明从同一 x 起（所有行左对齐）；
  3D 状态**不用按钮**，纯文本 + 颜色区分（选中 `#ffcc00`，未选 `#e0e0e0`），
  避免按钮宽度破坏对齐；切换后该行淡黄闪 500ms。OSD 全部文字只用
  **一个字号 = 18**（标题/键名/状态/说明同字号；标题也不加粗/不放大），
  不再有 20/24/32 等多套；行高 32。
  左列 `H: Toggle HotKeys Help`、`J: 左右并排 / 上下并列`、`K: Normal Eyes / Swapped Eyes`、
  `L: Full / Half`；右列 `←`/`→`（±5s）、`Shift+←`/`Shift+→`（±10s）、
  `↑`/`↓`（音量 ±）、`Ctrl+←: Previous`、`Ctrl+→: Next`（中文“上一个/下一个”）。
  OSD panel 宽高按内容（`contentWidth` 在 Repeater delegate 内，不能放 root），
  左下/右眼两份 + 交叉视差不变。
- **面板缩放基准 = 窗口高度（720p 设计基准，2026-12-15 用户定）**：3D 眼镜是**每眼全高**、
  整窗常为 32:9，不能按普通 16:9 显示器的半屏宽度来排版。`StereoHotkeyHelp.qml` 用
  `heightScale = root.height / 720`（QML 逻辑高度；QML 自动乘 DPR，因此物理面板尺寸
  正比于物理窗口高度：1080p-tall 输出 = 720p 设计的 1.5× = 1080/720）。**不做宽度钳制**
  （用户 2026-12-15 定：实际眼镜每眼宽度比测试用 16:9 显示器大得多，显示器只用来验证功能；
  早期试过的 `fitScale` 已删）。
  ⚠ **不要为此改两列布局、键列宽或选项间距**（用户明确反对；面板本来按 720p 两列设计）。
  其它 3D OSD 面板（StereoMessage/StereoProgress/StereoVolume/Toast）的 **3D 实例** 套用同一规则
  （2026-12-15）：口径集中在 `Theme.osdScale(windowHeight)`（`Theme.osdDesignHeight = 720`），
  每个 per-eye delegate 用 `Item { anchors.fill: parent; scale: Theme.osdScale(root.height);
  transformOrigin: Item.Bottom }` 包住整块面板（面板/文字/底边距/±12 视差一起缩放）；
  这些小面板（300×56 等）也不做宽度钳制。help 面板的视差也乘 `heightScale` 保持一致。
  ⚠ **只对 3D 生效（2026-12-21 用户纠正）**：StereoMessage/Toast/StereoVolume 同时用于普通
  2D 播放，2D 实例不能乘高度缩放（保持 scale=1，沿用 Qt 的 DPI 缩放）。`StereoVolume` 拆成
  `volumeOsd2d` / `volumeOsd3d` 两个实例；StereoMessage/Toast 按 `perEye` 条件决定是否缩放；
  不要为了少一个实例把 2D 和 3D 合并回同一个实例。
- ⚠ **3D 快捷键帮助面板的 i18n 输入**：`StereoHotkeyHelp.qml` 不在 client 根目录的 `ui/*.qml`
  glob 里，`scripts/update-translations.sh` 已显式加入；否则 OSD 全部回退
  英文（2026-10-25 修）。当前 zh_CN OSD：热键/左右并排/上下/正常眼序/
  交换眼序/全/半/播放器/播放暂停/快退快进/音量。
- ⚠ **3D 热键统一装在 `QGuiApplication` 上**（2026-10-25）：装在两个
  `QQuickView` 上时，3D 焦点可能在 presentation/control 任一窗口，事件到不了
  过滤器。`StereoKeyFilter` 现在 `qApp->installEventFilter()`，按
  `event->key()` 拦截：H/J/K/L（切换）+ Space（播放暂停）+ ←/→（±5s）+
  Shift+←/→（±10s）+ ↑/↓（音量）+ Ctrl+←/→（上一个/下一个）。大小写无关、
  允许 Shift；Alt/Meta 不拦；Ctrl 只处理 Ctrl+←/→，其它 Ctrl 组合放行。
  切换类忽略 auto-repeat，方向/音量允许连发。
  QML 里 3D 的 J/K/L 已删除，Space/方向/音量在 3D 时禁用
  （`&& !stereo.active`），只留 2D 路径；C++ 负责 3D，避免重复触发。
  **OSD 帮助键已从 Tab 改为 H**（用户 2026-10-26 定）：所有 Tab/Backtab 相关代码
  已全部回退/删除（app filter、QShortcut、QML Shortcut、QQuickView::event 特判、
  send-key RPC），`WindowDoesNotAcceptFocus` 与 presentation 的 flags 恢复原样。
  H 是普通键，走 `StereoKeyFilter` + `QShortcut` + QML `Shortcut` 三条普通路径。
  注意：2D 主窗口的 QML `Shortcut` 本来就能触发 Tab（有焦点的主窗口），
  3D 失效是当时该 Shortcut 被 `!stereo.active` 禁用后，C++ 路径又受窗口焦点影响，
  不是“Tab 不能由 QML 处理”。
- **上一个/下一个 = 全局 Ctrl+← / Ctrl+→**：2D 走 QML `Shortcut`
  （`enabled && !stereo.active`），3D 走 C++ 过滤器；`Ctrl+L` 是 URL 输入，
  与 Ctrl+方向键不冲突，项目内无重复绑定。
- **3D 进行中提示（2026-10-26）**：桌面 control 窗口正中显示 **MDI `glasses`
  U+F02AA** 大图标（`pixelSize: 96`）+ `qsTr("请戴上眼镜观看")`（18px，`#e0e0e0`），
  显示条件 `controlMode && stereo.active`。视频在眼镜屏上，桌面这块本来就是空的
  （controlMode 不创建 Video）。⚠ 图标码点必须写**字面字符**：`\uF02AA` 会被
  QML 解析成 `\uF02A` + "A"（本项目踩过两次；我第一次查 cheatsheet 也把 U+F02A8
  = glass-tulip 当成了 glasses，截图里是个高脚杯才发现——正确是 U+F02AA）。
- **3D 下 Tab 切管线状态 OSD（2026-10-26 用户要求）**：`StereoKeyFilter` 在 3D 时
  吃掉 `Key_Tab`/`Key_Backtab` → `viewModel.toggleOsd()`，2D 仍走 QML `Shortcut`。
  ⚠ **3D 下 mpv 的 OSD 必须关掉**：osd-msg1 是画进视频帧的，合成器按左/右半幅切开
  → 每行只剩半个字，完全不可读。所以 `osdPoll()` 里 3D 时强制 `osd-level=0`，文本
  另存 `osdText`（互斥量保护，事件线程 emit `osdTextChanged`），由 presentation
  窗口的 QML 覆盖层 `pipelineOsd` 画：左右眼各一份、**零视差**（落在屏幕平面）、
  左上角 24px、`font.family: "monospace"`（osdTextString 按显示宽度补空格对齐，
  等宽才不歪）、带 `Text.Outline` 保证在亮画面上可读。`osdVisible` 是单一状态，
  两种渲染器共用（新增 `Q_PROPERTY(bool osdVisible)` + `Q_PROPERTY(QString osdText)`）。
  测试钩子 `toggle-osd`（不注入按键）。
- **3D 二级面板分组（2026-10-26）**：`submenu` 支持 `{header: "…"}` 分组标题与
  `{group: 1, value: …}` 分组 id；点击时 `root[it.subSig](value, group)`，
  勾选态用 `it.current(group)` 按组求值（`signal stereoSelected(int value, int group)`）。
  3D 面板现在是两组：**输出设备**（`XR 眼镜`，值为 `stereo.outputType`，默认 0）
  + **显示方式**（不使用/3D片源/2D转3D，值为 `stereo.mode`）。`outputType` 目前
  不影响渲染路径，是前向占位（将来接 3D 电视需 SBS-half 拉伸几何、VR 头显需 OpenXR）。
  ⚠ **分组分隔线只在两组之间**（用户 2026-10-26 定）：第一个 header 上方不画线
  （`visible: isHeader && index > 0`），否则面板顶部会多一条贴边线。
  ⚠ **面板仍保持在主菜单的竖直范围内**：面板现在是独立 popup（不会被裁），
  `subY` 依旧按 `mainPanelH - subPanelH` 做底部钳制并整体上移——这是**排版选择**
  （与旧版逐像素一致），不是裁切约束；`subPanelH` 按实际行高累加（header 行矮 4px）。
- **进度提示（2026-10-26）**：`ui/StereoProgress.qml`，与音量提示同一套机制
  （底部居中面板 300×56、1.5s 自动隐藏、3D 左右眼各一份 ±12 logical px 视差、
  `#cc111111` 面板 + `#44ffffff` 轨道 + `#e0e0e0` 填充），显示"当前 / 总时长"+进度条。
  **只在 3D 显示**（2D 桌面 UI 本身有进度条）；触发源 = `viewModel.seekNudged()`
  —— 只有 `seekRelative()`（快捷键/方向键）发，拖进度条走 `seekAbsolute()` 不发。
- **音量/进度提示的触发源必须区分 UI 与快捷键（2026-10-26 用户要求）**：
  `PlayerViewModel::nudgeVolume(delta)` 供快捷键用（↑/↓ 的 QML Shortcut 与 C++
  `StereoKeyFilter` 都走它），它发 `volumeNudged()`；滑杆走 `setVolume()` 不发。
  `StereoVolume` 只听 `volumeNudged` → 2D 下**拖滑杆不弹**、按 ↑/↓ 弹（用户批准）。
  实测（像素差，基准=静置帧）：2D 快捷键音量 8136 px / 2D 快捷键快进 0 px /
  2D 滑杆改音量 0 px；3D 快捷键快进 32270 px、音量 31078 px，1.8s 后均归 0；
  两眼面板中心 +16 / −15 物理像素（= 12 logical × dpr 1.35）。
  测试钩子：`nudge-volume <±delta>`（模拟快捷键，与 `set_property volume` 区分）。
- **音量提示（2026-10-26）**：独立的 `ui/StereoVolume.qml`，**不是** 3D 快捷键
  帮助面板内容，与 `helpVisible` 完全无关。2D 一份；3D 左右眼各一份（±12 视差）。
  音量变化时显示 1.5s，系统 OSD 风格（扬声器图标 + `#44ffffff`/`#e0e0e0` 横条 +
  百分比）；2D/3D 都显示，`controlMode` 不显示。绑定 `viewModel.volumeChanged`。
- **3D 映射变化必须重绘当前帧**：`StereoController::stateChanged` 连到
  `Video::update()`；否则暂停时切 L（全/半）只改帮助面板状态，画面要等下一帧。
- **窗口关闭语义**：`StereoView`（presentation/3D 窗口）在 3D 时收到 close
  → `ignore()` + `stereo.stop()`，3D 菜单随 `mode_=0` 回退“不使用”，不退出；
  2D 时正常关闭 → 退出。`ControlView`（桌面主窗口）关闭 → `quit()`。
- **文案**：“左右并排”不变；“上下”统一为“上下并列”（zh_CN OSD 译文）。
- 不做“切回 2D 自动结束 3D”（目标不一定是 1080×2，无法可靠判断）；只有目标屏被
  拔掉时 stop。`Esc` 不参与 3D。
- 测试钩子（RPC）：`stereo-start <1> <screen-index>`、`stereo-stop`、
  `stereo-help <0|1>`、`stereo-cycle layout|swap|half`、`stereo-picker <1>`、
  `grab-window <png>`。
- 待做：i18n、2D→3D、多轨/其他 3D 格式、control UI 视频区域（当前黑底，视频只在
  presentation）。

### 进度条缩略图（PreviewThumbnailer，2026-11-15）

**网络源的停留门控（用户 2026-11-30 定）**：网络源**第一次悬停不立刻拉流**——停住
500 ms（`kNetworkPreviewDwellMs`）才让子进程开第二路连接，扫过进度条直接取消。
理由：每次悬停都会在远端多开一路连接、拉几 MB（实测 3 次悬停 ≈ 9.1 MB），扫一下就建连
既浪费也像异常并发；用户否掉了"缩短闲置关闭"（频繁建连更像爬虫）。预览复用主实例已解析
的 `stream-open-filename`，**不会**再跑一次 yt-dlp/取流 API。本地文件与光盘不走这条。

**运行位置（用户 2026-11-30 定）**：**所有源**的预览实例都跑在**子进程**里
（`vsr-player --preview-worker <sock>`，`PreviewWorker` 走 unix socket 收发 BGRA 帧），
主进程不再建预览 mpv——预览侧崩了带不走播放器；DVD 开盘另需这层隔离（libdvdread
进程级后端）。源的选择仍在 `PlayerViewModel::updatePreviewSource()`：文件路径 /
`stream-open-filename`（网络）/ `bd://mpls/<N>` / `dvd://<current-edition>`。
协议、生命期与实测见 `docs/seekbar-thumbnail-research.md` §11.8。

**形态**（用户 2026-11-15 拍板，当天第二版调整）：鼠标悬停进度条 → 上方浮出**单帧**缩略图 +
`时间 · 章节名`，跟指针水平移动、窗口边缘夹取；没有缩略图（网络流/纯音频/首帧未到）
时退化成只显示时间的**小气泡**。**不做**拖动时整条缩略图带、不做后台 storyboard
预生成。

**位置**：贴进度条上沿、跟随指针水平居中，左右/上方都按**当前面板尺寸**夹取
（面板高度随画面宽高比变）。⚠ 不要写死"最小 y"常量——面板本来就画在组件外（组件贴
窗口底部），写死常量会把它压回底栏/屏幕外（2026-11-30 踩过：`Math.max(4, …)`）。

**面板版式**（用户 2026-11-15 两次要求）：缩略图**无边框、无圆角、铺满整个组件**
（`Image.fillMode: PreserveAspectCrop` + `clip`，不留内边距、不露 letterbox）；
文字**全部 overlay 在图片上**、不额外占高度，且**两行分居上下**：
- **时间**（始终有）：纯黑底（`#000000`）文字块，**横向居中、贴图片底边**，宽度按文字
  自然宽度取（上限 = 图片宽），超宽 `elide: ElideRight`；
- **章节名**（有章节才显示，否则整条不出现、不留空条）：**半透明黑底**
  （`#4d000000`，30% 不透明；用户 2026-11-30 两次要求更透明）、**占满图片宽度**、**贴图片顶部、左对齐**
  （`text-align: left` + 左右各 6 px 内边距），超宽同样右侧省略。
  ⚠ 用户明确要求章节名**不要**和时间挤在同一行（2026-11-15）。
只有"取不到图"的退化气泡还保留原来的小圆角深色底（那是另一个形态，不是缩略图面板）。

**尺寸口径（用户 2026-11-15 定，2026-11-30 改为按「短边」）**：**组件几何按 Qt 逻辑像素，
图片按逻辑尺寸 × DPR 渲染**；**短边固定、长边随画面宽高比**（横屏看高、竖屏看宽）。
- 面板/组件逻辑**短边** = **固定 108**（`PlayerViewModel::kThumbLogicalShortEdge`，头文件
  里是唯一事实源；QML 读 `previewThumbLogicalShortEdge`）：横屏 `高=108、宽=108×比例`，
  竖屏 `宽=108、高=108/比例`。108 = 原固定宽 192 的 16:9 高度。
  **长边上限 = 258 逻辑 px**（`kThumbLogicalMaxLongEdge` = 108×2.39，用户 2026-11-30 定；
  dpr2 时 516）：宽高比超过 2.39 的画面**整体缩小、保持比例**（4:1 → 258×64 逻辑），
  不会被拉成一条。
  演进：先固定宽 192（4:3/竖屏偏大、宽银幕偏小）→ 改固定高 108（竖屏只剩 61 宽，
  太小）→ **固定短边 108**（用户 2026-11-30 拍板；16:9 与 9:16 面积相同）。
- 预览实例的**渲染短边** = `108 × DPR`（16:9 等效渲染宽 `192 × DPR` 的 9/16；
  `noteDevicePixelRatio` 里 QML 在 `Component.onCompleted` /
  `Screen.onDevicePixelRatioChanged` 上报所在窗口的 `Screen.devicePixelRatio`）→
  dpr=2 时短边 216 px（16:9 = 384×216、9:16 = 216×384）。⚠ 只给 108 px 纹理的话，
  dpr=2 的屏上 Image 会被放大 2 倍显示，缩略图（尤其画面里的字幕/台标）发糊。
- 只由**显示底栏的那个窗口**上报 DPR（`ownsUiChrome = controlMode || !stereo.active`）：
  2D 是播放窗口、3D 是桌面 control 窗口；presentation 窗口没有进度条，别让它
  把自己那块屏的 dpr 覆盖进来。

演进（别再往回改）：① 固定 320；② "窗口逻辑宽 × 0.15，夹 200–480"（用户要求
"按窗口比例、带最小/最大"）；③ 缩到 2/3（0.10 / 133–320）；④ **取消窗口比例**，
固定 **192**（用户 2026-11-15 当天连调两次：先"取消按窗口尺寸的缩略图大小设置…
先试下 240"，接着说"改 192 看看"）。
取消的**理由**：按比例就意味着窗口缩放要重算宽度 → 预览实例清缓存重渲；固定值
也让面板尺寸可预期、测试口径唯一。
⚠ 因此**没有**"QML 上报窗口宽 → C++ 重算"这条链路（`noteWindowWidth` 已删），
面板宽度不随窗口尺寸变化；DPR 变化（换屏/系统缩放）会重算渲染宽并清缓存重渲。
RPC `set-preview-width` 仍按**16:9 等效渲染宽**覆盖（测试/脚本用，不落盘、跳过 DPR
换算、clamp 160–640）；`get-preview-state` 同时给 `width`(渲染)/`logicalWidth`/
`dpr`；旧设置键 `previewThumbWidth` 已弃用。

**开关**：右键菜单新增 **「界面」** 组（`ContextMenu.qml` 的 `interfaceMenu()`），
二级项是可 toggle 的界面元素：**缩略图**（`previewThumbnails`）与**隐藏无效菜单项**
（`menuHideInvalid`，见"右键菜单分组"一节），勾选态 = 开。toggle 型行的
约定：行带 `toggle`（布尔）+ `subSig`/`value`（元素 id），点一下**翻转且菜单保持
打开**（`activateSubRow` 对 `toggle` 行提前 return），勾选态由
`isCurrentSubRow()` 的 `row.toggle` 分支给出。关闭时 `PlayerViewModel` 直接
**卸载预览实例**（不白耗解码），悬停只剩时间气泡；开关持久化到
`previewThumbnails`（默认 on）。RPC/测试：`set-preview-thumbnails <0|1>`、
`get-preview-state` 里的 `thumbs` 字段。

**引擎 = 进程内第二个 libmpv 实例 + `MPV_RENDER_API_TYPE_SW`**（即"内置解码器实时解"；
不是子进程、不走 ffmpeg、不建 GPU 上下文）。代码：`src/client/PreviewThumbnailer.*`。
取帧尺寸由 `SW_SIZE` 决定（mpv 用 sws 缩放），宽高比取 `video-out-params` 的 `dw/dh`。

**请求策略**：时间落 2 s 桶 → 先 `absolute+keyframes`（10–60 ms 出图，偏差 ≤1 个 GOP，
关键帧间隔中位 1.5 s）→ 静止 80 ms 后 `absolute+exact` 精修替换（1080p 25–85 ms，
4K HEVC 0.3–0.9 s）。同桶命中缓存直接出图（`latency=0`，不重传纹理）。缓存 64 项 LRU。

**三个踩过的坑（改这块前先读）**：

1. **SW 渲染器不旋转 → 崩溃**。`vo_libmpv` 的 caps 带 `VO_CAP_ROTATE90`，mpv 因此
   不插软件旋转滤镜，却按"VO 已旋转"算 rect；SW 后端拿到未旋转的帧 →
   `mp_image_crop` 断言 `x1 <= img->w && y1 <= img->h` 失败（菜单旋转 90° 后取预览必崩）。
   修法在 **`src/mpv/video/out/vo_libmpv.c`**：`renderer->fns == &render_backend_sw`
   时把 `img_params.rotate` 清零，旋转由 `PreviewThumbnailer` 渲完后对 QImage 做
   （`QTransform::rotate`，320×180 级别 <1 ms）。**主播放器（Vulkan）行为不变。**
   改完记得 `cp src/mpv/video/out/vo_libmpv.c build/mpv/video/out/` 再
   `ninja -C build/mpv/_build`（`scripts/build_mpv.sh` 全量重建时自动带上）。
2. **同一时间点的 seek 不出帧**：mpv 认为"已经在目标上"就不重新解码。命中时
   exact 阶段直接视为精确；keyframe 阶段（链/宽度变了要重渲）把目标 +250 ms
   强制一次真 seek；另有 2 s 看门狗兜底（两次失败放弃）。
3. **half（每眼被压扁）必须 `setsar=1`**：crop 会把像素宽高比设为 1:2 以保持显示比，
   漏掉 `setsar=1` 时 mpv 的 `dw/dh` 再乘一次（640×360 → 640×720，缩略图变竖条）。

**边界**：纯音频（无视频轨）不启用；**直播流不再预先排除**（用户 2026-11-30 定：
直播判据不可靠，一律"能不能拿到图"说话——预览实例 seek 成功就出图，失败就只剩
时间气泡）。**光盘必须排除在"线性流"之外**：
mpv 0.42 的 `demux_disc.c` 自己写着 `partially_seekable = !is_cdda`（定位归盘 VM 管），
所以每张盘都报 `partially-seekable=yes`；若照 `isLiveSource()` 归类，一张盘会被当成直播
——盘的 watch_later 被删（永远不续播）、开播的 `--pause=yes` 被撤销、缩略图被判据
`!isLiveSource()` 永久关掉（2026-11-29 实测：每张盘 FILE_LOADED 后必打
`live/linear source (not seekable)`，缩略图在第一次 playlist 变化时被收回）。
⚠ **2026-11-30 更正**：`file-format == "disc"` 那条补丁已删——判据本身改成
**只认 `seekable == false`**（`partially-seekable` 不是"直播"信号：它的语义是
"能 seek，但只在本段/本 title 内"，正是续播与缩略图需要的；mpv 对每张盘都报
`partially-seekable=yes`，`--force-seekable` 也走这条）。真正的直播流通常仍报
`seekable=yes`，靠 `"Cannot seek"` → `noteLiveSeekFailure()` → `markLiveSource()`
那条路径识别；`markLiveSource()` 里保留 `isDiscPath()` 兜底（盘菜单/盘 VM 拒绝
seek 也会打 "Cannot seek"）。

⚠ **预览不再看直播判据（2026-11-30 用户定）**：以前试过的两条直播判据都不成立——
`duration > 0` 会误伤 `duration` 未知的 HLS 点播；"时长在增长"会在点播解析阶段误触发
（实测把 bilibili 点播误判成直播、缩略图全没了）。而且 bilibili **直播**反而报
`seekable=yes`（实测 `seekable=yes / partially-seekable=no`，`duration` 还按墙钟增长），
所以`isLiveSource()` 对"预览能不能取到图"根本没有判别力。现在**取消这道预判**：
能不能出图只看取帧结果（seek 失败由预览实例的看门狗放弃，面板退回时间气泡）。
`isLiveSource()` 仍保留给**续播/seek 门控**用，别混在一起。其余说明：；**网络点播（HTTP/HLS VOD，可 seek）允许**（用户 2026-11-15 报"网络流无法生成
缩略图"是这里的过度拦截）——预览实例会自己再拉一次流，代价是带宽/首帧时延；
**yt-dlp 源（YouTube 等，"网络流"菜单那类）**：主实例的 `stream-open-filename` 是
`edl://`（内含签名直链），复制给预览实例未必能开，所以让**预览实例自己跑一次
yt-dlp**（`ytdl=yes` + `ytdl-format=worst`，最小画质）。⚠ `ytdl` 不是运行期选项，
只能在创建前设 → 在"直链/yt-dlp 源"之间切换时销毁重建实例（`instanceYtdl_`）。
实测 YouTube：预览实例解析 + 首帧约 10–25 s（第二次 yt-dlp，后台进行，不影响播放），
之后每次 seek 2–500 ms（网络相关）；本地/HTTP 直链不受影响（仍 10–85 ms）；
`bd://`（本地 ISO）允许；3D 下缩略图按当前 `layout`/`half` **裁单眼**（默认左/上眼），
预览面板只在**桌面 control 窗口**（presentation 里没有进度条）；内容 HDR 自动插
`zscale/tonemap` 转 SDR。

**网络源的正确接法（2026-11-15 修正，实测通过）**：

- ❌ 旧做法（已废弃）：让预览实例自己跑一次 `yt-dlp`（`ytdl=yes` + `ytdl-format=worst`）。
  实测 bilibili 直接报 `Requested format is not available` → `Failed to recognize file
  format`，网络流缩略图**从来没出过图**；而且预览实例不读 mpv.conf、也拿不到 CLI 透传的
  `ytdl-raw-options`（ff2mpv 的 cookie 就是这么传的），YouTube 那条同样没救。
- ✅ 现做法：把主实例已经解析好的 **`stream-open-filename`** 原样交给预览实例
  （`ytdl=no`）。mpv 的 ytdl_hook 把它做成**自包含 `edl://`**（内含各档直链 + 请求头；
  bilibili 实测 13–68 KB，YouTube 同型），所以预览实例**不跑第二次 yt-dlp**、不需要
  cookie、也不受 `ytdl-format` 影响。实测 bilibili：`ready=true`、首帧 119 ms、
  之后 67 ms，且能带出章节名（面板显示 `5:00 · 理念取舍:开放世界`）。
- ⚠ **必须继承主实例的 HTTP 头**（2026-11-15 实测）：`edl://` 里**不带**请求头，
  ytdl_hook 是按站点把 `user-agent` / `http-header-fields`（bilibili = `Referer: …`）
  设成**文件级选项**的。预览实例少了这两个 → bilibili CDN 直接
  `curl: HTTP error 403` + `timeline: failed to load segment` → 缩略图恒失败
  （现象：`available=true` 但 `ready=false`、`error="load failed"`）。
  做法：`stream-open-filename` 观察器里顺带读 `user-agent` / `http-header-fields`，
  作为 `PreviewThumbnailer::Params` 下发（头变化会重新 loadfile；这两个属性读得到值，
  `http-cookies` 读不到）。
- 预览实例**懒加载**：`previewWanted_` 为假时不 load 网络源，**第一次悬停**才拉流
  （不悬停零流量）；换文件/关开关复位。实测播放 10 s 内 `thumb: load` 计数 0。

⚠ **"打开网络流有概率没有缩略图、且播放中不恢复"的两个真实断点（2026-11-15 定位并修）**：

1. **悬停落在实例就绪之前**（`previewActive_ == false`：yt-dlp 还没解析出 `edl://`、
   或首个 `FILE_LOADED` 还没到）。旧代码在 `requestPreview()` 里直接
   `if (!previewActive_) return;` —— 这次悬停**连"想看"都没记**，等于没发生；
   更糟的是 `FILE_LOADED` 的处理器会无条件 `previewWanted_ = false`，把懒加载意图
   一起抹掉 → **整个文件期间都不装载**，只有再动一次鼠标才出图（实测可 100% 复现：
   进入播放瞬间悬停 → 静止 4 s 仍是 `serial=0`）。
   修法：
   - `requestPreview()` 先置 `previewWanted_`（并 `updatePreviewSource()`）**再**判就绪；
     不就绪时把目标存进 `pendingPreviewMs_`；
   - `maybeReplayDeferredPreview()` 在两个时机补发：预览实例 `FILE_LOADED`
     （`stateChanged`）与"预览刚变可用"（`updatePreviewSource` 末尾）；
   - `FILE_LOADED` 里**只在 `pendingPreviewMs_ < 0` 时**才重置 `previewWanted_`，
     且**不再**清 `pendingPreviewMs_`（真正让它作废的是 `cancelPreview()`＝指针离开进度条）。
   日志：`preview: replay deferred hover request (12.0s)`。
2. **一次性装载失败后永不重试**（`MPV_END_FILE_REASON_ERROR`：CDN 403、timeline 段超时等）。
   旧行为只写 `lastError_="load failed"`，而 `setParams()` 只在 path/头/旋转/宽度变化时
   重新 `loadfile`、`request()` 又要求 `haveSource_` → 该文件内**永久失效**。
   修法（用户 2026-11-15 定的策略：**不做后台定时重试**）：
   - 失败时刻记进 `failedAtMs_`；失败后 **3 s（`kReloadCooldownMs`）内的悬停请求一律忽略**
     （日志 `thumb: reload suppressed (0.6s of 3s cooldown)`，**一个网络请求都不发**）；
   - 过冷却后**由下一次悬停**触发一次重新 `loadfile`
     （日志 `thumb: reload after load failure (hover-driven retry)`），
     这次请求留在 `wantMs_` 里，`FILE_LOADED` 后照常服务（与懒加载同一条路径）；
   - 载入成功 / 换文件 / 关开关都会清 `failedAtMs_` 与 `lastError_`。
     "每个悬停变更就是一次新机会"——失败就失败，靠用户继续移动指针。
3. RPC `preview` 是同步测试钩子：`previewAvailable()` 在刚 loadfile 时会短暂为假，
   钩子里**最多等 5 s**（`waitPreviewAvailable()`）再判"不可用"，否则"打开网络流立刻取帧"
   会被判成假失败（T10 偶发超时的根因）。
   回归测试：`tests/hotkeys/test_thumbnails.py` 的 **T12**（补发：单次悬停、不再动指针，
   40 s 内必须出图）+ **T13**（冷却期内服务器零新请求、过冷却后悬停重试成功）。
- ⚠ `stream-open-filename` 很长：日志与 RPC 的 `path` 字段都**截断到 96 字符**
  （否则刷屏、JSON 也难看）。调这类问题时看长度就好，要看内容直接 grep 主实例日志。
- ⚠ 排查"网络视频播不了"时先分清 `thumb:` 前缀：**主实例的日志没有这个前缀**。
  这个前缀下出现的 `Failed to recognize file format` 是缩略图引擎的问题，
  与播放无关（2026-11-15 就因为这个误判过一轮）。

⚠ 仍未做：预览实例没继承 CLI 透传的 ytdl 选项（`edl://` 路线下用不到；只有在
`stream-open-filename` 拿不到、退回自解析时才需要）、`worst` 格式回退链、YouTube 实测。

**测试**：`./tests/hotkeys/test_thumbnails.py`（26 项：取帧/桶缓存/宽度/章节/QML 面板/
单眼裁剪/音频不启用/3D 会话）。Wayland 下 `QCursor::setPos` 无效，面板靠 RPC
`debug-hover <秒|off>` 注入（同时强制显示 overlays，否则抓窗口只有视频）。
RPC：`preview <png> <秒>`、`get-preview-state`、`get-chapters`、`get|set-preview-width`、
`set-preview-thumbnails`、`set-menu-hide-invalid`。

### 反交错（mpv 原生 `--deinterlace`，2026-10-22）

**mpv 怎么做的**（全部在它的输出链里，**不经过 `--vf`**）：

- 选项 `--deinterlace=no|yes|auto`（默认 **no**）+ `--deinterlace-field-parity=tff|bff|auto`
  （`options/options.c:467` 的 `filter_conf`）。mpv 默认还把它列在 `watch_later_options`，
  但本项目把 `watch-later-options` 收窄为 `start`，所以 `deinterlace` 只由全局设置控制，
  并在 `FILE_LOADED` 重放。
- 实现 = 输出链里固定的 `deint` **pre-filter 节点**（`filters/f_auto_filters.c:56`，
  插入点 `filters/f_output_chain.c:705`）。链序 `pre_filters(userdeint) →
  user_filters(--vf) → post_filters(autorotate)`，即
  **`decode → deint → hwup → vsr → truehdr → vfg → VO`**。
- 反交错器按像素格式选（`f_auto_filters.c:100-160`）：`IMGFMT_CUDA`（我们
  `hwdec=nvdec`）→ **`bwdif_cuda`**（全程显存，不回读）；`IMGFMT_VULKAN` →
  `bwdif_vulkan`；VDPAU/D3D11/VAAPI → 各自 VPP；其余 → 自动转软件格式 + `bwdif`。
- 参数 `mode=send_field` → **每个场输出一帧 → 帧率翻倍**（25i→50p）；`yes` 时
  `deint=0`（逐帧都处理），`auto` 时 `deint=1`（bwdif 按帧标志决定）。
- `auto` 判据 = `img->fields & MP_IMGFIELD_INTERLACED`（ffmpeg 解码器给的标志）。
  滤镜一旦插入就保持（`|| p->sub.filter`），只有像素格式变化才销毁重建；文档明确
  警告 `auto` 会误判（标了隔行但其实逐行）。
- 运行期切换 = `set options/deinterlace no|yes|auto`（`options/<name>` 是 mpv
  暴露选项的通用属性路径，`DOCS/man/input.rst`）。`deint` 节点每帧
  `m_config_cache_update()` 读值，`no` 立即 `mp_subfilter_destroy()`；选项
  change flag = `UPDATE_IMGPAR`（只 reset 解码器参数 + 强制刷新），**不重建用户
  滤镜链**（VSR/VFG 引擎保留）。只读状态 `deinterlace-active`（`player/command.c:1441`）。

⚠ **判"反交错有没有生效"看帧率，不看日志里那条失败行**（2026-11-29 实测，用户纠正）：
切换文件的那一瞬间可能打一次 `failed to configure the filter graph` +
`Disabling filter userdeint because it has failed.` ——那是**旧链拆解**时的一次配置失败，
紧接着 `Playing: <新文件>` 会重建链并成功；画面照常有反交错。
真正的判据 = **交付帧率翻倍**：29.97i 的盘在链上会以 **59.94 fps** 进入滤镜
（bwdif `send_field` 每场一帧），所以日志里的
`vfg: max-fps engaged (src=59.940060 k=2 cap=60)` + `vfg-status: mode=passthrough
reason=max-fps` 是**正常现象**（59.94 × 2 > 60），不是插帧坏掉。

**本项目的接入（三态开关，右键**二级菜单**）**：

- 语义 = mpv 的三档，**不是** toggle：`0=Off(no)` / `1=Auto(auto)` / `2=Force(yes)`。
  `PlayerViewModel::deintMode`（int 属性）+ `setDeintMode()`（RPC
  `set-deinterlace off|auto|force` 走同一条路径，`get-deinterlace` 读回）。
- UI：右键菜单 `ContextMenu` 的"Deinterlace"条目 → 右侧二级面板（Off/Auto/Force，
  当前项打勾 ▸ 用 `mdi-check`，条目**不配图标**——用户 2026-10-22 定）。菜单条目
  支持 `submenu: [{label, value}]` 的一般机制见 `ContextMenu.qml`。
- **二级面板是独立的子 Popup（2026-11-28 方案 A，取代"画在同一个 Popup 里"）**：
  `ContextMenu.qml` 的 `subMenu`（`parent: contentRoot`、`focus: false`、
  `closePolicy: CloseOnPressOutsideParent | CloseMultiple`），开关只有
  `subVisible` 一个来源（`onSubVisibleChanged` 里 open/close；主菜单关时
  `onAboutToHide` 必须显式关它——两个 popup 各自注册在窗口 overlay 上，
  父 popup 关闭只解绑自己的 popupItem，**不会**替子面板收尾）。
  - **为什么改**：共用 popup 时为了让面板不被裁，popup 要加宽到
    `主菜单 + 面板`，于是面板上方/下方的空白落在 **popup 内部** →
    `CloseOnPressOutside` 不触发、也没有行接住按压 → 点空白处菜单不关
    （用户报的"偶发"其实是"取决于面板行数和从哪一行展开"，PR #79 的
    TapHandler 补丁是错误的绕法）。
  - ⚠ **`CloseMultiple` 不能省**：Qt 默认"只有最上层 popup 吃这次点外部"
    （`QQuickOverlay::childMouseEventFilter` 的 close cascade），少了它
    子面板关掉后主菜单会留在原地。
  - ⚠ 子面板的 `parent` 必须是主菜单的 `contentItem`：`CloseOnPressOutsideParent`
    的"parent"就是它，否则"点主菜单换行"会把面板先闪掉。
  - `showAt()` 的横向钳制仍按**展开后的宽度**算（面板固定开在右侧）。
  - 验收（RPC：`open-menu <x> <y> <item-index>` + 新增 `click <x> <y>` +
    `get-menu-state` 的 `subPopup=`/`subGeom=`）：面板打开时点主菜单行不关菜单、
    点面板里的 toggle 行菜单保持打开且生效、点面板上方/下方空白（旧实现里
    落在 popup 内部的那块）整条菜单关闭、Esc 仍是"先收面板再关菜单"。
    ⚠ Wayland 下测试进程无法驱动真实输入（`QCursor::setPos` 无效、没有
    xdotool）→ `click` 把 QMouseEvent 直接投递给窗口，走 Qt 同一条分发路径；
    点面板的响应会晚一帧（popupItem 尺寸在开面板当帧还是旧值），测试里
    等 0.15–0.2 s 再断言。
- 时机：`loadSettings()` 读 `deintMode`（夹 0..2）→ `applyPlaybackSettings()` 下发 →
  **`FILE_LOADED` 里再下发一次**（换片/链重建后保证全局开关生效）。`-- --deinterlace=no|yes|auto`
  优先于持久化值（本会话生效、不写回设置），见 `main.cpp` 的 passthrough 解析。
- 实测（合成的 25i TFF h264，1280×720；另一个 1080p59.94 逐行素材）：
  `no` → `deinterlace-active=no`、帧率 25（VFG×2→50）；`auto`/`yes` → active=yes、
  **deint 输出 50**（`vsr-status fps=50`，超分成本×2）、VFG 再×2→100；
  逐行素材强制 `yes` 也会跑 bwdif（软化细节，所以默认 no）。切换即时生效、
  `hwdec-current`/`pixelformat` 始终 `nvdec`/`cuda`（= bwdif_cuda，无
  `creating deinterlacer failed`）。个别切换会触发一次解码器重置（日志多一行
  `● Video` + `vsr: init`，~300 ms 级），多数切换不重建链。
- Toggle 与 `send_field` 的连带影响：反交错在链最前面 → VSR 按翻倍后的帧数计费；
  VFG 按 `k × 反交错后帧率` 判 `max-fps`（默认 60：50p 源 ×2 = 100 > 60 → 直通）。
- **"反交错 = 两倍帧率"是对的，而且这不是我们的实现**（2026-11-28 用户问）：
  mpv 的自动反交错滤镜（`filters/f_auto_filters.c`）在 `deinterlace=yes/auto` 时装的是
  `bwdif_cuda mode=send_field`（SW 帧走 `bwdif`），**`send_field` = 每个场输出一帧** →
  30i（30 帧/60 场）进、**60 fps** 出。每个场都是独立时间采样，不是插值。
  于是 30i 源 + `k=2` + `max-fps=60`：`60×2=120 > 60` → **恒直通**
  （日志 `vfg: max-fps engaged (src=60.000000 k=2 cap=60)`）。要真插帧只有调 cap（120）
  或让源按帧率交付（`send_frame`，mpv 固定用 `send_field`，不暴露该选择）。
- **⚠ force → auto 在上游不会撤掉反交错（2026-11-28 修，用户复现步骤：任意逐行片）**：
  `filters/f_auto_filters.c` 的 `filter_needed` 带 `|| p->sub.filter`（本意是避免逐帧
  反复增删）→ 强制装上 bwdif 之后切到 auto **永不撤销**，逐行片也继续按场率出帧；
  而 `deinterlace-active`（`mp_deint_active`）只看**选项**、不看子滤镜是否存在，
  于是报 `no` 骗人。后果：链上输入恒为 60fps（30p 源）→ VFG 认为 src=60 →
  `60×2=120 > cap 60` → 永久 `passthrough reason=max-fps`，输出停 60。
  修法 = overlay `src/mpv/filters/f_auto_filters.c`：记住上次的 `deinterlace` 选项，
  **force→auto 跃迁时直接 `mp_subfilter_destroy`**（下一帧交回 auto 逻辑按帧重判；
  真场帧会立刻重建）。实测：逐行片切 auto 后 `max-fps released (src=30)` → FRUC active；
  真 30i 片切 auto 仍 `deinterlace-active=yes`、行为不变。
- **运行中关掉 deinterlace 的时序**（实测，别误判成"开关无效"）：auto 滤镜在**下一帧**
  就 `mp_subfilter_destroy`（暂停中改也立刻生效，`deinterlace-active` 变 `no`）；
  但 VFG **退出 cap 需要 60 帧去抖**（≈1s @60fps，`VFG_CAP_EXIT_FRAMES`），状态行本身
  每 30 帧才发一次 → 这 1s 内 OSD 可能还显示旧的 `passthrough reason=max-fps`。
  恢复后输出仍是 60fps，但那是**插帧出来的 60**（30×2）。判据看 `mode=active` /
  `deinterlace-active`，别看 `Output …fps`（两种状态都是 60）。

### 播放速度（2026-12-15）

- 倍速弹窗（`SpeedPopup.qml`）预设只保留 0.5× / 1× / 2×（0.75× 已移除），标题行右侧显示
  当前速度，分隔线下是 Faster / Slower。选中态仍只用 `Theme.accent` 文字，不加对勾图标。
- 加减速是**累加 ±0.1×**（用户明确：不是 mpv 的 multiply 累乘），范围沿用 `setSpeed()` 的
  0.1×–4.0×；唯一入口是 `PlayerViewModel::stepSpeed(int)`，QML 只发 `speedStep(direction)`。
- 点击预设立即关闭弹窗；Faster / Slower 保持弹窗打开以便连点。键盘 `[`/`]`/`\` 不变
  （仍直接设 0.5 / 2 / 1）。

### 网络视频自动匹配与画质降级（2026-12-15）

- 新用户功能：右键菜单 Preferences → Network video 两个开关。「Auto-match network
  streams」默认开；「Automatic quality downgrade」默认关，**同一个开关同时覆盖机器性能
  低帧率和缓存不足**（持久化键仍是 `networkLowFpsDowngrade`，为兼容已保存配置保留原名）。
- 自动匹配通过动态写 `options/ytdl-raw-options` 注入 yt-dlp 排序：
  `format-sort-force=,format-sort="res:<本机主屏物理分辨率短边>,vcodec:<最高可硬解编码>,br"`。
  分辨率优先、但不超过物理主屏短边；编码由 `HwDecodeCaps`（VAAPI libva-drm / NVDEC
  cuvid，按 GPU UUID + hwdec 模式缓存 14 天）决定；`br` 只在编码类内比较（H.264 码率
  虚高，不能跨编码比较）。用户显式给 `ytdl-format`/`format-sort` 时不覆盖、隐藏该菜单。
- ⚠ 当前排序在首选硬解编码不存在时会落到其他编码的 `br`：YouTube 不提供 HEVC 时，
  `.245` 会选 1440p VP9（软解）。这是接受的产品行为：打开自动降级后，软解帧率不达标
  才降；若帧率达 0.75×源帧率则保持，不主动降到 1080p H.264。降级目标取 edition 标题里
  的下一档低分辨率（`parseEditionMeta` 同时兼容旧布局和 yt-dlp 的
  `401 - 3840x2160 (...) (av1 ...)` 布局）。
- 自动降级 watchdog（缓存采样在 mpv 事件线程，决策在 GUI 线程）：等新流首帧后 5s
  warmup；3s 窗口；需要连续 3 个**同原因**窗口。性能路径要求窗口内无缓存卡顿且渲染 fps
  < 0.75×`container-fps`；带宽路径要求窗口内出现 `paused-for-cache` 或
  `demuxer-cache-state/underrun`。`container-fps` 未知时性能路径不触发（仅测试覆盖
  `VSR_NETWORK_LOW_FPS_THRESHOLD` 可强制）。`VSR_NETWORK_AUTO_DOWNGRADE=1` 仅启动时强制
  开启。
- 手动选 edition 按文件记在 `track-memory.json`（只记网络流手动选择，自动流不记）；
  换到别的文件复位自动模式；光盘 title 不持久化（保持 disc-menu 启动策略）。
  Tracks → Network stream 顶部
  “Automatic stream” 恢复自动；自动模式下当前流不勾选，右侧标 `Current`。
- yt-dlp 2026.12.12 的 YouTube EJS 解析默认只启用 Deno；只有 Node 的机器需在
  `~/.config/yt-dlp/config` 写 `--js-runtimes node`（Node ≥22）。缺 runtime 的现象是
  `n challenge solving failed` + `Requested format is not available`，与本应用无关。

### 光盘（蓝光 / DVD）：0.42 起 = 一条盘流 + title 当 edition（2026-11-26 定）

**模型（贴上游 v0.42.0，"B" 方案）**：一张盘 = mpv 的**一条 stream**
（`stream_bluray.c` 的 `stream_info_bdmv_dir` 在 stream 层认领 `.iso` / BDMV 目录，
`demux_disc.c` 把盘声明的 segment 映射成时间轴并跟随盘 VM 跳转）。盘上的 title
**不是播放列表条目**，而是这条流的 **edition**（`edition-list`）：

- 播放列表里**一张盘一条**；默认播**最长**的 title（`bd_get_main_title`），播完就结束（不连播）。
- `edition` 在 disc 上 SET 走 `STREAM_CTRL_SET_CURRENT_TITLE` → `play_title()`，**原地跳**
  （不重开文件、不重建滤镜链）。
- 盘支持导航时 `demux_disc` 还会合成一条 `Disc Menu` edition（`bd_menu_call`）。
- 上游依据：RELEASE_NOTES 头条 = "DVD-Video, Blu-ray HDMV and BD-J menu navigation"
  + "Direct playback of .iso images"；man 的 `g-e` 写作 "Select an MKV edition or
  DVD/Blu-ray title"；`--bluray-min-title-length` 文档原话是"盘上大量只给菜单用的超短
  playlist，会以 edition 形式出现"。

**为什么放弃自己展开（2026-10-26 的 A 方案：`parse_bluray` 把 ISO 拆成每 title 一条
`bd://mpls/N//dev`）**：0.42 在 stream 层先认领 `.iso`，两者冲突——`disc` 自己的 lavf
slave 打开被我们那条"让 lavf 给 playlist 让路"的补丁拒掉 → **ISO 直接打不开**
（`bdmv/bluray` redirect 后 `[disc]` 已声明流，最后 `Failed to recognize file format`）。
2026-11-26 用户定：**四处 overlay 补丁全撤**（`parse_bluray` / `bluray_image.h` /
`demux_lavf` 让路 / `demux_playlist` 的"本地 `bd://` 条目提升 DIRECT"），
`demux_playlist.c` 现在与上游 v0.42.0 **逐字节相同并从 overlay 删除**。
后果（期望现状，用户 2026-11-26 定）：本地 m3u 里的 `bd://mpls/N//dev` 条目按 mpv
默认行为被拒（`stream_info_bluray` 是 UNSAFE origin，`check_origin()` 只放行 DIRECT，
报 "No protocol handler found"）——**不再特殊照顾**。`playlist_exts` 里的 `iso` 保留，
只为目录展开能列出盘镜像。

**客户端（2026-11-26 新增）**：

| UI | mpv 侧 | 备注 |
|---|---|---|
| Tracks →「标题」 | `edition` / `edition-list` | 盘上 title + 合成 `Disc menu`；**title 不是轨道**（与 `track-list` 无交集） |
| Tracks →「章节」 | `chapter-list` | = 上游 `menu.conf` 的 `$chapters`；盘主 title 常十几章 |
| 偏好 → 光盘 →「打开时进入菜单」 | `options/disc-menu` | **默认开**（用户 2026-11-26 定） |
| 菜单键鼠 | `discnav` + `disc-menu-active` | ←→↑↓/Enter/Esc；鼠标按画面归一化坐标；Ctrl+M 根菜单、Ctrl+Shift+M 弹出菜单 |

- **菜单画面不用我们画**：上游把 HDMV/BD-J overlay 拷成
  `osd_set_bitmaps(OSDTYPE_DISC_MENU)`（`player/discnav.c`），会烙进 `vo=libmpv` 的
  输出帧，且**不受 `osd-level=0` 影响**（我们本来就关着 mpv OSD）。菜单在屏时 QML
  控制层隐藏（`showUi` 与 `discMenuActive` 互斥），鼠标事件转给盘。
- `options/disc-menu` 是 **stream 打开时读取**：必须在 `loadfile` 之前下发
  （`applyDiscOptions()`，`openFiles` 与 `applyPlaybackSettings` 各调一次）。
- ⚠ **不做"隐藏超短 title"开关**（用户 2026-11-26 定）：上游有
  `--bluray-min-title-length`（文档自己举例 180 s），但我们评估后认为把这类偏好的
  UI 做全（阈值档位、重开生效的提示、它会改变 `edition` 编号的说明）属于臃肿、
  用处不大，所以**不暴露**，保持上游默认（0 = 全列）。
- ⚠ **光盘不能续播（已知限制，2026-11-29 用户确认）**：两层原因，都不用再"修"——
  ① mpv 自己就不给盘写位置：`player/configfiles.c:328` 的
  `if ((demux && (!demux->seekable || demux->partially_seekable)) …) → "Not seekable, or time
  unknown - not saving position."`，而盘恒为 `partially_seekable`（`demux_disc.c:1181`），
  所以 watch_later 条目里**从来没有 `start`**（实测退出日志就有这句）；
  ② 就算手工给了 `--disc-menu=yes --start=1800`，盘 VM 接管后 start 也被忽略。
  客户端不必为此加任何门控（把盘从"直播流"里摘出来、恢复 `save-position-on-quit` 也不会
  让它续播，只是不再删盘的其他 watch_later 状态）。
- 实测（本机 20.6 GB / 18.8 GB 两张盘）：`--disc-menu=yes` 打开 → 先播盘上的 first-play
  （约 30 s）→ ~38.5 s 时 `disc-menu-active=1`、日志
  `current-edition 1->6 (menu_active=1)` + `overlay on`；`edition-list` = N 条 title +
  `Disc Menu`。`--disc-menu=no`（默认关时）直接进最长 title（1:18:30 / 1:48:26）。
- **偏离清单（overlay vs 上游 v0.42.0，2026-11-29 核对）**：四处
  1. `stream_info_bdmv_dir.stream_origin` 由 `UNSAFE` 改成
     `STREAM_ORIGIN_FS`——否则"目录 / m3u 里的 ISO、BDMV 目录"被 `check_origin()` 拒掉
     （现象：`Failed to recognize file format`、`[disc] probed stream 0 failed`、
     `mp2: Header missing`；`bd://` 条目仍按上游被拒）。
  2. `BD_EVENT_PLAYLIST` 里一行 INFO 诊断
     （`disc title: playlist N -> title M` / `... is not in the title list (no title)`，
     只在 playlist 或 title 变化时打）。纯日志，无行为变化。
  3. `BD_EVENT_PLAYLIST` 里一行 **`MSGL_STATUS` 结构化通道** `bd-playlist: <N>`（playlist
     变化时一条），给客户端的进度条缩略图开同一条 playlist；另把 `current_playlist`
     初始化成 -1（上游 `talloc_zero` 给 0，playlist 0 会被当成"没变"而漏报）。
     纯日志/初始化，无播放行为变化。见下面「光盘 + 缩略图」。
  4. `demux/demux_disc.c`（2026-11-29 新增）：BD 的 `d_seek()` 标记 + `d_read_packet()`
     重开 slave，修"seek 后时间轴偏 26.5 小时"（见本节最后一条）。DVD 路径不变。
  （`demux_playlist.c` 的补丁 2026-11-26 撤掉；`current_title` 兜底解析 2026-11-27 删除。）

- **限制：BD-J 盘播"01xxx 副本 playlist"时 `current-edition` 只能是合成「Disc Menu」
  ——那是上游设计，不是 bug**（2026-11-27 定，只写文档不改代码）
  - 触发面：有的盘（含测试盘 2）给 Java 程序单独放一套 **01xxx 的 mpls 副本**：
    `01000..01004` 与 `00000..00004` 内容相同（逐字节只差 1 字节 = playlist 号字段），
    另有 `01100.mpls`（96 KB，菜单页）。`index.bdmv` 只登记 `00xxx`，所以这些副本
    **在 title 列表里没有身份**。
  - 链路（实测）：盘的菜单播 `01001.mpls` → libbluray 在 `_open_playlist()` 里写 PSR6
    （`bd_psr_write(PSR_PLAYLIST, atoi(title->name))`，libbluray `bluray.c:410`）→
    `BD_EVENT_PLAYLIST(1001)` → `bd_title_for_playlist()` 反查不到 → `current_title = -1`
    → `STREAM_CTRL_GET_CURRENT_TITLE` 报"无" → 上游 `demux_disc.c:601 sync_initial_edition()`
    就是为这个情形写的（注释原话："The disc is playing something the title list does not
    contain, an intro or a menu. Point at the synthetic entry"），把 edition 指向合成条目，
    并且 `menu_active` 期间**强制**为它。
  - **mpv 自己不显示 edition**：`player/osd.c` 里没有任何 edition 引用，默认
    `--term-status-msg` 也不含它；唯一通道是属性（`edition` / `current-edition` /
    `edition-list`），可选的 stats 脚本才展示。所以"上游的显示行为"= 属性停在菜单项，
    屏上不显示任何 title 信息。
  - 用户可见后果（已接受）：盘菜单驱动的播放（含"从盘菜单选章节"）期间，客户端
    「标题」行显示「光盘菜单」；「标题」面板仍能跳 title（`bd_select_title()` 不查
    UO mask）；章节取自**正在播的 playlist**（`add_stream_chapters` 用当前 `title_info`），
    菜单页 01100 上报 `duration=64868 s` / `chapter-list/count=999`（实测，上游同样）。
  - ⚠ **不要再加 `current_title` 兜底解析**（2026-11-26 加过、2026-11-27 删掉）：
    `bd_get_current_title()` 返回"上一次 *title* 选择"的索引，对这些只换 playlist 的播放
    是陈旧值；`talloc_zero` 又让 `current_playlist` 初值为 0，首帧会与 title 0 "假匹配"
    （旧日志里 `playing playlist 0, playlist matches this title` 就是这么来的）。
    删除后 `current-edition` 全程 5，与发行版 mpv 0.42（`/usr/bin/mpv`，无 overlay）在同一
    脚本、同一盘、`--disc-menu=yes` 下**逐项一致**。
  - ⚠ 2026-11-26 当时的归因（"盘菜单进正片是同一 playlist 内换 playitem/mark、不宣告
    playlist"）**是错的**：盘换的是另一条 playlist（01001），事件照常宣告，只是那条 playlist
    不在 title 列表里。也**不要**按号段映射（`playlist - 1000`）：各盘号段不同，属于按盘猜。

- 老快照/老列表里的 `bd://mpls/N//dev` 条目**仍能播**（走 `bluray_stream_open` 的
  `mpls/<n>` 解析），只是它们各算"一条盘流"，与新的"一张盘一条"混在同一个播放列表里。
- **光盘 + 同进程第二个 mpv（进度条缩略图）会崩：libdvdread 的进程级输入后端（2026-11-29 实测）**
  - 现象：开着缩略图，打开一个 `.iso`（光盘镜像）→ SIGSEGV，栈 `dvdcss_seek ← UDFFindFile ←
    DVDOpenFile ← ifoOpenVMGI ← open_s_internal(mpv 的 ifo_dvda) ← stream_create`，`rdi=0`、
    fault addr `0x10`。与 VSR/GPU/`%U` 多选无关（单开一张盘也一样，只是窗口小）。
  - 根因（库）：libdvdread **≤ 7.1.1** 把输入后端放在**进程级全局函数指针**
    （`dvdinput_open/seek/read/title`，`dvdinput_setup()` 按盘类型改写）。本机 libdvdread 编译时
    没有 DVD-Audio/CPXM 头（运行期日志 `DVD-Audio headers not present`），所以
    `DVDOpenAudio()`（mpv 对 `.iso` 的自动探测）退回 **builtin** 后端（句柄里 `dvdcss == NULL`）；
    同进程里任何一次 DVD-Video 打开（`DVDOpen`/dvdnav）会把全局指针切成 libdvdcss → 那个
    builtin 句柄的下一次读 → `dvdcss_seek(NULL)`。
  - 最小复现（不碰用户素材，顺序执行就崩）：`DVDOpenAudio(A)` → `DVDOpen(B)` →
    `ifoOpenVMGI(A)` → rc=139（探针源码曾在 `build/scratch/dvdprobe/t2.c`）。
  - 我们进程里的第二个使用者 = **进度条缩略图的第二个 libmpv 实例**（本地源是 eager load，
    不需要悬停就会打开同一文件）。
  - 上游已修（**未发版**）：`21ba2d46` *"move dvdinput global variables in the dvdread_t"*
    （2026-08-05，7.1.1 之后；master 的 `dvd_input.c` 已是 `ctx->dvdinput_*`；libdvdnav/我们
    的 libmpv 都 `NEEDED libdvdread.so.8`，ABI 不变）。libdvdread **没有运行期版本符号**，
    所以补丁无法按"库修没修好"自动开关。
  - 同进程里 libdvdread 的"当前后端"只有一份，**任何一次 open 都会改写它**，所有活着的句柄按它
    解释：预览 open 会把主实例探测中的 builtin 句柄毒化；主实例 open（dvda 探测）会把预览的 css
    句柄毒化。所以"预览日常静止"不安全，延迟打开也只是缩小窗口。
  - 明确不可行：**只给第二实例关 dvda 探测**不够（对称方向还在）；**一视频一实例 + 切走即销毁**
    也不够（自动进阶在主实例侧微秒级开始，客户端来不及先销毁）。
  - **定案（2026-11-29）：预览实例永不打开光盘路径；蓝光走 `bd://mpls/<N>` 旁路。**
    光盘这条路本身是死路（① 不预览）——但蓝光盘有第二条无需 libdvdread 的入口：同一条
    playlist 直接由 libbluray 打开（`bd://mpls/<N>//<device>`），预览只解 m2ts，**不碰
    libdvdread**，于是"两个 libdvdread 使用者"根本不存在，也就不用管谁先谁后
    （播放列表自动进阶那条缺口随之消失）。DVD 没有 playlist 概念，开盘本身只能在
    **子进程**里做（见下条），预览源用 `dvd://<current-edition>/<device>`。
    原决策空间（三选一）：① 预览实例不打开光盘；② 两个实例都 `--dvda-probe=no`（放弃
    `.iso` 的 DVD-Audio 自动识别）；③ vendor 一份打上 `21ba2d46` 的 libdvdread。
    **②的 overlay 选项已删除**（不再需要；删掉也就不再有"丢掉 DVD-Audio 识别"的代价），
    ③ 仍未做。
  - **落地（2026-11-29）**：
    · mpv 侧：`stream_bluray.c` 在 `BD_EVENT_PLAYLIST` 变化时打 `MSGL_STATUS` 结构化行
      `bd-playlist: <N>`（与滤镜的 `*-status:` 同一通道；客户端 `msg-level all=status`
      收得到，`request_log_messages("status")` 也放行）。**不用属性**：那要 overlay
      `player/command.c`（8.7k 行）+ `stream/stream.h` + `player/discnav.c` 三份，代价远超收益。
    · 客户端：`main.cpp` 把行转到 `PlayerViewModel::onDiscPlaylist()`；`updatePreviewSource()`
      里光盘只允许 `discPreviewSource()` 造出的 `bd://mpls/<N>/<device>`（`blurayDeviceFor()`
      按 `bdmv_dir_stream_open` 的规则把 `.iso`/`BDMV`/含 `BDMV` 的目录归一成设备；
      `bd://` 条目从 URL 里取设备）。`discMenuActive_` 期间不喂；**换源/换盘由 `path`
      观察器统一 `forgetDiscPlaylist()`**（换盘三条路——打开/列表点击/`playlist-next|prev`
      + 自动进阶——不都经过 `openFiles()`，漏一条就会拿旧盘的号开新盘：实测
      `bd://mpls/5//<新盘>` → `Couldn't start playlist '00005'`）。**播放列表号是键**（`current-edition` 在 BD-J 盘上不可靠，
      见上一条）；playlist 0 也合法（故 `current_playlist` 初值改成 -1）。
    · `isDiscPath()` 必须**在主实例打开之前**认全光盘源（mpv 的 `file-format == "disc"`
      要载入后才有）：`.iso`/BDMV/含 BDMV 目录、`VIDEO_TS.IFO`/含 `VIDEO_TS` 的目录、
      `.ifo`、`bd:`/`br:`/`bluray:`/`dvd:`/`dvdnav:`/`dvda:` 协议。另加兜底
      `discSource_ && !discLike` → 不喂（宁可不出图，也不让预览去开盘）。
    · 已删除的半成品：`PreviewThumbnailer::dropDiscHandles()`、`discPreviewBlocked_`
      时序门、预览实例的 `dvda-probe=no`、`src/mpv/options/options.h` +
      `src/mpv/stream/stream_dvda.c` 两份 overlay。
  - **已验证**：客户端 `loadfile bd://mpls/…` 的 origin 放行（`loadfile` 建的播放列表条目
    是 `STREAM_ORIGIN_DIRECT`，`check_origin()` 对 DIRECT 放行任何来源；CLI 实测
    `bd://mpls/1//nonexistent.iso` 走到 `[bd] Couldn't open Blu-ray device`）。
  - **待实测（要一张盘/镜像）**：① 主实例打开时会真的打出 `bd-playlist:`（含 playlist 0）；
    ② 预览实例在同一进程里开 `bd://mpls/<N>` 不崩、能取到帧；③ 光盘上的 seek 延迟与
    首帧时间。光盘是**懒加载**（首次悬停才开第二条 playlist）：盘在播首播/菜单时不多开
    reading 会话；代价是首次悬停要等这次打开。

- **光盘 seek 会把时间轴打飞 ~26.5 小时（2026-11-29 修，overlay `demux/demux_disc.c`）**
  - 现象：光盘播放中在进度条上点一下（或 `seek N absolute`），右端时长突然变成 **26:58:04**
    这种值；此后每次 seek 都只按"目标差值"移动，绘制的时间轴整体偏 ~95444 s。
  - 复现（离屏，`vo=null`，用户给的流程）：HDMV 菜单 → `discnav down/select` 选章节 →
    seek 几次 → `discnav menu` 回根菜单 → 再选另一个章节 → **再 seek（向后）** → 中招。
    实测：`seek 400` 后 `time-pos=95845.8 / duration=95845.9`。
  - **触发条件的实测刻画（2026-11-29，纯上游 mpv 0.42.0）**：**取于起播位置 + seek 方向**，
    不是"盘的类型"——
    · 同一张测试盘（feature 1:37:47，mpeg2video 1080i）里选**第 1 章**（tp≈0）起播 → seek 1200 → seek 300 反复两轮，**不触发**；
    · 选**后段章节**（tp=3290 / 54:50）起播 → 第一次向后 seek（400）**必触发**，
      之后每次 seek 只按目标差值移动（2000 → 95845+1600=97446），**向前 seek 越过原位置**
      （5000）后恢复。
    · 另两张测试盘（h264 1080p / 3D MVC）用同样的"盲按 down+select"没让它们从后段起播
      （落在 10–105 s 的短 playlist 上），所以**是否所有盘都会中招尚未验证**；
      线索：这张盘的 feature clip `in_time = 54000000`（600 s），即该盘 m2ts 的 PTS 从 600 s 起算。
  - 根因：`stream_bluray.c` 的定位本身是对的（`bd_seek_time()` 后 `bd_tell_time()` = 目标，
    overlay 记的 segment 也正常：`raw_base=600 / time=0`），但 **libavformat（mpegts slave）
    的上下文跨 seek 保留**：向后 seek 后它把变小的 PTS 当成 33 位回绕，给 PTS 加了
    `1<<33` ticks（2^33/90000 = 95443.7 s）。`demux_disc` 的 `map_packet()` 再减
    `seg.raw_base`，于是整条时间轴平移。
  - 修法（新 overlay `src/mpv/demux/demux_disc.c`）：BD 的 `d_seek()` 标记
    `seek_needs_reopen`，`d_read_packet()` 在读完 nav 状态后**重开 slave**（与 title/menu
    跳转路径同一套 `reopen_slave()`），新位置从零开始探测，ffmpeg 不再有旧时间戳状态。
    DVD 不重开（保持上游行为，DVD 的 jump 由 seek 自身处理）。
  - 代价：实测同一张盘 seek 耗时中位数 **51 ms**（含重开；首个带盘内跳转的 411 ms 是盘导航本身）。
  - 验证：上面流程跑 3 轮（每轮菜单→章节→3 次 seek→回菜单），`duration` 恒为 `5867.99`
    （1:37:47），`seek 400` → `time-pos=402.47`；修前同一流程第 2 轮必中招。
  - **无盘复现 + 为什么没给上游提 issue（2026-11-30）**：复现程序已固化在
    `tests/disc/mpegts-wrap-ref/`（`gen.sh` 用 ffmpeg 生成 180 s、PTS 从 600 s 起的 mpegts；
    `repro.c` 从文件 83% 处打开 demuxer 再读开头，输出 `pts=8643934592` = 600 s + 2³³/90000），
    同一份内容也发布成公开 gist <https://gist.github.com/zhangmq/f85a7f91dc2f110df4f3be25f3c06111>，
    发版说明里引用这个链接。**不给上游提 issue 是刻意的**：FFmpeg 的
    [security 页面](https://ffmpeg.org/security.html) 明确写 "Automated submissions are not accepted"、
    "LLM-generated patches are not accepted"；mpv 的 `DOCS/contribute.md` 虽然允许 AI 辅助，但要求
    提交者本人能逐行解释、独立复现并在 review 里自己作答（禁止当 LLM 的代理）。
    本项目维护者无法保证这两点（英文沟通也吃力），所以只发布可自行验证的复现材料，
    不把 AI 代写的分析塞进上游 tracker。**要动这段结论前先确认上游政策有没有变。**
  - **上游对应**（2026-11-29 联网核实）：同族 issue 有
    [#15679 "Timing discrepancy with bd:// playback after seeking"](https://github.com/mpv-player/mpv/issues/15679)
    （2025-01 开、2026-10-31 关，理由"fixed by #18662"）与
    [#18481](https://github.com/mpv-player/mpv/issues/18481)（BD 菜单导航后 ASS 字幕失同步，
    "suspect disc timestamp rebasing"）。#18662 = *demux_disc: refactor sparse stream handling*
    （2026-10-24 合入 master，引入 `stream_segment`/`raw_base`）**已在我们的基座 0.42.0 里**
    （`third_party/mpv/demux/demux_disc.c` 有 7 处、`stream/stream.h` 4 处该符号），所以我们踩的是
    它**没覆盖到的剩余路径**（26.5 小时这种量级的上游 issue 里没有）。0.42.0 之后（截至 2026-11-29）
    `demux_disc.c` / `demux_lavf.c` 也没有相关修复 → 上游现状仍会中招。上游修好后就删这个 overlay。

**概念边界（用户 2026-11-26 定，按上游理念）**：
- **播放列表条目 = 一个实际文件**（或 URL）。title 与章节都**不进播放列表**：
  title 是 `edition`（盘级节目），章节是当前 title 时间轴上的点。
  以前"ISO 展开成每 title 一条"的做法把盘级概念塞进了文件级列表，已废弃。
- **章节只做"选"**（「章节」二级面板），**不加快捷键**（键位表里没有 chapter 动作，
  上游 mpv 的 `PGUP/PGDWN`、`!`/`@` 默认也是注释状态）。

**⚠ 该盘是双轨 MVC（蓝光 3D），只能播 base view（2D）**：SSIF 里两条视频 PID
（0x1011 base + 0x1012 dependent/MVC），依赖视图的 NAL 是 type 15（subset SPS）
与 type 20（slice extension）。FFmpeg 9.0.2 **不能解 MVC**（`sps_id 1 out of range`）。
开源方案存在但**未合并**：[FFmpeg PR #24303](https://patchwork.ffmpeg.org/project/ffmpeg/patch/20260828142448.29D46269EF@ffbox0-bg.ffmpeg.org/)
（Dom Cobley，2026-08，18 个补丁，`view_ids` 选视图），已知缺口正是我们要用的：
**mpegts 里两视图分属不同 PID、未做关联**（蓝光 .ssif/.MTS 仍只解被 map 的那路），
且 **hwaccel 下只解 base view**（必须软解）。真要支持 3D 需 backport 该系列 +
自己做 SSIF 双 PID 关联，见后续评估。
⚠ **最终决定（用户 2026-11-03）：播放器内建 MVC 解码不做**——"没必要，离线更合适"。
3D 蓝光一律**离线转** SBS/TAB 再看（工具链 = `tools/mvc2sbs` + `tools/ssif_to_mvc.py`，
工具在 `tools/mvc2sbs`（离线转换已完成，一次性交接文档已清理）；
不要再提"在播放器里解 MVC"，也不用在这里做 SSIF 关联。

### 桌面集成（2026-10-17）

- `scripts/install.sh` 装应用菜单入口：入口内容 = **`data/vsr-player.desktop.in`**（单一事实源，中英 Name/Comment；`@EXEC@` 由脚本替换为安装后绝对路径，不依赖 PATH），图标 = `data/vsr-player.svg` + `.png` → hicolor `scalable`/`512x512`，之后 best-effort 刷新 `update-desktop-database`/`gtk-update-icon-cache`/`kbuildsycoca6`。打包脚本把 `data/` 放进 tarball 根（`build_release.sh` staging）。
- `main.cpp` 里 `QGuiApplication::setDesktopFileName("vsr-player")`：Wayland app_id / X11 WM_CLASS 钉成与 `.desktop` 同名，否则任务栏图标与窗口分组会失配。
- **图标（2026-11-16 重做，用户选"A 方案"）**：`data/vsr-player.svg` 是唯一事实源，
  改完跑 `scripts/render-icon.sh` 重生成 `data/vsr-player.png`（512，带 alpha）。
  设计口径：**透明背景、不要底板容器**（加底板会让图形显得小；本机图标主题 =
  **Papirus-Dark**，它自家的 vlc/mpv/smplayer 也是纯图形铺满画布）；图形占画布 ≈90%。
  造型 = 后面一层右移 56px 的浅绿三角（`#dbeea6`，多出来的一帧 → VFG 插帧暗示）
  + 前景左半低分辨率像素瓦片（2×5，格间距 12px，逐格颜色略异）
  + 前景右半 AI 输出的锐利面；**瓦片与锐利面之间也留 12px**（同一个格间距）。
  层级全部不透明（半透明层按白底 blend 折成实色）→ 深浅底观感一致。
  绿色系 = NVIDIA VFX 身份色。
  同一份 PNG 还被 `resources.qrc` 以 `alias="vsr-player.png"` 内嵌，「关于」弹窗显示它
  （换图标只需改 SVG + 重渲染，弹窗自动跟着变）。
- `Exec=… %f`（单文件/目录）：2026-10-18 起 `Options::parse` 接受多个位置参数（= 播放列表条目，见上），所以 `%U` 已经可用；当前**没有**改 `data/vsr-player.desktop.in`（改它等于让"文件管理器多选"变成播放列表，需要时再定）。

### 构建

- **最终发布矩阵与构建环境（2027-01-01 用户定）**：
  - 公开预编译只保留 **standalone（薄包）** 和 **AppImage**；**full 停发**。
  - 两者都在**通用标准 Arch 环境/容器**里构建（发布构建不在 CachyOS 主机上进行），共用同一个 Arch 容器；目标 CPU 基线为 x86-64，**不提供 v3/CachyOS 专用预编译包**。
  - 两个产物统一使用 **Qt 公司官方 Qt 6.12.1** 二进制构建。standalone 仍只依赖宿主 Qt 运行时，打包时必须清掉构建容器带入的 `/opt` Qt RUNPATH；CachyOS 运行时优先用 CachyOS 自己仓库的 Qt，Arch 用 Arch 的 Qt。
  - 用户需要针对自身 CPU/发行版优化的版本时，走**源码安装**；不再为此另发预编译变体。
  - 编译不需要 VFX SDK：`vfx_loader.h` 本地 C 兼容重定义类型/符号、运行时 dlopen；CI 无需 NvVFX 头文件或运行库，仍需 CUDA Toolkit。**VFX runtime 不随发布包分发，也不在发布包内附带 VFX 许可文本**：用户从 NVIDIA 下载的 wheel 自带许可，安装器/GUI 下载前提示并保存到用户目录。按随 wheel 的 SLA 2025.05.05 §8.5/§17.12 与 AI Product-Specific Terms §1.1.3/§1.7，相关限制和随附要求只针对包含或分发 Software 的 Customer Product；当前模式不触发，将来若捆绑/再分发需重新评估。
  - **GitHub Actions**：`.github/workflows/linux.yml`。只有两种触发：手动 `workflow_dispatch`（测试）和 master 上的 `v*` release tag（发布；build 会验证 tag 指向的提交在 master 上）。分支 push、PR 和其他 tag 都不触发。两种触发都构建 standalone + AppImage（同一 Arch 容器，AppImage 复用 standalone 的 mpv/client 构建树）。runner 无 GPU，只做构建和静态闭包/ISA 检查；release job 只对 tag push 运行，把产物挂到**已存在**且写好 release notes 的 Release（支持 draft；不自动创建发行版、不写 notes、不发布）。
  - **客户端优化等级（2027-01-01）**：`src/client/meson.build` 不再硬编码 `-O0`；源码构建和两种发布产物都由 Meson 的 buildtype 决定（release = `-O3`）。Wayland 辅助模块同样已去掉覆盖。
- **patch 方案**：`third_party/mpv`（纯净 0.41，只读基座）+ `src/mpv` 覆盖层（只含修改文件）。改 mpv 代码 = 改 `src/mpv/<同路径>` 后跑 `scripts/build_mpv.sh`（合并到 `build/mpv` 再 meson 构建）。
- **构建陷阱**：`build_mpv.sh` 输出被 grep 过滤，编译失败看不到——确认最后一行 "Done"；别 `cd build` 后还用相对路径；系统库升级（FFmpeg/Qt/TRT）后必须全量重建（soname 变更直接启动失败）。
- **standard / full 分层（2026-10-26 用户定，已实现）**：`build_release.sh` 两个变体
  按"谁依赖系统库"切分，**不是按体积随意砍**：
  - **standard（默认，薄包）**：只捆 `libmpv` + `libdisplay-info` + 我们自己的 wayland
    模块（以及构建机 Qt 恰为 6.12.0 时的修复库）；**FFmpeg ×7、光盘媒体栈、
    CUDA runtime（libnvrtc/builtins/cudart）、Qt 一律用系统**。要求：系统 Qt ≥ 6.12、FFmpeg soname 与构建机一致（当前
    `libavcodec.so.63` 等 7 个）、CUDA runtime 可解析（本机 `/opt/cuda`，已在
    `/etc/ld.so.conf.d/cuda.conf` 里）。适合滚动发行版用户（系统本来就是新的）。
  - **full**：在 standard 之上再捆 FFmpeg ×7 + CUDA runtime + 最小 Qt + 光盘媒体栈
    + libplacebo / libmujs / libsndio
    （库闭包 + 3 个平台插件 + wayland-* 插件 + `qml/QtQuick`(含 Controls/Dialogs/
    Layouts/Shapes)+`qml/QtQml`）；用户侧只需驱动 + Vulkan loader + 基础 C 运行库。
    面向 Qt < 6.12 / 老 FFmpeg / 无 CUDA toolkit 的发行版。**不对外分发**（按需构建）。
  - 体积参考（实测）：standard 6.3 MB；带 ffmpeg+CUDA 的 55.8 MB 版本里
    ffmpeg 占 12.6 MB、**libnvrtc 一个就占 36.9 MB（66%）**——真要瘦身先动 libnvrtc，
    不是 ffmpeg。
  - ⚠ 实现细节：① `4b` 的媒体栈发现必须**迭代到不动点**（`libmpv → libcdio/libdvdnav
    → libdvdread` 两层链；standard 去掉 libavformat 后只看 libmpv 的 NEEDED 会漏
    libdvdread，闭包自检直接失败）；② standard 的白名单要放行
    `libav*|libsw*|libnvrtc|libcudart`（与 `libQt6` 同位）。
  - **soname 不硬编码（2026-10-26）**：full 的 ffmpeg 收集列表改成从
    `libmpv.so.2` 的 NEEDED 推导（`grep '^lib(av|sw)'`），ffmpeg 大版本升级后重建
    自动跟随；standard 分支在构建日志里直接打印"要求系统提供: libavcodec.so.63 …"，
    清单永远与构建机一致，不会出现"脚本写死 63、实机是 64"的静默错配。
  - **装的时候就要能判断（install.sh [6/6] 预检）**：`ldd` 检查两个二进制，缺任何
    NEEDED → **明确报错并 exit 1**（附三条出路：装对应系统库 / 换 full / 源码构建），
    不再表现为"双击没反应"。另外强制校验 **libmpv 必须解析到本包的
    `lib/vsr-player/`**：系统若装了 mpv（`/usr/lib/libmpv.so.2`），捆绑库缺失时加载器
    会**静默回落**到它——程序能启动，但跑的是没有 `vf_vsr/vf_vfg/vf_rot` 和 libmpv vo
    互操作的原版 mpv，表现为"能开但超分/插帧全没了且无任何报错"（实测：挪走捆绑
    libmpv 后 `ldd` 解析到 `/usr/lib/libmpv.so.2`，并不报缺失）。
  - **依赖盘点（2026-10-26，逐类定论）**：`libmpv.so.2` / `mpv-vsr` 共 ~55 条
    `DT_NEEDED`，按"soname 会不会随上游跳"分四类：
    | 类别 | 例子 | 处理 |
    |---|---|---|
    | 每次大版本必跳 | ffmpeg ×7（`.so.63/.12/.61/.7/.10`） | standard 去版本化 + 安装时链接 |
    | 会跳但**不能**改 NEEDED | `libnvrtc.so.13`（符号版本命名空间就是 soname） | 保持带版本；靠系统，跳了由 compat 链接兜底 |
    | soname=API 版本、跨版本会**静默**串 | `libplacebo.so.360`（`pl_log_create` 的 api_ver 在库里是 "historical, ignored currently"，`/usr/include/libplacebo/log.h:69`） | **两变体都捆**（含 shaderc/glslang/SPIRV-Tools/dovi 闭包） |
    | 记成**绝对路径** | `libmujs.so`（无 SONAME → NEEDED 写成 `/usr/lib/libmujs.so`） | **两变体都捆** + `rewrite-needed.py` 改成 basename |
    | soname 随上游小版本跳、纯 CPU 小库 | `libdisplay-info.so.3 → .so.4`（2026-12-21 系统升级后 standard/full 都起不来） | **两变体都捆**（`build_release.sh` 4b4 从 libmpv NEEDED 推导 soname；~240 KB MIT） |
    | soname 长期稳定 | glibc / libX11 / libwayland / libcuda / libvulkan / `libQt6*.so.6` | 用系统（标准做法） |
    | soname 少见跳、无符号版本 | libass/libzimg/libluajit/librubberband/libuchardet/libsixel/libcaca | 用系统；真跳了 compat 链接兜底（它们无 VERNEED，改动安全） |
  - **2026-12-21 libdisplay-info 事故**：系统滚动升级 `libdisplay-info 0.3.0 → 0.4.0`
    （SONAME `.so.3 → .so.4`）后，已装的 0.8.3 `standard` 与 `full` 启动都报
    `libdisplay-info.so.3: cannot open shared object file`（full 当时也把它归为系统库）。
    重启不能恢复已被替换的 `.so.3`。修法 = 两变体都从 `libmpv` 的 NEEDED 推导 soname 并
    捆进 `lib/vsr-player/`（`build_release.sh` 4b4），同时从 `ALLOW` 移除 `libdisplay-info`
    以免以后又静默回落到系统库。它是纯 CPU 的 MIT 小库，没有驱动耦合，捆绑没有 ABI 冲突。
  - **为什么必须这么处理（引用）**：`DT_NEEDED` 记的是库的 **SONAME**
    （[Oracle: Recording a Shared Object Name](https://docs.oracle.com/cd/E19253-01/817-1984/6mhm7pl4u/index.html)、
    [Debian policy：库由 SONAME 标识](http://www.debian.org/doc/debian-policy/policy.pdf)），
    所以 `-lavcodec` / 无版本软链去链接**仍然**记 `.so.63`（实测 A/B）。真实世界的同类
    事故：[zen-browser #14889](https://github.com/zen-browser/desktop/issues/14889)
    （系统 ffmpeg 升 9.0 → `libavcodec.so.63` 不在白名单 → H.264 全挂）。
    生态里的两种正解：**重编译对齐目标系统**（发行版做法，
    [Debian #699648](https://alioth-lists.debian.net/pipermail/pkg-multimedia-maintainers/2013-February/031075.html)）
    或**打包时改写 NEEDED/整包捆绑**（[Nix auto-patchelf](https://git.qyliss.net/nixlib/blame/pkgs/build-support/setup-hooks/auto-patchelf.sh)、
    AppImage/manylinux 的 auditwheel）；发行版本身靠"soname 版本共存"（如 Ubuntu 的
    [libplacebo360](https://packages.ubuntu.com/search?lang=zh-tw&keywords=libplacebo360) 包）让不同代共享。
  - **发版规则与「组件版本表」（2026-10-26 用户定，已实现）**：
    **标准版原则上不带第三方依赖**（只带我们自己的产物：`libmpv.so.2` + 2 个
    `libvsr-*.so`；**例外**：2026-12-21 起 `libdisplay-info.so.<N>` 两变体都带），
    **完整版（full）带全部依赖**（ffmpeg / CUDA / Qt / libplacebo
    及其 shader 栈 / libmujs / 光盘栈）。每次打包由 `scripts/gen-components.sh`
    从**产物本身**推导出 `COMPONENTS.md`（readelf NEEDED + 构建机解析结果，
    不是手写清单，所以不会过期）：
    - standard 那张表 = "**要求系统提供**"（61 条 NEEDED，逐条给 SONAME + 构建机
      实际版本，如 `libavcodec.so` ← `libavcodec.so.63.1.102`）；
    - full 那张表 = "**本包自带**"（27 个库逐条列版本/大小）+ 目标机额外要求；
    - 两张表都带外部组件（驱动 / VFX SDK 版本 / Vulkan / Qt 要求）与排障命令。
    `install.sh` 同时把 `COMPONENTS.md` 装到 `~/.local/share/vsr-player/`——
    排障时让用户直接发这个文件即可。
    ⚠ 连带改动：闭包自检对 standard 放宽成"构建机能解析即算系统提供"（否则按新
    规则每个第三方库都会报未捆绑）；`soname-compat.sh` 加黑名单——**libplacebo /
    libnvrtc / libcudart 禁止自动兼容链接**（跨 major 是静默不兼容，`ldd -r` 也
    查不出来），缺了就明确报错并建议用 full。
  - **跨 major 的可见性（2026-10-26）**：去版本化后 NEEDED 里没有 major 了（⚠ 当前构建是精确
    soname，所以这条检查只在 `soname-compat.sh` 软链把别的 major 拉进来时才会触发），而
    跨 ffmpeg major **没有 ABI 承诺**（符号齐全 ≠ 结构体/语义一致，`ldd -r` 查不出来）。
    所以 `build_release.sh` 在 staging 里写 `lib/vsr-player/VSR-FFMPEG-MAJOR`
    （从 `$MPV_DIST/_build/libmpv.so.2` 的 NEEDED 读，注意 staging 早于 `needed_of()`
    定义 → 用 readelf 直读），`install.sh [6/6]` 拿它对照目标机实际
    `libavcodec.so.<N>` 的 SONAME：一致打 `✅ FFmpeg 主版本匹配`，不一致打 ⚠ 并提示
    "符号能对上不代表行为对，要确定性用 full 变体"（实测两支都验过）。
  - **FFmpeg NEEDED 去版本化（2026-10-26，用户要求；standard 变体）——⚠ 当前构建里已不存在
    （2026-11-29 审计）**：`d46ea88`（0.8.0 基座 rebase）把
    `python3 scripts/rewrite-needed.py --ffmpeg …` 的调用删掉了（且 2026-11-29 实测证明它
    对跨 major 本来就无效，见「失败兜底」节的符号版本命名空间一段）→ 0.8.0 起 standard 的
    `libmpv.so.2` / `mpv-vsr` NEEDED 仍是精确 soname（`libavcodec.so.63`，实测 0.8.0 包与
    staging 都是），`VSR-FFMPEG-MAJOR` 也一直没生成（2026-11-29 才补上生成逻辑）。下面的
    机制描述是**历史设计**；要么恢复改写、要么把文档口径钉死成"精确 soname"。设计原意如下：
    （2026-12-15 补：两条路径现在仍无条件调用**不带 `--ffmpeg`** 的 `rewrite-needed.py`，
    只用于把 libmujs 这类绝对路径 NEEDED 改成 basename；FFmpeg/CUDA 的精确 soname 不变。）
    `scripts/rewrite-needed.py` 在打包时把 `lib/vsr-player/libmpv.so.2` 和 `mpv-vsr`
    的 `DT_NEEDED` 从 `libavcodec.so.63` 改成 `libavcodec.so`（原地截短 .dynstr 里
    那个字符串），安装时由 `soname-compat.sh` 按**目标机实际版本**建
    `$LIB_DIR/libavcodec.so -> /usr/lib/libavcodec.so.<N>`。这样包本身不再钉任何
    FFmpeg 版本。⚠ 三条实测结论：① 链接器无法绕过——`DT_NEEDED` 取库的 SONAME，
    用 `-lavcodec`/无版本符号链接去链接仍记 `.so.63`（Oracle "Recording a Shared
    Object Name" / Debian policy 同款规则）；② **`libnvrtc` 绝对不能改**：NVIDIA 的
    符号版本命名空间就是 soname 本身，截短会连带改掉 version tag → 加载器报
    `version 'libnvrtc.so' not found` + 所有 `nvrtc*` 符号 undefined（实测）；
    FFmpeg 的 version tag 是 `LIBAVUTIL_61` 这类，与 soname 无关，且 NEEDED 与
    VERNEED 的 `vna_file` 共用同一偏移、同步截短后仍一致 → 安全（`readelf -V` 可验）。
    ③ 脚本内置 VERNEED 守卫：任何同时是 `vna_name` 的字符串一律跳过。
  - **soname 兼容软链（2026-10-26，用户提的"软链就行"是对的）**：
    `scripts/soname-compat.sh`（随 tarball 发布，install.sh [6/6] 在严格匹配失败后调用）：
    缺 `libX.so.N` 时在 `$LIB_DIR`（RPATH 首位）建 `libX.so.N → 系统里同库的其它 major`
    （候选来源 `ldconfig -p` + `LD_LIBRARY_PATH` 目录，取 major 最大者），然后
    **`ldd -r` 验证没有 `undefined symbol`** 才保留；有缺符号就**回滚软链并 exit 1**。
    要点：跨 major 是 ABI 赌注，但失败面是"加载器报 undefined symbol"（可检测），
    而不是"启动成功、功能悄悄坏掉"。单测（合成 libfoo.so.1 → 只剩 .so.2）：
    ABI 兼容时自动建链 + 程序正常；把新库的符号删掉后能抓到 `undefined symbol: foo`
    并回滚。**这条让 standard 在系统 ffmpeg 大版本升级后不会直接死**——能兼容就自动补。
  - **soname 绑定的本质**：ELF 的 NEEDED 记的是 so 名字，ffmpeg 跨大版本没有 ABI
    兼容承诺 → **不捆就必然绑定某个 soname**。根治只有两条路：捆库（= full，
    ffmpeg 12.6 MB 压缩）或静态链接 ffmpeg（Arch 不提供 .a，要自建 ffmpeg，
    体积更大且每次 ffmpeg 安全更新都要重编）。因此**对外分发用 full**；
    standard 的定位是"与构建机同源"的薄包。
  - ⚠ dev 模式 `install.sh` 与 release 包**语义不同**：dev 把构建树产物装进 `~/.local`
    （RUNPATH 指向 `build/mpv/_build`，依赖构建树）；release 包是
    `$ORIGIN/../lib/vsr-player` 相对 RPATH，自洽。用户要"正式安装"就走
    `build_release.sh` + 包内 `install.sh`。
- 分发（2026-09 重构）：**源码构建为推荐路径**——`scripts/build-from-source.sh`（依赖自检→构建→安装→记录快照）；系统库升级后重跑同一条命令即可恢复。预编译 tarball 两个变体：`build_release.sh`（standard，需系统 Qt ≥6.12——Qt 二进制兼容是单向的，构建机 Qt 6.12.0 → 真实下限 6.12；源码构建实测 Qt 6.11.2 可用）与 `--variant=full`（捆绑最小 Qt：镜像发行版布局 `<prefix>/lib/qt6/{plugins,qml}` + Qt 库在 `<prefix>/lib/`，靠 Qt 自带相对 RUNPATH 解析，**免 patchelf**；`main.cpp` 在 QGuiApplication 前探测并设 `QT_PLUGIN_PATH`/`QML2_IMPORT_PATH`）。依赖收集 = 显式核心集 + 媒体栈动态发现（libcdio/libdvd/libbluray）+ **打包时闭包自检**（未捆绑且非白名单即失败）；`--engine=<已构建引擎>` 跳过 trtexec。
- **依赖漂移检测**：`scripts/check-deps.sh [--record]` 记录构建时**系统库**快照（路径+mtime+size，排除仓库内自建产物——否则每次重建都误报），系统升级替换后提示重建；staging 目标用 `LD_LIBRARY_PATH` 模拟安装态解析。`--prebuild` 跳过旧产物漂移检查（`build-from-source.sh` 重建前用，仍检查构建前置）；VFX runtime 不在 `check-deps.sh` 内，由 `install.sh` 负责。**soname 变更导致启动失败 → 跑 `build-from-source.sh` 重建**；用户侧排查见 README「故障排查」。
- `scripts/install.sh`（用户端）：~/.local；VFX 从 **NVIDIA 官方索引 `pypi.nvidia.com`** 取**固定版本 `nvidia-vfx 0.2.1.0`**（SDK 1.3.1.0；wheel 文件名 + SHA-256 写死在脚本里；pypi.org 仅占位 sdist，2026-09 实测），curl 提取不调 pip 不改系统；**不再按索引选最新版，后续升级需显式 PR 修改常量**。已有 VFX 运行时不会自动替换；成功提取后在 `$LIB_DIR/VSR-VFX-WHEEL` 记 wheel 版本，摘要显示实际版本（未知时不伪造 0.2.0.0）。VFX ~0.6GB 不随 tarball 分发（SLA）。**VFX 可选**：下载前先显示 NVIDIA 许可提示并要求交互输入 `y`（默认 N）；拒绝、缺 curl/unzip、下载/解压失败都不中止播放器安装（下载块在子 shell 内保留失败语义，摘要不会报假成功）；非交互安装只有显式传 `--accept-vfx-license` 才自动下载（否则跳过并可在应用内补装）；下载后的许可文本保留在 `~/.local/share/vsr-player/licenses/nvidia-vfx/`。⚠️ `set -euo pipefail` 下所有探测命令（nvidia-smi / pkg-config / curl 管道）必须 `|| true` 兜底，否则"未检测到"会变成"安装静默中止"（本项目实测踩过两次）。

### AppImage 与可选 VFX 运行时（2026-12-31 落地）

- **产品语义（用户确认）**：AppImage 本体是普通播放器，VFX 是可选组件、绝不自动下载。运行期 VFX 缺失且 GPU/驱动预检通过时，启动即弹出 `Download NVIDIA VFX runtime?`（Download / Later）；Later 只关闭本次弹窗。默认只要 VFX 仍缺失，下次启动会再次提示；弹窗提供“Don't show on next startup”/“下一次启动不显示”复选框，持久化为 QSettings `vfxSkipStartupPrompt`（`VfxInstaller::skipStartupPrompt`），勾选后不再自动弹出；从 VFX 面板手动打开同一弹窗仍可取消勾选。VFX 面板始终保留下载入口，失败后弹窗有 Retry/Close。不加入本项目自己的 EULA 勾选，只说明会从 NVIDIA 下载、NVIDIA 条款适用、本应用不代用户接受条款。不要在启动时绕过这个提示或改成自动下载。
- **提示文案（用户 2026-12-31 纠正）**：不要在弹窗或 `install.sh` 的 VFX 提示里写 "Downloading it is optional" / "VFX runtime is optional"（会把核心依赖说成可有可无）。要表达“播放器不下载也能用，但 VSR/FRUC/TrueHDR 等核心功能无法启用”，并保持简短；NVIDIA 条款适用、本应用不会代用户接受的说明保留。
- **后端 = `src/client/VfxInstaller.{h,cpp}` + `ui/VfxInstallPopup.qml`**（QualityPopup/main.qml 接入）。用 QtNetwork 做 HTTPS（索引 `https://pypi.nvidia.com/nvidia-vfx/`，PyPI JSON 仅作回退）→ 固定 wheel 直下 → SHA-256 校验 → libarchive 只解包 `nvvfx/libs/*.so`、`nvidia_vfx.libs/*`、`licenses/packaging/*` → 用户目录安装；固定版本/SHA 与 `scripts/install.sh` 保持一致，改一处必须同步两处。安装路径同 install.sh：`~/.local/lib/vsr-player`、`~/.local/nvidia_vfx.libs`、`~/.local/share/vsr-player/licenses/nvidia-vfx`；写 `VSR-VFX-WHEEL`、补无版本软链（libs 装在 0644、cudart sibling 必需）。已有完整运行时不会提示/覆盖。Qt 6 TLS 后端（`plugins/tls/libqopensslbackend.so`）必须随 full/AppImage 打包，否则 AppImage 内 `QSslSocket::supportsSsl()` 为 false、预检会拒绝下载（已实测缺插件时会被拒）；full 缺失时 `build_release.sh` 直接失败，`check-deps.sh` 检查 `Qt6Network`/`libarchive ≥3.4`/TLS 插件。
- **预检**：`aiAvailable_` 为 false 时不提示、不显示下载入口（无 N 卡/无 CUDA）；GPU 用 `CudaProbe` 的 compute capability ≥7.5（Turing；VSR/TrueHDR；VFG 的 Ada/Blackwell 是启用插帧时的另一层限制）、驱动按 `nvidia-vfx 0.2.1.0` 官方口径（570.190+ / 580.82+ / 590.44+，更新的分支接受）；CA/OpenSSL 检查 `QSslSocket::supportsSsl()` + 系统证书文件路径（GUI 下载需要 `ca-certificates`）。CA 缺失时仍弹窗，但标题变为 `NVIDIA VFX runtime unavailable`，只显示原因与 Close，不出现 Download；面板的下载按钮只在预检通过时显示。`/proc/driver/nvidia/version` 读不到时不让驱动判断阻塞下载（best-effort）。
- **启动与状态**：`checkAtStartup()` 在 view.show() 后排队调用（benchmark 不调用）；`VSR_SKIP_VFX_PROMPT=1` 仅用于测试/无头跳过启动提示（普通用户不设）。安装成功由 `main.cpp` 的 `statusChanged` 连接调用 `PlayerViewModel::noteVfxRuntimeInstalled()` 复位 `vfxUnavailable_`，让 VFX 面板无需重启即可重新启用；实测同进程安装后 `vsr-status` 能回到 `mode=active`。下载期间弹窗禁止自动关闭（可 Cancel）；提交/退出时线程与临时文件有清理。
- **AppImage 打包（2027-01-01 按 AnyLinux 最佳实践重做，用户确认）**：AppImage 是公共二进制的交付形式，目标是 “Truly Work On Any Linux System”，不再是内部测试产物。`scripts/build_appimage.sh` 在**一次性标准 Arch 构建容器**（root）里用 quick-sharun + uruntime 构建；不能用 CachyOS/Ubuntu 等宿主：CachyOS 的 glibc/启动对象带 x86-64-v3，glibc 会在更老的 CPU 上报 `CPU ISA level is lower than required`（Arch 官方 glibc 是 baseline）。quick-sharun 固定 commit `441fd2fb3b2b330e9b21ac7f0d380716337e5d44`（sha256 `ed20825d…`），升级时同时改 pin 并重测。包内：glibc/loader/gconv/NSS、官方 Qt 6.12.1（随带 ICU 73）、Arch FFmpeg 9.1 + libxml2 2.15.4 + ICU 78（**ICU 73+78 两套**）、libplacebo 7.387、Vulkan loader、Mesa 用户态 GL/Vulkan/VA-API（debloated、无 libLLVM）、libva/VDPAU 客户端、libnvrtc/builtins/cudart。**宿主只保留**内核/模块/固件、NVIDIA 专有驱动（libcuda、libnvidia*、Vulkan ICD、NVDEC/NVENC 等；绝不打包）、Wayland/X11、音频服务与其他系统服务；AMD/Intel 的内核驱动/固件仍在宿主，但 Mesa 用户态随包。本应用硬依赖 Vulkan 1.4，不能 `USE_HOST_DRIVERS=1`。VFX 仍为应用自管、按需下载到 `~/.local`，不进基础包。`scripts/appimage-check.py` 是静态门禁：AppDir 内所有 ELF 的 NEEDED 必须由包内文件满足；glibc 组件齐全；不得含 NVIDIA 驱动/VFX 运行时库；所有 ELF 不得要求高于 baseline 的 x86-64 ISA。旧 `scripts/appimage-bundle-deps.py`、`scripts/appimage/AppRun`、`scripts/check-elf-abi.py` 与 excludelist 宿主边界已删除/作废。
- **AppImage 构建约束（2027-01-01 实建）**：官方 Qt 必须在 `QT_PREFIX`（默认 `/opt/qt-6.12.1/gcc_64`）；CUDA 在 `/opt/cuda`；Arch 的 libdvdread 7.1.2 破坏 mpv v0.42.0 的 `stream_dvda.c`，构建容器必须用 **7.1.1**；Mesa 要用 pkgforge debloated 包（quick-sharun 拒绝带 libLLVM 的 libgallium）；GNOME glycin 会被 gdk-pixbuf2 拉进来（Arch 硬依赖），其 heif loader 需要 `libheif`，否则静态闭包检查失败。脚本会安装到容器 `/usr`，因此有容器/root 保护检查。
- **AppImage 的 `--` 语义（2027-01-01，用户确认按上游约定处理）**：uruntime 把命令行里的第一个 `--` 当作它自己的选项分隔符消费掉（上游从 v0.7.0 起、当前 v0.8.5 都如此；`docs/USAGE.md` 写明分隔符由 runtime 消费，源码是 `remove_runtime_separator`）。因此 **AppImage 下传 mpv 选项必须写 `-- -- <mpv-opt ...>`**；安装版和直接 AppDir 运行仍用单个 `--`。`Options.cpp` 在 `APPIMAGE` 环境变量存在时由 `--help` 和未知选项错误给出提示；`wiki/Usage*`、`wiki/Installation*`、`wiki/Development*` 已记录。**不要为此维护自定义 runtime**（用户已选按上游约定），也不要恢复“未知 `--xxx` 透传”的旧提案。
- **Vulkan 共享实例 / X11–Wayland（仍有效）**：按 loader 可用性同时启用 Wayland 以及 XCB/Xlib surface 扩展（`VulkanContext.cpp`）。只启用 Wayland 时，Qt 的 xcb 平台会报 `Failed to find vkCreateXcbSurfaceKHR`。`QQuickView` 的 QML 覆盖层可用 RPC `grab-window` 截图；相关功能已在 xcb + Xvfb 下验证过。
- **不提供软件 Vulkan / 无 GPU 回退（2027-01-01 实测，用户确认）**：`VulkanContext::init()` 硬性要求 `VK_KHR_swapchain` + `VK_KHR_external_memory_fd` + `VK_KHR_external_semaphore_fd`。lavapipe/llvmpipe 缺 `VK_KHR_external_semaphore_fd`，即使设 `SHARUN_ALLOW_SYS_VKICD=1` 也在 `pl_vulkan_create` 失败；默认 AppImage 更不会暴露宿主 Mesa ICD（`no physical devices`）。无 GPU 的软件渲染对播放器没有意义，因此不做软件 Vulkan 回退，也不放宽这些扩展要求；用户文档要求硬件 Vulkan 1.4 GPU。测试机器：Ubuntu 24.04 容器安装 Mesa 25.2.8 lavapipe。
- **AppImage 与 standalone 的 VFX 路径完全相同**（`~/.local/lib/vsr-player`、`~/.local/nvidia_vfx.libs`、`~/.local/share/vsr-player/licenses/nvidia-vfx`）：在已有 VFX 的 HOME 下启动 AppImage 会被判为“已安装”，不弹启动提示；宿主测试用隔离 HOME（只改 `HOME`/`XDG_*` 到 `build/scratch`，别动真实 `~/.local`）。不要为测试移动整个 `~/.local/lib/vsr-player`（其中还有 standalone 的 libmpv/FFmpeg/Qt）；若必须在真实 HOME 下测试，只备份并临时移走 VFX 库和 `~/.local/nvidia_vfx.libs`，测试后还原。

### 右键菜单分组 / 空状态 / 打开入口（2026-11-15）

**菜单结构**（`ContextMenu.qml` 的 `items`，用户 2026-11-15 定）：
`文件`（打开… ▸ 文件/文件夹/URL；删除文件）→ `播放列表`（添加… ▸ 文件夹/文件；
从播放列表移除）→ `首选项`（界面 ▸ …）→ `轨道` → `画面处理` → `3D` → `关于` → `退出`。
二级项支持右侧快捷键提示（行上写 `hint`，`SubRow` 渲染成灰字；主菜单同款）。

⚠ **无目标时默认「禁用」而不是「隐藏」**（用户 2026-11-15；「界面」菜单的第二个
toggle = **「隐藏无效菜单项」/ Hide invalid menu items**，`menuHideInvalid`
默认 **false**，打开才退回隐藏——用户 2026-11-15 定的口径：**"无效"**（此刻
不成立/用不了）+ 宁可长一点也要准确；不要换成"禁用"（暗示功能被关掉）、
"不可用/未激活"（前者不精确、后者在 UI 术语里多指窗口/焦点）：条目写 `enabledWhen`（而不是
`visibleWhen`）→ 行**仍然占位**、文字/图标变灰
（`#5a5a5a`）、不参与悬停/键盘/点击（委托 `enabled: usable` 会传播到
HoverHandler/MouseArea/延迟控件），分组标题保持可见。`visibleWhen` 只留给
「这一行根本不该出现」的场合（当前没有）；`rowFocusable()` 同时看
`itemShown` 与 `itemEnabled`，键盘不会停在灰行上。

**空状态的两态扩展（2026-11-15）**：`PlayerViewModel.mediaPhase`
（`0 idle` / `2 playing` / `3 failed`，由 RPC `get-media-phase` 可读）驱动同一张卡片：
- `idle`：dropzone + 打开文件/文件夹/URL + 「继续上次播放」；
- `failed`：标题「无法播放」+ 原因（「无法打开该文件/该网络流」），行 = 三个打开入口 +
  **网络源才有「重试」**；**不显示「继续上次播放」**（只会再失败一次）；失败时置黑画面。
- ⚠ **曾经做过 `opening`（「正在打开…」）已删除**（用户 2026-11-15 要求）：载入耗时不可
  准确观测——切换文件时 `fileLoaded_` 一直是 true（`setFileLoaded` 去重），目录展开也不
  保证按预期发事件，卡片会卡住不消失。现在打开动作只做两件事：记住重试目标、把上一次的
  failed 清掉（`fileLoaded_` 为真则保持 playing，避免闪卡片）。

**空状态**（`ui/IdleScreen.qml`）：没有活动文件时在中央显示 dropzone 面板——
"把文件拖到这里 / 或使用下面的方式打开" + 三行快捷入口（文件/文件夹/URL，
带快捷键）+ 有可续播列表时多一行「继续上次播放」。真正的拖放落点仍是
**窗口级 DropArea**（`main.qml`），IdleScreen 只做引导；`dragActive` 由
`dropArea.containsDrag` 传入，拖入时边框变 `#ffcc00`。任何 popup 打开时
空状态让位（`!uiLayer.anyPopupOpen`）——菜单是半透明的，后面透出面板文字会显脏。
无媒体时 `CenterPlayBtn` 隐藏（同一区域让给空状态；续播入口在面板里）。

**右上角「打开」按钮已移除**（用户 2026-11-15：与右键菜单/快捷键冗余）：
`TopBar.qml` 不再有按钮/`openMenuRequested`，`ui/OpenMenu.qml` 与
`main.qml` 的实例一并删除；打开入口 = 右键菜单「文件 → 打开…」+ 快捷键
（Ctrl+O / Ctrl+Shift+O / Ctrl+L）+ 拖放 + 空状态面板。

**测试**：`test_hotkeys.py` 的「Home 到第一行」不再假设索引 0——用
`rpc.menu_state()["rows"]`（逐行 y/h/vis）取**第一个可聚焦行**（h≥30 且可见；
表头 h=26、分隔线 h=1）。

### 应用图标与「关于」弹窗（2026-11-16）

- **菜单入口**：右键菜单最后一段 `关于` → `退出`（`ContextMenu.items` 里
  `{icon: "󰋽" /* mdi-information-outline U+F02FD */, text: qsTr("About"), sig: "aboutRequested"}`；
  新增条目要同步改三处：signal 声明 + items 数组 + `main.qml` 的 handler）。
- **弹窗** `ui/AboutPopup.qml`（`PopupBase`，modal 居中、无遮罩）：96px 图标 + 软件名 +
  `版本 %1`，分隔线下面两列信息表 `许可协议` / `仓库地址`（地址可点 → `Qt.openUrlExternally`，
  悬停变强调色 `#ffcc00`）。
- **版本号单一来源 = 根 `meson.build` 的 `project(version:)`**：
  `src/client/meson.build` 用 `configure_file` 生成 `vsr-version.h`（`VSR_VERSION`），
  `main.cpp` 再 `QGuiApplication::setApplicationVersion()` + 给两个窗口的 rootContext
  设 `appVersion`。发版只改 meson 那一处；**不要在 QML 里另写一串版本号**。
- **图标**：`resources.qrc` 用 `<file alias="vsr-player.png">../../data/vsr-player.png</file>`
  把桌面图标那份 PNG 内嵌进来（rcc 允许 `../` 相对路径；已验证可编）。所以换图标
  只需改 `data/vsr-player.svg` + 跑 `scripts/render-icon.sh`，弹窗自动跟着变。
- **许可 / 仓库**：`GPL-2.0-or-later`（README 写 "GPLv2+"）与
  `https://github.com/zhangmq/vsr-player` 写在 `AboutPopup.qml` 的只读属性里；
  改许可/搬家要同步 README、LICENSE、`data/vsr-player.desktop.in`。
- ⚠ **QML 布局坑（踩过）**：`Row`/`Grid` 的子项里用 `MouseArea { anchors.fill: parent }`
  会与 Row 的隐式尺寸形成**循环依赖** → 该格算出 0 宽、**整行不渲染**（现象：信息表里
  "仓库地址" 那行整格空白，日志无任何 warning）。点击区要包一层 Item：
  `implicitWidth: row.implicitWidth; implicitHeight: row.implicitHeight; width: implicitWidth; height: implicitHeight`
  再让 MouseArea 填这个 Item。同理，`Row` 子项**不要写** `anchors.verticalCenter`。

### 按键 / 快捷键（键位表，2026-11-03 重构）

**唯一来源 = `src/client/Keymap.cpp` 的表**（58 行 / 48 个动作）；执行 =
`src/client/KeyRouter.cpp`（`qApp->installEventFilter` 的应用级过滤器）。
**不再有** QML `Shortcut`（改版前 main.qml 35 条、两个窗口各注册一份）、
`QShortcut`（main.cpp 的 `Qt::ApplicationShortcut` 兜底已删）、菜单里那份
偏移键映射（ContextMenu.qml 现在只查表）。改一个键 = 改表中一行。

表的模型是**动作 id × 上下文**，一行 = `{id, seqs, scope, owner, handler,
popupOk, allowRepeat, helpKey}`：

| 字段 | 取值 | 含义 |
|---|---|---|
| scope | `both` / `2d` / `3d` / `menu` | `2d` 在 3D/单眼态失效；`3d` 只在 3D/单眼态生效；`menu` 给菜单导航 |
| owner | `shortcut` / `filter` / `menu` | 派发路径。`filter` 与 `shortcut` 都是同一过滤器，只用于表达"这是 3D 态专用键" |
| handler | `cpp` / `qml` / `swallow` | `cpp` = KeyRouter 直接调 viewModel/stereo；`qml` = 发 `actionRequested` 给 UI（对话框/面板/菜单）；`swallow` = 只吞键（3D 的 Esc） |
| popupOk | bool | 弹窗打开时仍派发（只有 6 个延迟动作；必须是 `cpp` —— 自检会拦） |
| allowRepeat | bool | 按住是否重复触发（seek/音量/延迟 = 是；截图/删除/全屏 = 否） |

- **弹窗门控是全局的**：`PopupRegistry`（`PopupBase.qml` 里 `Component.onCompleted:
  popups.watch(root)`，挂在 `opened` 属性变化上——不能写 `onOpened:`，那会被实例
  自己的 `onOpened: uiLayer.closeOtherPopups(...)` 覆盖掉）。弹窗打开 → 过滤器
  整体让位（Esc 关弹窗、输入框打字、菜单导航由 ContextMenu 的 `Keys.onPressed`
  处理，它调 `keys.menuAction()`/`keys.trigger()`，同一张表）。
  ⚠ 旧的 `uiLayer.anyPopupOpen` 是**每窗口**的，3D 下两个窗口并存时另一个窗口
  的动作照样生效（"菜单开着按 V 还切字幕"就是这一类），现在只用它做 auto-hide。
- **两窗口只有一个执行**：`main.qml` 的 `handlesActions = stereo.active === controlMode`
  （2D 主窗口 / 3D 桌面 control 窗口）。presentation 窗口只出画面。
- **mode3d = `stereo.active() || eyeMode != 0`**（单眼 2D 也走 3D 键位分支，
  与改版前的过滤器一致）。
- **归一化（`keymap::normalized`）**——这几点都是踩过的坑：
  - `QKeySequence("z")` 与 `"Z"` 完全等价（key 0x5A + 无修饰）→ Shift 必须显式写
    `"Shift+Z"`；表里若同时写 `z`/`Z`，重启自检会报重复。
  - 符号键的 Shift 已编码在键值里（`Shift+=` 报的是 `Key_Plus`）→ 比较时忽略
    Shift，所以 `Ctrl++` 与 `Ctrl+Shift+=` 是同一个手势；`Ctrl+=` 单独一行作别名。
    字母/数字/功能键保持严格比较（否则 `Ctrl+O` 与 `Ctrl+Shift+O` 撞车）。
  - `Shift+Tab` 是 `Key_Backtab` → 归一成 `Tab+Shift`。
  - 小键盘修饰位（`KeypadModifier`）一律去掉。
- **自检**：启动时跑 `keymap::selfCheck()`（空 id / 序列解析失败 / 同上下文重复按键），
  失败打 `MLOG_ERR` + `keymap: N bindings, self-check FAILED`。
- **加一个新键的三步**：① 表里加一行；② `cpp` → 在 `KeyRouter::exec()` 加分支，
  `qml` → 在 `main.qml` 的 `runAction()` 加分支；③ `./scripts/precommit.sh`
  （T1 会检查"表里有动作但没人实现""QML 里引用了表里没有的 id"）。
- **3D 下 Esc 只由键位表负责**（2026-11-03）：`StereoView`/`ControlView` 里原先
  还有一层"3D 时在 window event 里吞 Esc"的兜底——它会**抢在弹窗之前**把 Esc 吃掉，
  于是 3D 会话里右键菜单的 Esc 关不掉（实测：`ctxVisible` 一直是 1）。已删除，
  现在 3D 无弹窗 → `escape-swallow` 吞掉；有弹窗 → 过滤器让位、菜单自己关。
- **退出只有一条路径**（2026-11-03 用户报"3D 下 Ctrl+Q / 菜单 Quit 只关掉眼镜
  窗口、应用还在"）：`quitApp()`（`main.cpp`）= 置 `g_quitting` → 若 3D 活跃先
  `stereo.stop()` → `QCoreApplication::quit()`。键盘 `quit` 动作与右键菜单 Quit
  都走它（QML 里用 `keys.quitApplication()`，**不要** `Qt.quit()`——QQuickView 的
  QQmlEngine 没把 quit 信号接到 QCoreApplication，那是 QQmlApplicationEngine 的
  行为，`Qt.quit()` 在 `QQuickView` 里什么都不做）。
  ⚠ 为什么必须先 stop 3D：Qt 的 quit 会给窗口投 CloseEvent，而 presentation 的
  `closeEvent` 会"3D 活跃 → `e->ignore()` + `stereo->stop()`"——那次拦截会把 quit
  吃掉。`closeEvent` 里另有 `g_quitting` 短路（退出中直接接受关闭）。
- **键位测试注入（`KeyRouter::injectKey`）在 3D 下定向到桌面 UI 窗口**，不用
  `QGuiApplication::focusWindow()`：弹窗开关会让焦点在窗口间跳，测试会偶发
  "按键没派发"（实测 3D 下 Enter 偶尔不进菜单）。真实按键同理只会到 control 窗口
  （presentation 带 `WindowDoesNotAcceptFocus`）。
- **两窗口只执行一份 QML 动作**：3D 下 QML 动作（`P`/`Menu`/对话框）只在桌面
  control 窗口执行（`handlesActions`），presentation 窗口不重复执行——
  RPC `get-control-state` 才能看到它（`get-menu-state` 读的是主窗口）。
- **日志**：每次派发打 `MLOG_VERBOSE`（`VSR_LOG_VERBOSE=1` 才出）：
  `key: z -> sub-delay-down (popup=0)`；RPC `key-log` 读同一份记录（含 scope/mode）。

## 环境速查

- GPU：RTX 5060 Ti（Blackwell sm_120）；驱动 615.78.08（2026-10-17 实测）；KWin Wayland 6.8.0（纯 Wayland，无 X11）。显示器 DP-3 = LG ULTRAFINE 27" 4K：EDID 含 ST2084、峰值 400 nit、基色≈DCI-P3（HDR 可在 KWin 里开）
- Qt 6.12.0 / C++20 (GCC 13+) / Meson / FFmpeg 9.0 / TRT 11.2.1.2（pacman）
- 测试文件：`input/`（catlove_720p.webm、Jellyfish 1080p h264/h265、goose_480p、heya 等）
- **软件解码能力（2026-10-26 实测，i5-14600KF）**：`input/Fallout … 2160p … H265`（3840×1600
  HEVC Main10 HDR，24fps）用 `--benchmark --scale off -- --hwdec=no` 跑出 **176 fps**
  （约 7.3× 实时，CPU 约 5.6 核）；`ffmpeg -benchmark` 独立对照 **208 fps / 8.66×（≈7.4 核）**。
  同文件 `--scale 2`（4K→7680×3200）46.8 fps、`--fruc 60` 168 fps、`--scale auto` 176.9 fps
  （benchmark 无窗口 → auto 判定 1× 直通）、`--fruc 120`（4K→120fps）**168.3 fps**。
  结论：**4K 软解在本机有 7–8× 余量 → 4K60（2.9×）甚至 4K120（1.4×）都不缺解码能力**，
  4K 内容播放时 `scale=auto` 天然是 **1× 直通**（VSR 不参与，无额外成本），所以
  "4K 播放"在本机**没有瓶颈**。（`--scale 2` 的 46.8 fps 只是人为构造的 4K→8K 压力测试，
  真实场景不会出现——4K 已经到头了，没有上采样需求。）
  所以 1080p×2 的 MVC（≈2×1080p H.264 ≈ 4.1 Mpx/帧）更是远在余量内，连假设的 4K MVC
  （2×4K 解码 ≈ 88 fps 等效）在 CPU 侧都够 24fps。
- 复现命令：`./build/src/client/vsr-player --fruc 60 input/goose_480p.webm`；RPC socket `/tmp/vsr-player.sock`
- benchmark：`./build/src/client/vsr-player --benchmark [--scale off|auto|2|3|4] <video>`（无 UI，`all=no`，END_FILE 判定结束）；短文件启动开销会低估吞吐 ~35%，用 ≥100s 文件取稳态。benchmark 启动时立即关闭 preview worker（`setPreviewEnabled(false)`），避免第二个解码/缩略图进程污染测量（2027-01-01）
- 解码规则：AV1/H.264/HEVC/VC-1（wmv3/vc1）/MPEG-1/MPEG-2/MJPEG/MPEG-4 一律 native decoder + CUDA hwaccel（get_format，mpv 显示为 `nvdec`）；**永不用 `*_cuvid`**（surface 管理 bug → 周期重复帧）。⚠️ 白名单补全史（patch `src/mpv/video/decode/vd_lavc.c`）：2026-08-18 默认 hwdec-codecs 漏 wmv3（软解 core 99.7% CPU + 掉帧，加后硬解 CPU 10% 0 掉帧），实测 mpeg2video/mpeg1video/mjpeg 硬解生效已加入；2026-12-27 补加 mpeg4——native mpeg4 + CUDA hwaccel 实测正常（`Decoder format: cuda[nv12]`），同一 1280×720 Xvid packed B-frames 样本前 120 帧 hw/sw PSNR y=64.47/u=80.69/v=72.59（avg=66.04）dB、0 错帧。⚠️ 先前“mpeg4 probe 失败（`decoding to AV_PIX_FMT_NONE`）”的结论不成立：`--vo=null` 下 native hwdec 无法创建设备（`Could not create device`），必须用能提供 GPU 上下文的 VO（gpu/vulkan）复测；h263/h263p 仍未测。白名单继续保留（mpv 上游 v0.42/master 默认同样保留，且不含 mpeg4；本项目只加已验证 codec，不设 `all`）。

## 调试工具/关键路径

- OSD FRUC 状态行 + stderr `[mpv status]`（fruc-status 每 30 帧，`MSGL_STATUS` 通道，mpv 补丁 `src/mpv/common/msg.c`）
- RPC 热切换：`{"command":["command","vf-command","rife","fps","X"]}`、seek（socket `/tmp/vsr-player.sock`）
- VSR 帧对截图（正式调试命令）：`vf-command @vsr dump-both <in.png>|<out.png>`——同一处理帧的 VSR 输入/输出双侧 PNG（mpv 自带 screenshot 只截 filter 后帧，不能截 VSR 输入）
- 渲染节拍：`VSR_LOG_VIDEO=1` + stderr 时间戳；帧序列提取：untimed benchmark + each-frame 截图（暂停+截图不可靠，retained 旧帧）
- ⚠ **`get-render-stats` / OSD 的 `rendered` 暂停后必为 0**（2026-12-14 自己踩了一次，误判成 bug）：
  `pause` 属性观察器只要值翻转（暂停或恢复）就 `resetSegmentCounters()` → `renderedFrames_.store(0)`；
  且 `notifyFrameRendered()` 在 `!playing_` 时**故意不计数**（暂停时 mpv 的 OSD 重绘/重复帧也
  产生 `uf>0`，计数会与 `osd-msg1` 推送自激，实测每秒虚增 10 帧）。**要读计数必须播放中读**
  （.245 实测：播放 6s→23、8s→42、一暂停→0）。`paint`/`updates`/`swaps` 不受影响。
  另：`mpv_render_context_update()`（`vo_libmpv.c:472`）只读 `ctx->next_frame`、**不消费**，
  所以 `requestRender()` 与 `updatePaintNode()` 各调一次不会互相偷帧 flag（曾经误以为会）。
- **读回真实 OSD 文本**（无需截图/目检）：`--benchmark` 启动会调 `showOsd()` → OSD 文本被推给 mpv 的
  `osd-msg1`（普通模式只在 OSD 可见时推）→ `{"command":["get_property","osd-msg1"]}` 经 RPC 读回。
  2026-10-18 用它验证 OSD 标签 i18n（中文/英文标签一眼可见）
- 关键文件：`src/mpv/video/filter/`（vf_vsr.c/vf_rife.c/vf_hwup.c/vsr_proc.c/rife_proc.c/rife_trt.cpp/cuda_shared.h/yuv_to_rgba.*）；`src/client/`（main.cpp/MpvController/PlayerViewModel/Video.cpp/Options.cpp/RpcServer.cpp）
- 视觉问题数值化：`tests/verify_frames.sh`（baseline/test 两阶段 PSNR）——无 baseline 不改代码
- **热键自动化**（2026-11-03）：`tests/hotkeys/check_keys.py`（T1，静态：编译真实
  `Keymap.cpp` 用 Qt 自己的 `QKeySequence` 解析，断言无重复/无未实现动作/键位没回流
  QML/关键键位仍在；进 `precommit.sh` 第 1 步，无显示器也能跑）+
  `tests/hotkeys/test_hotkeys.py`（T2+T3，自己起播放器、用 RPC `key <序列>` 注入真实
  按键：窗口级键、三种菜单键、弹窗让位、菜单状态机、单眼态 3D 分支）。RPC 侧钩子：
  `key` / `key-log` / `clear-key-log` / `get-keys` / `get-focus` / `menu-key` / `open-menu` /
  `get-menu-state`（`cur=` 是 edition 索引，导航那个是 `cur=N(行名)`）、
  `get-screens` / `get-stereo`（映射 + 控制器状态 + presentation 落点）/
  `get-control-state` / `warp-pointer`。
  **真 3D 会话**：`tests/hotkeys/test_stereo_keys.py`（需要 ≥2 块屏，把副屏当眼镜屏；
  会 hide→全屏搬窗口，所以不混进日常那份）——S1 进入 3D（presentation 满屏落在目标屏、
  映射变 active）、S2 全部 3D 键（`H/J/K/L/Tab/A/Space/←→/↑↓/Ctrl+←→`，逐项验证
  帮助/布局/眼序/全半/暂停/seek/音量/切集）、**S2b 眼睛映射视觉验证**（用"左红右蓝"
  的 SBS 片源抓 presentation 窗口，ffmpeg 逐半取平均色：左眼红/右眼蓝，`K` 后互换）、
  S3 两窗口派发（`P` 只开桌面窗口的列表、菜单开在桌面窗口、3D 下 Esc 吞掉但弹窗优先）、
  S4 退出恢复（回原屏 1280x720、键位回 `scope=2d`）、
  S5 3D 下菜单 Quit 必须真的退出进程。共 91 项，跑两遍全绿。
  `harness.py` = 两个脚本共用的断言/进程/轮询件（`nudge` 处理连续 seek 门控、
  `settle` 处理异步投递的陈旧读）。
  **菜单类 RPC 必须定向到"当前 UI 窗口"**（`RpcServer::uiWindow()`：3D → control
  窗口，2D → 主窗口）：`open-menu` / `menu-key` / `get-menu-state` / `stereo-picker`
  都用它。曾经直接用 `win_`（主窗口）——3D 下菜单会开到眼镜屏上（用户 2026-11-03
  报"右键菜单跑到眼镜窗口"，实际是我用 RPC 在 presentation 窗口开的）。
  `get-menu-state` 可选参数 `player` 读主窗口那份（断言"眼镜窗口那边什么都没发生"）；
  `get-screens` 的每项带 `primary` 标记。
  ⚠ **XR 眼镜就是一台普通显示器**（用户 2026-11-03 明确："跟我的副屏没有本质区别"）：
  副屏当眼镜屏跑出来的结论直接适用，差别只在面板宽高比（眼镜 3840×1080 → 每眼
  1920×1080；4K 副屏 → 每眼 1920×2160，只影响 contain 后的填充比例）。
  不需要"戴上看一次"这类额外验收。
  ⚠ **3D 测试的目标屏别选主屏**（用户 2026-11-03 提醒）：control 窗口的落点逻辑
  本来就假设"眼镜屏是另一块"，选主屏会让 control 无处可去，测出来的现象不代表
  真实使用。脚本默认挑**非主屏**，`--screen` 可覆盖（覆盖成主屏会打印警告）。
  ⚠ 菜单/弹窗**悬停即改当前行**：脚本会先用 `warp-pointer <x> <y>`（窗口相对，
  内部 `QCursor::setPos`）把鼠标挪到窗口右下角，否则用户鼠标恰好压在菜单上时
  "刚打开时没有当前行"这类断言会随机失败（2026-11-03 实测 cur=13）。
  ⚠ `grab-window` 是投递到 GUI 线程异步写文件的（测试里要等文件大小稳定再读，
  否则交给 ffmpeg 的是半张 PNG → exit 69）。
  ⚠ **RPC 线程不许读 QML 属性**：读属性会求值绑定（跑 JS），非 GUI 线程求值 QML →
  `QV4::ExecutionEngine::qmlContext()` 拿空上下文 → SIGSEGV（2026-11-03 实测 core：
  `QQmlBinding::evaluate → resolveQmlContextPropertyLookupGetter`，`get-menu-state`
  高频轮询几分钟内必踩）。所有 QML 侧快照一律 `Qt::BlockingQueuedConnection` 投到
  GUI 线程读（见 RpcServer.cpp 的 menuDebugInfo/keyLog）。
- **gdb 调试**（C/C++ 崩溃/卡死）：`gdb -batch -ex run -ex bt <binary>`（崩溃看调用栈；卡死看线程）——SIGSEGV→bt 定位非法访问；SIGABRT→bt+寄存器看 assert 条件；卡死→bt 看所有线程在等什么。通用排查流程见 `~/.dsh/AGENTS.md` 调试方法论

## 待实现需求（用户已提出，**暂缓、不要动手**）

### 单眼 2D 输出（vf_eye，**已实现 2026-10-27**）

**需求**：不看 3D 时，主窗口按**单眼正常画幅**满屏播放，且**超分按单眼算**
（VSR 输入 1920×1080，不是整帧 SBS）。

#### 实现

- **新滤镜 `vf_eye`**（`src/mpv/video/filter/vf_eye.c`，CUDA 零拷贝，仿 `vf_rot`）：
  - 选项 `mode=off|left|right`、`layout=sbs|tab`、`half=0|1`；
  - **全幅 = 1:1 拷贝裁半幅**；**半幅 = 裁半幅 + 沿 split 轴重采样回自然画幅**
    （SBS 半 960×1080 → 1920×1080；TAB 半 1920×540 → 1920×1080）。
    Y 用双线性（scale=1 时退化为精确拷贝），UV 用最近邻（NV12/P010 的 U/V 是
    pair，不能把 pair 当整数插值——进位会串）；
  - 输出帧尺寸 = **单眼画面**：`sbs 全 →(W/2,H)`、`sbs 半 →(W,H)`、
    `tab 全 →(W,H/2)`、`tab 半 →(W,H)`；hwctx 按输出尺寸自建
    （借用源尺寸会错乱/崩溃——`vf_rot` 的旧坑）；
  - 运行期命令：`vf-command eye <off|left|right>` / `vf-command eye stereo <sbs|tab> <full|half>`。
- **链上位置**：`hwup → eye → rot → vsr → truehdr → vfg`（`vfOption()` 的**三个 return
  分支**都插入了——VFG 主链、`--fruc-order pre` 链、RIFE 链；漏一个就会出现
  "eye 滤镜根本不在链上"而 vf-command 静默失败）。
- **⚠ 半幅必须真拉伸，不能只设像素宽高比**：底栏「画面比例」用 mpv
  `video-aspect-override`，一旦用户设了固定比例就会覆盖 p_w/p_h → 半幅被压扁；
  而且 `vf_vsr` 的 `scale=auto` 按帧 w/h 算倍率（960×1080 会算偏大）。
  烘焙成标准单眼帧后，比例/旋转/VSR auto/VFG 全按普通 2D 工作，客户端零特例。
- **客户端**：`PlayerViewModel::setEyeState(mode, layout, half)`（layout/half < 0 =
  保持当前值）；链串带 `@eye:eye:mode=…:layout=…:half=…` 初值；
  `syncVfOptions()` 与 `replayStereoMap()` 都会重放（**链重建抹运行期 vf-command**）。
- **非 CUDA 路径的单眼输出**：没有 `vf_eye`，改用 mpv VO 的 `video-crop`（裁出左/右
  或上/下半幅；官方文档明确支持 hwdec）＋ `video-aspect-override` 换算
  （`PlayerViewModel::applyEyeCrop()` / `applyAspect()` 的 `eyeMode` 分支）：
  - `full`：裁出的半幅就是源眼。`aspect=no` 不覆盖；用户选每眼比例 R 时整帧覆盖值
    用 `R*2`（sbs）/`R*0.5`（tab），使裁后眼按 R 显示；
  - `half`：源眼被压扁，整帧覆盖值用 `N*2`/`N*0.5`（N = 源整帧宽高比）；连 `no`
    也要合成这个值才能还原眼画幅（CUDA 路径因 `vf_eye` 真拉伸，`no` 保持 `no`）；
  - `applyEyeCrop()` 同样在 `FILE_LOADED` 强制重放，保证换片后每眼裁剪生效；
    `applyAspect()` 在 `setEyeState`/`setStereoMap` 里与 AI 可用性
    无关地调用（非 CUDA 也需要 3D/单眼的每眼比例换算）；
  - 缩略图单眼裁剪不再用 `aiAvailable_` 把关（`PreviewThumbnailer` 自己的 lavfi crop
    与 AI 无关；之前非 CUDA 的缩略图不会跟随单眼）。
- **UI**：右键菜单一级的「3D」小块 = 三条入口
  **输出方式**（关闭 / 眼镜 3D / 单眼 2D）、**片源格式**（左右·全/半、上下·全/半）、
  **输出选项**（左眼 / 右眼）；输出方式里第三项文案 = **2D 输出**（不是"单眼 2D"）。
  ⚠ **三条目彼此独立，不做联动**（2026-10-27 用户明确要求）：
  - 不加 `visibleWhen` 隐藏、不按模式切标签、不因某个选项自动改另一个选项；
  - 输出选项只写"单眼输出用哪只眼"这一个独立状态 `eyePref`（0=左 1=右），
    即使输出方式是"关闭"也能选（下次进单眼模式生效）；
  - 唯一不可避免的耦合是"输出方式"本身是个三态开关：选眼镜 3D 会 `stereo.start`
    （并 `stereo.stop()` 掉单眼）、选单眼 2D 会 `stereo.stop()` 并开单眼——
    这是模式切换的语义，不是跨选项联动。
  - 眼镜模式下的"交换眼序"只由 `K` 快捷键控制，不放进菜单。
- **快捷键**：`J`/`L`（布局、全半）、`K`（眼镜=交换眼序 / 单眼=换眼）在**两种模式下都生效**；
  `A`/`Shift+A` = 画面比例循环（列表照抄 mpv，见下）——3D 下也能用（戴眼镜直接调）。
- **片源格式自动判定**：按**原生像素尺寸**（`video-params/w,h`，不能用 aspect——会被
  override 污染）：宽/高 ≥ 2.6 → 左右·全；**≤ 1.25 → 上下·全**（1920×2160 = 0.889；
  4:3 = 1.333 不会误判）；其余不猜（半幅无法从尺寸区分）。结果经**粘性属性**
  `sourceLayoutHint` 给 QML（判定可能发生在 QML 就绪前，`Component.onCompleted` 补应用）。
- **布局/全半是片源属性，但"不跨会话保留"**（用户 2026-10-27 定；要做按文件保存才会持久化）：
  `StereoController` 构造时一律 `layout_=0 / half_=false`，**不读也不写** `stereoLayout`/
  `stereoHalf`；`main.cpp` 启动时用独立 QSettings 一次性清掉旧版本遗留的这两个键
  （放在最前面 + `sync()`：两个控制器各有 QSettings 缓存，从别处 remove 会被它们
  随后的 sync 写回去）。打开文件时的自动判定仍然生效（只在内存里改）。
  `start()` 也不重置（进 3D 不该清掉当前片源格式）。
- **RPC**：`set-eye off|left|right [sbs|tab] [full|half]`、`get-eye`、
  `get-video-size`（滤镜链输出帧尺寸，验证裁切/倍率不用截图）、
  `get-source-format`（layout/half/eye/hint 状态）。

#### 验证（headless，`--benchmark` + RPC，不需要上屏）

| 操作 | `get-video-size` |
|---|---|
| SBS 3840×1080 整帧 | 3840×1080 |
| `set-eye left sbs full` | **1920×1080** |
| `set-eye right sbs full` | **1920×1080** |
| `set-eye left tab full`（对 3840×1080） | **3840×540** |
| `set-eye left sbs half` | **3840×1080**（拉回帧尺寸） |
| TAB 1920×2160 + `set-eye left`（自动判定 layout=tab） | **1920×1080** |

#### ⚠ 构建陷阱（踩过）

`ninja -C build` **不会**重编 `src/mpv/` 的 overlay：libmpv 由 `scripts/build_mpv.sh`
单独构建（输出 `build/mpv/_build/libmpv.so`，370 个目标）。改了滤镜必须：
`./scripts/build_mpv.sh && ninja -C build`。否则表现为"代码明明改了、链里没这个滤镜"。
另：新增 QML 文件必须登记进 `src/client/resources.qrc`，否则启动即失败（QML 类型不存在）。

## 相关文档

- `README.md`/`README_zh.md`（功能/构建/分发/CLI）、`docs/`（设计记录与参考索引）。调试守则/方法论在 `~/.dsh/AGENTS.md`（全局）
- **`docs/memory/`** — 历史调研/调试记录（源自 Claude Code 会话记忆，筛选保留 6 个知识类主题 + `README.md` 索引；过程性/过期记录已移除）。⚠️ 部分内容已过时（如 RIFE 4.25、闪回未解决），引用前对照代码，以本文件为准
