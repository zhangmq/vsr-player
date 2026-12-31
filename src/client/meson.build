# vsr-player Qt Quick client — video playback via mpv + QSGRenderNode compositing
qt6 = import('qt6')

qt6_dep = [
    dependency('Qt6Quick'),
    dependency('Qt6Gui'),
    dependency('Qt6Core'),
    # VfxInstaller downloads the optional NVIDIA VFX runtime and checks TLS
    # support/CA trust availability before offering the download.
    dependency('Qt6Network'),
    # 只为 QQuickStyle::setStyle()：把 Controls 的 style 钉死（见 main.cpp）。
    # 不钉的话，KDE 会话里的 QT_QUICK_CONTROLS_STYLE=org.kde.desktop 会让
    # 我们按 Basic 调的控件（播放列表滚动条等）换成另一套 metrics/外观。
    dependency('Qt6QuickControls2'),
]

# QtDBus：播放期防息屏走会话总线 org.freedesktop.ScreenSaver（SessionIdle.cpp）。
# 可选依赖——缺失时不定义 HAVE_QTDBUS，该功能降级为 no-op（只警告一次）。
qt6_dbus = dependency('Qt6DBus', required: false)
if qt6_dbus.found()
    qt6_dep += qt6_dbus
    add_project_arguments('-DHAVE_QTDBUS', language: 'cpp')
endif

# FRUC（插帧）后端编译期分支——仓库根 option `fruc_backend`（默认 vfg）。
# 二选一宏：FRUC_BACKEND_VFG（VFX SDK VFG）/ FRUC_BACKEND_RIFE（TensorRT
# RIFE，保留但冻结）。客户端所有与后端耦合的名字/语义集中在
# src/client/FrucBackend.h（滤镜名、状态行前缀、CLI 合法值、UI 档位）。
if get_option('fruc_backend') == 'rife'
    add_project_arguments('-DFRUC_BACKEND_RIFE', language: 'cpp')
    message('FRUC backend: rife (legacy TensorRT RIFE)')
else
    add_project_arguments('-DFRUC_BACKEND_VFG', language: 'cpp')
    message('FRUC backend: vfg (NVIDIA VFX SDK VideoFrameGeneration)')
endif

vulkan_dep     = dependency('vulkan')
libplacebo_dep = dependency('libplacebo')
# VfxInstaller extracts only the runtime libraries/license files from the
# NVIDIA wheel (zip) without depending on a host unzip binary.
libarchive_dep = dependency('libarchive', version: '>= 3.4.0')

# ── Shader compilation ─────────────────────────────────────────────────
glslc  = find_program('glslc', required: true)
# xxd turns the compiled SPIR-V blobs into C arrays. Require it at configure
# time: the shell pipeline below would otherwise silently write empty headers.
xxd = find_program('xxd', required: true)
sh_cmd = [find_program('sh'), '-c',
          'xxd -i "$1" | sed "s|src_client_||g" > "$2"', '--', '@INPUT@', '@OUTPUT@']

comp_vert_spv = custom_target('comp_vert_spv',
    input: files('shaders/composite.vert'), output: 'composite.vert.spv',
    command: [glslc, '-c', '@INPUT@', '-o', '@OUTPUT@'])
comp_frag_spv = custom_target('comp_frag_spv',
    input: files('shaders/composite.frag'), output: 'composite.frag.spv',
    command: [glslc, '-c', '@INPUT@', '-o', '@OUTPUT@'])

c_vert_h = custom_target('composite_vert_spv_h',
    input: comp_vert_spv, output: 'composite_vert_spv.h', command: sh_cmd)
c_frag_h = custom_target('composite_frag_spv_h',
    input: comp_frag_spv, output: 'composite_frag_spv.h', command: sh_cmd)

# ── Translations (.ts → .qm, loaded from VSR_TRANSLATIONS_DIR) ────────
# meson qt6 module 无 add_resources，.qm 由 lrelease 生成到构建目录，
# main.cpp 经 VSR_TRANSLATIONS_DIR 宏加载（dev 构建路径；打包时可改）。
lrelease = find_program('lrelease', 'lrelease-qt6', required: false)
qmake6 = find_program('qmake6', 'qmake6-qt6', required: false)
if qmake6.found()
    _qt_bins_res = run_command(qmake6, '-query', 'QT_INSTALL_BINS', check: false)
    if _qt_bins_res.returncode() == 0
        _qt_bins = _qt_bins_res.stdout().strip()
        if _qt_bins != ''
            _qt_lrelease = find_program(_qt_bins / 'lrelease',
                                        _qt_bins / 'lrelease-qt6', required: false)
            if _qt_lrelease.found()
                lrelease = _qt_lrelease
            endif
        endif
    endif
endif
if not lrelease.found()
    lrelease = find_program(
        '/usr/lib/qt6/bin/lrelease', '/usr/lib64/qt6/bin/lrelease',
        '/usr/lib/qt6/bin/lrelease-qt6', '/usr/lib64/qt6/bin/lrelease-qt6',
        '/usr/lib/qt6/libexec/lrelease', '/usr/lib64/qt6/libexec/lrelease',
        required: false)
endif
if not lrelease.found()
    error('lrelease not found; install Qt 6 Linguist tools or make lrelease available in PATH')
endif
translations_qm = []
foreach ts : ['vsr-player_en', 'vsr-player_zh_CN']
    translations_qm += custom_target(ts + '.qm',
        input: files('translations/' + ts + '.ts'),
        output: ts + '.qm',
        command: [lrelease, '@INPUT@', '-qm', '@OUTPUT@'])
endforeach
translations_dir = meson.project_build_root() / 'src/client'
add_project_arguments('-DVSR_TRANSLATIONS_DIR="' + translations_dir + '"',
                      language: 'cpp')

# ── 版本号（单一来源 = 根 meson.build 的 project(version:)）───────────────
# 只有 About 弹窗要显示它（QML 里经 context property `appVersion`），
# 不要在别处再写一份字符串：发版只改 meson.build 的 version。
_version_conf = configuration_data()
_version_conf.set_quoted('VSR_VERSION', meson.project_version())
vsr_version_h = configure_file(output: 'vsr-version.h', configuration: _version_conf)

# 图标字体随项目分发（third_party），不依赖系统安装
# Material Design Icons (Pictogrammers) 7.4.47 — 补充平面 PUA-B 码点（U+F0000+）
add_project_arguments('-DVSR_ICON_FONT="' +
                      meson.project_source_root() / 'third_party/material-icons/materialdesignicons-webfont.ttf' + '"',
                      language: 'cpp')

# ── Wayland 空闲抑制模块（单独 .so，主程序运行时 dlopen）────────────────
# 协议实现需要 QtWaylandClient（在 Qt 的 registry 上安全 bind 全局）与 qtbase
# 私有头（取窗口 wl_surface）。硬链进主程序会让未装 qt6-wayland 的系统
#（GNOME/XFCE 上 Qt 应用常走 XWayland）启动失败，故隔离成模块：加载失败即
# 回退 D-Bus（见 SessionIdle.cpp / WaylandIdleInhibit.h）。
# 四件套齐备才构建：wayland-scanner + wayland-protocols(XML) + wayland-client
# + Qt6WaylandClient(含私有头)。任一缺失 → 不生成模块（功能降级，不影响构建）。
_fs = import('fs')
_cpp = meson.get_compiler('cpp')
_wl_scanner   = find_program('wayland-scanner', required: false)
_wl_protocols = dependency('wayland-protocols', required: false)
_wl_client    = dependency('wayland-client', required: false)
_qt6_wl       = dependency('Qt6WaylandClient', required: false)
_qt6_inc      = dependency('Qt6Core').get_variable(pkgconfig: 'includedir')
# qtbase 私有头目录：**不要**用 dependency('Qt6Core').version() 推——实测本机
# Qt6Core.pc 报 6.11.1 而私有头装在 6.12.0/（Qt 打包版本号不同步），按版本
# 拼路径会静默失配。改为直接探测两种安装形态：
#   <inc>/QtGui/<ver>/QtGui/{qpa,private/qpa}/qplatformwindow_p.h
#   <inc>/QtCore/<ver>/QtCore/private/qglobal_p.h
_qt6_priv_inc = []
foreach _m : ['QtGui', 'QtCore']
    if _m == 'QtGui'
        _pat = _qt6_inc + '/QtGui/*/QtGui'
        _test = '{ [ -f "$d/qpa/qplatformwindow_p.h" ] || [ -f "$d/private/qpa/qplatformwindow_p.h" ]; }'
    else
        _pat = _qt6_inc + '/QtCore/*/QtCore'
        _test = '[ -f "$d/private/qglobal_p.h" ]'
    endif
    _cmd = 'for d in ' + _pat + '; do ' + _test + ' && echo "$(dirname "$d")" && break; done'
    _r = run_command('sh', '-c', _cmd, check: false)
    if _r.returncode() == 0 and _r.stdout().strip() != ''
        _qt6_priv_inc += '-I' + _r.stdout().strip()
    endif
endforeach
# QRhi 头（rhi/qrhi.h，HdrOutput.cpp 用来查 swapchain 的 HDR 格式）装在
# <inc>/QtGui/<ver>/QtGui/rhi/ —— 与上面 qplatformwindow_p.h 的 <ver> 布局
# 不同层，Qt6::GuiPrivate 的标准布局要求两个 -I 同时在。缺了会让
# `#include <rhi/qrhi.h>` 找不到（实测踩过）。
_rhi = run_command('sh', '-c',
    'for d in ' + _qt6_inc + '/QtGui/*/QtGui; do [ -f "$d/rhi/qrhi.h" ] && echo "$d" && break; done',
    check: false)
if _rhi.returncode() == 0 and _rhi.stdout().strip() != ''
    _qt6_priv_inc += '-I' + _rhi.stdout().strip()
endif
_idle_xml = ''
if _wl_protocols.found()
    _idle_xml = _wl_protocols.get_variable(pkgconfig: 'pkgdatadir') / 'unstable/idle-inhibit/idle-inhibit-unstable-v1.xml'
endif

_qt6_gui_dep = dependency('Qt6Gui')
_have_priv_hdr = _cpp.has_header('QtGui/qpa/qplatformwindow_p.h', dependencies: [_qt6_gui_dep], args: _qt6_priv_inc) or _cpp.has_header('QtGui/private/qpa/qplatformwindow_p.h', dependencies: [_qt6_gui_dep], args: _qt6_priv_inc)

if _wl_scanner.found() and _wl_client.found() and _qt6_wl.found() and _fs.exists(_idle_xml) and _have_priv_hdr
    _wl_hdr = custom_target('idle-inhibit-client-header',
        output: 'idle-inhibit-unstable-v1-client-protocol.h',
        command: [_wl_scanner, 'client-header', _idle_xml, '@OUTPUT@'])
    _wl_code = custom_target('idle-inhibit-protocol-code',
        output: 'idle-inhibit-unstable-v1-protocol.c',
        command: [_wl_scanner, 'private-code', _idle_xml, '@OUTPUT@'])
    shared_module('vsr-idle-wayland',
        'WaylandIdleInhibit.cpp', _wl_hdr, _wl_code,
        dependencies: [dependency('Qt6Core'), dependency('Qt6Gui'), _qt6_wl, _wl_client],
        include_directories: include_directories('.'),
        # 发布布局下 Qt 可能就在 $ORIGIN/..（full 变体 <prefix>/lib），
        # 该模块被 dlopen，rpath 必须自带（调用方的 RUNPATH 不传递给 dlopen 的依赖）。
        build_rpath: '$ORIGIN:$ORIGIN/..',
        cpp_args: ['-std=c++20', '-g', '-O0', '-fPIC'] + _qt6_priv_inc,
        install: false)
    message('wayland idle-inhibit module: enabled')
else
    message('wayland idle-inhibit module: disabled (missing wayland-scanner / wayland-protocols / wayland-client / Qt6WaylandClient)')
endif

# ── Wayland 显示能力模块（独立 .so，主程序运行时 dlopen）────────────────
# 读合成器给**这块表面**的 preferred image description（HDR 开 → bt2020；
# HDR 关但 WCG 开 → bt709；SDR 屏 → bt709）作为选屏判据；并按 mpv 语义声明
# HDR10（PQ/BT.2020 + luminances），后者是"HDR 亮度与 mpv 原生一致"的必要条件。
# ⚠ output image description 不行（实测 HDR 开与 WCG-only 逐字段相同）。
# ⚠ 协议代码**我们自己生成**：surface feedback 必须在 Qt 的连接上取，但 Qt 的
#   便利类与 `*_interface` 符号都没导出（dlopen undefined symbol）→ 只能自己
#   生成客户端代码，全局用 QtWaylandClient 的 QWaylandClientExtensionTemplate 绑。
# 仍做成模块 + dlopen：未装 qt6-wayland/非 Wayland 时主程序启动不受影响。
_wl_color_xml = ''
if _wl_protocols.found()
    _wl_color_xml = _wl_protocols.get_variable(pkgconfig: 'pkgdatadir') / 'staging/color-management/color-management-v1.xml'
endif
if _wl_scanner.found() and _wl_client.found() and _qt6_wl.found() and _fs.exists(_wl_color_xml)
    _wlcolor_hdr = custom_target('color-management-client-header',
        output: 'color-management-v1-client-protocol.h',
        command: [_wl_scanner, 'client-header', _wl_color_xml, '@OUTPUT@'])
    _wlcolor_code = custom_target('color-management-protocol-code',
        output: 'color-management-v1-protocol.c',
        command: [_wl_scanner, 'private-code', _wl_color_xml, '@OUTPUT@'])
    shared_module('vsr-color-feedback',
        'WaylandColorFeedback.cpp', _wlcolor_hdr, _wlcolor_code,
        dependencies: [dependency('Qt6Core'), dependency('Qt6Gui'), _qt6_wl, _wl_client],
        include_directories: include_directories('.'),
        # 发布布局下 Qt 可能就在 $ORIGIN/..（full 变体 <prefix>/lib）；dlopen 的
        # 模块 rpath 必须自带（调用方的 RUNPATH 不传递给 dlopen 的依赖）。
        build_rpath: '$ORIGIN:$ORIGIN/..',
        # 只需要 qtbase 的 qpa 私有头（取 wl_surface）；不再需要 QtWaylandClient
        # 私有头（协议代码自己生成）。
        cpp_args: ['-std=c++20', '-g', '-O0', '-fPIC'] + _qt6_priv_inc,
        install: false)
    message('wayland color-feedback module: enabled')
else
    message('wayland color-feedback module: disabled (missing wayland-scanner / wayland-protocols / wayland-client / Qt6WaylandClient)')
endif

# MPV_BUILD_DIR（env）：dist 构建指向独立 mpv 构建树（build_release.sh 用
# build/mpv-dist/_build）；默认 dev 构建树 build/mpv/_build
# mpv-build-dir option：dist 构建指向独立 mpv 构建树（build_release.sh 用
# -Dmpv-build-dir=build/mpv-dist/_build）；默认 dev 构建树 build/mpv/_build
mpv_build_dir = get_option('mpv-build-dir')
if mpv_build_dir == ''
    mpv_build_dir = meson.project_source_root() / 'build/mpv/_build'
endif
# dist-rpath option：发布打包时 libmpv/依赖库走 $ORIGIN 相对捆绑目录
# （build_release.sh 传 -Ddist-rpath='$ORIGIN/../lib/vsr-player'）；空 = 开发默认
# （build 树 libmpv）
mpv_rpath = get_option('dist-rpath')
if mpv_rpath == ''
    # 开发默认：构建树的 libmpv（绝对路径）。同时把发布布局的相对路径放在**前面**：
    # 这样"源码安装"（install.sh --dev）装出来的副本优先解析 ~/.local/lib/vsr-player/
    # 下的捆绑 libmpv，而不是构建机的绝对路径（否则换机器/删 build 树后直接起不来，
    # 而且 ldd 会把"解析到构建树"误报成"用了系统 mpv"）。
    mpv_rpath = '$ORIGIN:$ORIGIN/../lib/vsr-player:$ORIGIN/../lib:' + mpv_build_dir
endif
mpv_dep = declare_dependency(
    link_args: ['-L' + mpv_build_dir, '-lmpv', '-Wl,-rpath,' + mpv_rpath],
)

# Dev builds only: load the patched Qt 6.12.0 libraries from build/qt-fix when
# they exist, so `build/src/client/vsr-player` runs the same Qt as the released
# package (QTBUG-151831 fullscreen stall / QTBUG-150279 close deadlock).
# Without this the dev binary silently uses the system Qt and reproduces the
# very defect the release fixes -- easy to misread as a regression.
# Release builds do not use this path: build_release.sh installs the same two
# libraries next to the binary and they are found via $ORIGIN/../lib/vsr-player.
#
# ⚠ Gated on the host Qt version: those libraries are built from 6.12.0 sources
# and 6.12.1 already carries both fixes, so on 6.12.1 they fail at load time
# with "undefined symbol: _ZN14QObjectPrivateC2E16QtPrivate_6_12_0, version
# Qt_6_PRIVATE_API" (Qt's versioned private API). Only 6.12.0 hosts need them.
dev_qt_fix_args = []
if get_option('dist-rpath') == '' and qt6_dep[0].version().version_compare('< 6.12.1')
    foreach d : ['build/qt-fix', 'build/qt-fix/lib']
        dir = meson.project_source_root() / d
        if _fs.is_dir(dir)
            dev_qt_fix_args += '-Wl,-rpath,' + dir
        endif
    endforeach
endif

# ── MOC ────────────────────────────────────────────────────────────────
processed = qt6.preprocess(
    moc_headers: ['Video.h', 'PlayerViewModel.h', 'PlaylistModel.h', 'StereoController.h',
                  'KeyRouter.h', 'PopupRegistry.h', 'PreviewThumbnailer.h',
                  'PreviewSource.h', 'PreviewWorker.h', 'VfxInstaller.h'],
    qresources: files('resources.qrc'),
    dependencies: qt6_dep,
)

# ── Executable ─────────────────────────────────────────────────────────
# HdrOutput.cpp 需要 <rhi/qrhi.h>（QRhiSwapChain::format()/isFormatSupported，
# HDR 上屏的唯一权威来源）：该头装在 qtbase 私有头目录，故 _qt6_priv_inc 也
# 加给主程序。注意只是**头文件**依赖——QRhi 符号在 libQt6Gui 里（format()
# 内联、isFormatSupported 纯虚），没有私有符号链接。
# 蓝光 ISO 标题枚举（libbluray 1.5.1 起 API 稳定；缺库时构建直接失败，
# 不做静默降级——ISO 支持是本功能的硬依赖）。
bluray_dep = dependency('libbluray', version: '>= 1.0.0')

executable('vsr-player',
    'main.cpp', 'Options.cpp', 'VulkanContext.cpp',
    'CompositePipeline.cpp', 'MpvController.cpp', 'Video.cpp',
    'PlayerViewModel.cpp', 'PlaylistModel.cpp', 'RpcServer.cpp', 'Log.cpp',
    'StereoController.cpp', 'Keymap.cpp', 'KeyRouter.cpp', 'PopupRegistry.cpp',
    'SessionIdle.cpp', 'HdrOutput.cpp', 'CudaProbe.cpp', 'DoviGpu.cpp',
    'HwDecodeCaps.cpp', 'VfxInstaller.cpp',
    'BlurayDisc.cpp',
    'PreviewThumbnailer.cpp', 'PreviewWorker.cpp',
    c_vert_h, c_frag_h, translations_qm, processed, vsr_version_h,
    # libbluray：ISO/BDMV 的 title 枚举（只有元数据；解码仍交给 libmpv）。
    # standard 变体用系统的，full 变体已捆 libbluray.so.4。
    dependencies: [qt6_dep, vulkan_dep, libplacebo_dep, mpv_dep, bluray_dep,
                   libarchive_dep],
    include_directories: include_directories(
        '../../src/mpv/include',
        '../../third_party/mpv/include',
    ),
    cpp_args: ['-std=c++20', '-g', '-O0', '-fPIC'] + _qt6_priv_inc,
    link_args: dev_qt_fix_args,
    install: false,
)
