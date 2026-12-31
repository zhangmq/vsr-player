import QtQuick
import QtQuick.Controls
import "components"

/// Optional NVIDIA VFX runtime prompt/download dialog.
///
/// Opened automatically at startup when the runtime is missing and the GPU /
/// driver supports it, or manually from the Quality (VFX) panel. The download
/// only starts after the user clicks Download; Later closes this invocation and
/// the player remains a normal player without VFX. The "don't show on next
/// startup" preference is persisted by VfxInstaller.
PopupBase {
    id: root
    modal: true
    padding: 18
    width: parent ? Math.min(460, Math.max(280, parent.width - 2 * root.screenMargin))
                  : 460
    readonly property real fullHeight: contentColumn.implicitHeight + topPadding + bottomPadding
    height: fullHeight
    x: parent ? (parent.width - width) / 2 : 0
    y: parent ? (parent.height - height) / 2 : 0
    closePolicy: vfxInstaller.busy ? Popup.NoAutoClose : Popup.CloseOnEscape

    readonly property string state: vfxInstaller.taskState
    readonly property bool idle: state === "idle"
    readonly property bool downloading: state === "downloading"
    readonly property bool verifying: state === "verifying"
    readonly property bool installing: state === "installing"
    readonly property bool done: state === "done"
    readonly property bool failed: state === "failed"
    readonly property bool busy: downloading || verifying || installing
    readonly property bool blocked: vfxInstaller.preflightError.length > 0
    readonly property bool canDownload: idle && !blocked

    readonly property string titleText: done ? qsTr("NVIDIA VFX runtime installed")
        : failed ? qsTr("NVIDIA VFX runtime installation failed")
        : downloading ? qsTr("Downloading NVIDIA VFX runtime")
        : (verifying || installing) ? qsTr("Installing NVIDIA VFX runtime")
        : blocked ? qsTr("NVIDIA VFX runtime unavailable")
        : qsTr("Download NVIDIA VFX runtime?")

    component ActionButton: Rectangle {
        id: btn
        property string label: ""
        property bool primary: false
        signal clicked()
        width: Math.max(64, labelItem.implicitWidth + 24)
        height: 30
        radius: 4
        color: !btn.enabled ? "transparent"
               : btnHover.containsMouse ? Theme.controlHover
               : (btn.primary ? Theme.accentSoft : "transparent")
        Text {
            id: labelItem
            anchors.centerIn: parent
            text: btn.label
            color: btn.enabled ? (btn.primary ? Theme.accent : Theme.text) : Theme.textDisabled
            font.pixelSize: 13
        }
        MouseArea {
            id: btnHover
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: btn.clicked()
        }
    }

    Column {
        id: contentColumn
        anchors { left: parent.left; right: parent.right }
        spacing: 12

        Text {
            width: parent.width
            text: root.titleText
            color: Theme.text
            font.pixelSize: 14
            wrapMode: Text.WordWrap
        }

        // Initial confirmation: the core AI effects depend on the runtime, but
        // the player still works without it. The SDK is provided by NVIDIA
        // under NVIDIA's own terms; no project EULA checkbox.
        Column {
            id: promptColumn
            visible: root.canDownload
            width: parent.width
            spacing: 10
            Text {
                width: parent.width
                text: qsTr("VSR, FRUC and TrueHDR require the NVIDIA Video Effects SDK, which is not included with this AppImage.")
                color: Theme.text
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
            Text {
                width: parent.width
                text: qsTr("The player works without it, but those core features stay unavailable. Clicking Download fetches the runtime from NVIDIA; NVIDIA's license terms apply, and this app does not accept them for you.")
                color: Theme.text
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
            Text {
                width: parent.width
                text: qsTr("Choose Later to continue using the player. You can download the runtime from the VFX panel at any time.")
                color: Theme.textSecondary
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
            Item {
                width: parent.width
                height: licenseLabel.implicitHeight
                Text {
                    id: licenseLabel
                    text: qsTr("View NVIDIA license terms")
                    color: licenseHover.containsMouse ? Theme.accent : Theme.textSecondary
                    font.pixelSize: 13
                }
                MouseArea {
                    id: licenseHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: Qt.openUrlExternally(vfxInstaller.licenseUrl)
                }
            }
            Item {
                id: skipStartupRow
                width: parent.width
                height: 20
                readonly property bool checked: vfxInstaller.skipStartupPrompt
                Rectangle {
                    id: skipBox
                    width: 16; height: 16; radius: 3
                    anchors.verticalCenter: parent.verticalCenter
                    color: skipStartupRow.checked ? Theme.accentSoft : "transparent"
                    border.width: 1
                    border.color: skipStartupRow.checked ? Theme.accent
                                : skipHover.containsMouse ? Theme.textSecondary
                                                          : Theme.divider
                    Text {
                        anchors.centerIn: parent
                        visible: skipStartupRow.checked
                        text: "󰄬"
                        font.family: iconFont
                        font.pixelSize: 13
                        color: Theme.accent
                        renderType: Text.NativeRendering
                    }
                }
                Text {
                    anchors {
                        left: skipBox.right; leftMargin: 8
                        right: parent.right; verticalCenter: parent.verticalCenter
                    }
                    text: qsTr("Don't show on next startup")
                    color: skipHover.containsMouse ? Theme.text : Theme.textSecondary
                    font.pixelSize: 13
                    elide: Text.ElideRight
                }
                MouseArea {
                    id: skipHover
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: vfxInstaller.skipStartupPrompt = !vfxInstaller.skipStartupPrompt
                }
            }
        }

        Text {
            visible: root.idle && root.blocked
            width: parent.width
            text: vfxInstaller.preflightError
            color: Theme.accent
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }

        Column {
            visible: root.busy
            width: parent.width
            spacing: 8
            Text {
                width: parent.width
                text: root.downloading
                      ? qsTr("Downloading… %1%").arg(Math.round(vfxInstaller.progress * 100))
                      : root.verifying ? qsTr("Verifying download…")
                      : qsTr("Installing runtime…")
                color: Theme.text
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }
            Rectangle {
                visible: root.downloading || root.verifying
                width: parent.width
                height: 4
                radius: 2
                color: Theme.hairline
                Rectangle {
                    width: parent.width * Math.max(0, Math.min(1, vfxInstaller.progress))
                    height: parent.height
                    radius: parent.radius
                    color: Theme.accent
                }
            }
        }

        Text {
            visible: root.done
            width: parent.width
            text: qsTr("The VFX runtime is ready. You can now use VSR, FRUC and TrueHDR.")
            color: Theme.text
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }

        Text {
            visible: root.failed
            width: parent.width
            text: vfxInstaller.errorString.length > 0
                  ? vfxInstaller.errorString : qsTr("Unknown error")
            color: Theme.accent
            font.pixelSize: 13
            wrapMode: Text.WordWrap
        }

        Item {
            width: parent.width
            height: 30
            Row {
                anchors.right: parent.right
                spacing: 8
                ActionButton {
                    visible: root.canDownload
                    label: qsTr("Download")
                    primary: true
                    onClicked: vfxInstaller.startDownload()
                }
                ActionButton {
                    visible: root.idle && !root.blocked
                    label: qsTr("Later")
                    onClicked: root.close()
                }
                ActionButton {
                    visible: root.busy
                    label: qsTr("Cancel")
                    onClicked: vfxInstaller.cancelDownload()
                }
                ActionButton {
                    visible: root.failed
                    label: qsTr("Retry")
                    primary: true
                    onClicked: vfxInstaller.startDownload()
                }
                ActionButton {
                    visible: root.done || root.failed || (root.idle && root.blocked)
                    label: qsTr("Close")
                    onClicked: root.close()
                }
            }
        }
    }
}
