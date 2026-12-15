import QtQuick
import QtQuick.Controls
import "components"

PopupBase {
    id: root
    property real speed: 1.0
    signal speedAdjusted(real v)
    signal speedStep(int direction)

    width: 180; padding: 12

    function formatSpeed(v) {
        return Number(v).toFixed(2).replace(/\.?0+$/, "")
    }

    Column { spacing: 4; anchors { left: parent.left; right: parent.right }
        Item {
            width: parent.width; height: 18
            Text {
                anchors { left: parent.left; verticalCenter: parent.verticalCenter }
                text: qsTr("Speed"); color: Theme.textSecondary; font.pixelSize: 13
            }
            Text {
                anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                text: qsTr("%1×").arg(root.formatSpeed(root.speed))
                color: Theme.text; font.pixelSize: 13
            }
        }
        Repeater {
            model: [0.5, 1.0, 2.0]
            Rectangle { width: parent.width; height: 36; radius: 4
                color: presetHover.containsMouse ? Theme.controlHover : "transparent"
                Text { anchors { left: parent.left; leftMargin: 12; verticalCenter: parent.verticalCenter }
                    text: qsTr("%1×").arg(root.formatSpeed(modelData))
                    color: Math.abs(root.speed - modelData) < 0.005 ? Theme.accent : Theme.text; font.pixelSize: 13 }
                MouseArea { id: presetHover; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        root.speedAdjusted(modelData)
                        root.close()
                    }
                }
            }
        }
        Rectangle { width: parent.width; height: 1; color: Theme.divider }
        Repeater {
            model: [
                { label: qsTr("Faster"), direction: 1 },
                { label: qsTr("Slower"), direction: -1 }
            ]
            Rectangle { width: parent.width; height: 36; radius: 4
                color: stepHover.containsMouse ? Theme.controlHover : "transparent"
                Text { anchors { left: parent.left; leftMargin: 12; verticalCenter: parent.verticalCenter }
                    text: modelData.label; color: Theme.text; font.pixelSize: 13 }
                // Keep this popup open so the speed can be stepped repeatedly.
                MouseArea { id: stepHover; anchors.fill: parent; hoverEnabled: true; cursorShape: Qt.PointingHandCursor
                    onClicked: root.speedStep(modelData.direction) }
            }
        }
    }
}
