import QtQuick
import "components"
import QtQuick.Controls

/// Seek bar: a 6 px visual bar (8 px on hover) with a **separate hit area** —
///  - idle: the whole 14 px slot is clickable (the visual bar is only 6 px);
///  - on hover / while dragging it grows **upwards** to 30 px (visuals unchanged),
///    so grabbing it at the bottom-bar edge works and moving sideways inside that
///    band still counts as hovering — the pointer never has to re-aim at the thin bar.
/// It grows upwards because the button row sits *below* the bar
/// (`anchors.bottom: bottombar.top`), so the band can never steal button clicks,
/// and the band stays inside the bottom bar's own 40 px hover region.
/// Input semantics follow mpv OSC (`player/lua/osc.lua`): press = seek exactly,
/// drag = keyframe seek (`absolute+keyframes`, cheap and coalesced by mpv),
/// release = one final exact seek; wheel = ±10 s.
/// The hover position is marked by a **downward triangle** (10×5, accent colour)
/// whose tip points at the pointer and which floats just **above the handle**
/// (user 2026-12-01, replacing the old 2 px vertical line); it is hidden while
/// dragging — the handle already marks the position there.
Item {
    id: root
    property real duration: 0
    property real currentTime: 0
    property bool overlaysVisible: true
    /// Lets the host (BottomBar) keep the UI awake: while the bar is hovered or
    /// dragged the chrome must not auto-hide (the pointer sits on the handle, so
    /// no other hover region fires).
    property alias hovered: hit.containsMouse
    property alias pressed: hit.pressed
    /// Pointer position on the bar (pixels, bar coordinates) plus the derived
    /// ratio/time. SeekPreview positions its panel from these; hoverMs also
    /// drives the thumbnail request.
    property real hoverX: 0
    property real hoverRatio: 0
    property int hoverMs: 0
    /// Test hook: a fake hover injected over RPC (Wayland cannot move the pointer
    /// programmatically). <0 = off.
    property int debugHoverMs: -1
    onDebugHoverMsChanged: {
        if (debugHoverMs < 0) return
        var r = root.duration > 0 ? debugHoverMs / root.duration : 0
        root.hoverRatio = r
        root.hoverMs = debugHoverMs
        root.hoverX = Math.round(r * hit.width)
    }
    /// Exact seek (on press / at the end of a drag); scrubbed is the keyframe seek
    /// during a drag; seekRelative is the wheel (±10 s).
    signal seeked(real ms)
    signal scrubbed(real ms)
    signal seekRelative(int offsetMs)

    implicitHeight: 14
    /// Hit height while hovered / dragging (visuals unchanged). 30 = 14 + 16,
    /// growing upwards.
    readonly property int expandedHitHeight: 30

    Slider {
        id: progressSlider
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: root.hovered || root.pressed ? 8 : 6
        // ⚠ Pin all four paddings to 0 ourselves: Qt Quick Controls derives Slider's
        // default padding from the **current style** (Basic = 6, org.kde.desktop = 0
        // or something else), while our handle/background are drawn as if the whole
        // control were the track — style padding shifts the handle and keeps it from
        // reaching either end (2026-11-28: after pinning Basic the seek/volume
        // sliders were misaligned). Geometry now depends only on the item's size.
        padding: 0

        opacity: root.overlaysVisible ? 1.0 : 0.0
        Behavior on opacity { NumberAnimation { duration: 300; easing.type: Easing.OutCubic } }
        from: 0; to: root.duration
        live: false
        // All input goes to the `hit` layer below (mpv semantics: press = jump,
        // drag = keyframe seek).
        // ⚠ Slider has no `interactive` property (Qt Quick Controls 2) — use
        // `enabled: false` to turn off its built-in mouse handling; background and
        // handle are ours, so the disabled state does not grey anything out.
        enabled: false
        Behavior on height { NumberAnimation { duration: 150 } }

        background: Rectangle {
            color: Theme.track
            Rectangle {
                width: progressSlider.visualPosition * parent.width
                height: parent.height; color: Theme.text
            }
        }

        handle: Rectangle {
            implicitWidth: 14; implicitHeight: 14; radius: 7; color: Theme.textStrong
            visible: root.hovered || root.pressed
            // Centre the knob on the progress point (user 2026-12-01): the filled
            // edge, the knob centre and the hover caret then all mark the same x.
            // Qt's own Slider insets the travel by half a handle instead
            // (qquickslider.cpp: positionAt() divides by availableWidth - handle),
            // and copying that here made the knob drift up to 7 px away from the
            // caret while the *seek* itself was already exact — a pure geometry
            // bug. The price is that at 0 %/100 % the knob is half outside the
            // window edge, which is what "centre it on the position" means for an
            // edge-to-edge bar.
            x: progressSlider.leftPadding + progressSlider.visualPosition * progressSlider.availableWidth - width / 2
            y: progressSlider.topPadding + progressSlider.availableHeight / 2 - height / 2
        }
    }

    /// Hover marker: a downward triangle whose tip sits on the bar's top edge and
    /// which follows the pointer horizontally.
    /// Drawn with Canvas rather than QtQuick.Shapes: Shapes is an **optional** QML
    /// module (some distributions ship it as a separate package) while Canvas is
    /// part of QtQuick itself — no extra runtime dependency for the standard build.
    /// Clamped by its own width, so at either end the whole triangle stays inside
    /// the window (the tip may be off by up to 5 px).
    Canvas {
        id: caret
        width: 10; height: 5
        antialiasing: true
        visible: (root.hovered || root.debugHoverMs >= 0) && !root.pressed && root.duration > 0
        x: Math.max(0, Math.min(root.width - width, root.hoverX - width / 2))
        // Sit **above** the handle rather than on the bar's top edge (user
        // 2026-12-01): the 14 px handle is centred on the 6/8 px bar, so its top
        // edge sticks (7 − barHeight/2) above the bar; keep 1 px of air so the
        // tip never touches the knob. The bar's visual height animates between 6
        // and 8, so follow it.
        readonly property real knobOverhang: 7 - progressSlider.height / 2
        y: root.height - progressSlider.height - height - knobOverhang - 1
        onPaint: {
            var ctx = getContext("2d")
            ctx.clearRect(0, 0, width, height)
            ctx.beginPath()
            ctx.moveTo(0, 0)
            ctx.lineTo(width, 0)
            ctx.lineTo(width / 2, height)
            ctx.closePath()
            ctx.fillStyle = Theme.accent
            ctx.fill()
        }
    }

    /// Hit layer: bottom edge aligned with the visual bar; grows upwards on
    /// hover / drag (visuals unchanged).
    /// No timer: the height is a direct function of containsMouse/pressed, so when
    /// the pointer leaves the band containsMouse turns false first and the band
    /// shrinks — it cannot get stuck.
    MouseArea {
        id: hit
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: (containsMouse || pressed) ? Math.max(root.implicitHeight, root.expandedHitHeight)
                                          : root.implicitHeight
        hoverEnabled: true
        enabled: root.overlaysVisible && root.duration > 0
        acceptedButtons: Qt.LeftButton
        // Pointer position → time while dragging; the value at press time is kept
        // separately so that a release only seeks exactly again when the pointer
        // really moved (a plain click already sought exactly on press, and seeking
        // the same target twice is pointless).
        property real pressValue: 0
        property real pressX: 0

        function valueAt(x) {
            if (width <= 0 || root.duration <= 0) return 0
            var px = Math.min(Math.max(x, 0), width)
            return Math.round(px / width * root.duration)
        }
        function hoverAt(x) {
            if (width <= 0 || root.duration <= 0) return
            var px = Math.min(Math.max(x, 0), width)
            root.hoverX = px
            root.hoverRatio = px / width
            root.hoverMs = Math.round(root.hoverRatio * root.duration)
            // Throttling/coalescing is PreviewThumbnailer's job: report the latest
            // target only.
            viewModel.requestPreview(root.hoverMs)
        }

        onPositionChanged: function(mouse) {
            // Update the hover position while dragging too: otherwise the preview
            // panel and its time stay at the press point while the handle follows
            // the pointer (2026-12-01).
            hoverAt(mouse.x)
            if (!pressed)
                return
            // A click jitters by a pixel or two, which on a feature-length bar is
            // seconds of video: below the threshold nothing is a drag yet, so the
            // exact seek from onPressed stands. Once the handle has left the press
            // value it IS a drag (derived, no extra flag) and the threshold no
            // longer applies - otherwise scrubbing back near the press point would
            // stop following the pointer.
            if (progressSlider.value === pressValue && Math.abs(mouse.x - pressX) < 2)
                return
            var v = valueAt(mouse.x)
            progressSlider.value = v
            root.scrubbed(v)              // mpv: drag = keyframe seek (mpv coalesces)
        }
        onPressed: function(mouse) {
            var v = valueAt(mouse.x)
            pressValue = v
            pressX = mouse.x
            progressSlider.value = v
            hoverAt(mouse.x)              // the press point is the hover point (a
                                          // trackpad tap may come without a move event)
            root.seeked(v)                // mpv: press seeks to that point (exact)
        }
        onReleased: function(mouse) {
            // ⚠ No `if (!pressed) return` guard here: Qt Quick clears `pressed`
            // *before* emitting released (qquickmousearea.cpp runs
            // setPressed(…, false, …) and then emits released) — such a guard would
            // make the final exact seek on release dead code. acceptedButtons is
            // left-button only, so released can only come from the left button.
            var v = valueAt(mouse.x)
            progressSlider.value = v
            if (containsMouse) {
                hoverAt(mouse.x)          // report the final position once more (the
                                          // requests sent while dragging get coalesced)
            } else {
                root.hoverRatio = 0
                viewModel.cancelPreview() // released outside the band: same cleanup as
                                          // a normal pointer exit
            }
            if (v !== pressValue)
                root.seeked(v)            // dragged: the last scrub was a keyframe,
                                          // finish with one exact seek
        }
        onWheel: function(wheel) {
            if (wheel.angleDelta.y === 0) return
            wheel.accepted = true
            root.seekRelative(wheel.angleDelta.y > 0 ? 10000 : -10000)   // mpv OSC: ±10 s
        }
        onContainsMouseChanged: {
            // While dragging the pointer may leave the band (the handle follows it)
            // — do not cancel the preview then; the release path cleans up from the
            // final position (see onReleased).
            if (!containsMouse && !pressed) {
                root.hoverRatio = 0
                viewModel.cancelPreview()
            }
        }
    }

    onCurrentTimeChanged: {
        if (!hit.pressed)
            progressSlider.value = root.currentTime
    }
}
