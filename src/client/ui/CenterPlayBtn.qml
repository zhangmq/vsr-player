import QtQuick
import "components"

/// Centre status icon: shows the play/pause glyph for the current state.
/// It is deliberately **not interactive** (user 2026-12-01): clicking anywhere on
/// the picture toggles playback (main.qml's `videoClickArea`), so the icon must
/// neither swallow events nor look pressable — no MouseArea, no hover/pressed
/// state, no pointing-hand cursor. Events fall straight through it.
Item {
    id: root
    property bool playing: false
    property bool overlaysVisible: true

    Rectangle {
        id: centerPlayBtn
        width: 72; height: 72; radius: 36
        x: (parent.width - width) / 2; y: (parent.height - height) / 2
        // Single static veil (was three hover/press levels while it was a button).
        color: Theme.controlBase
        opacity: (!root.playing || root.overlaysVisible) ? 1.0 : 0.0
        Behavior on opacity { OpacityAnimator { duration: 200 } }

        Text {
            anchors.centerIn: parent
            font.family: iconFont; font.pixelSize: 36
            text: root.playing ? "󰏤" : "󰐊"; color: Theme.textStrong   // playing → pause bars, paused → play arrow
            renderType: Text.NativeRendering
        }
    }
}
