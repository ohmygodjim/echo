pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent

// An icon-only button: at least 28 px, with a tooltip saying what it does.
ToolButton {
    id: control

    property string iconName: ""
    property string tip: ""
    property color iconColor: Theme.foreground
    property int iconSize: Math.max(16, Theme.textSize + 3)
    Accessible.name: tip

    implicitWidth: Math.max(30, Theme.textSize + 16)
    implicitHeight: Math.max(30, Theme.textSize + 16)
    padding: 0
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0

    background: Rectangle {
        radius: Math.min(4, Theme.radius)
        color: control.down ? Qt.alpha(Theme.foreground, 0.16)
                            : (control.checked ? Qt.alpha(Theme.foreground, 0.12)
                                               : (control.hovered ? Qt.alpha(Theme.foreground, 0.09) : "transparent"))

        FocusRing { visible: control.visualFocus }
    }

    contentItem: Item {
        EchoIcon {
            anchors.centerIn: parent
            name: control.iconName
            color: control.iconColor
            size: control.iconSize
            opacity: control.enabled ? 1 : 0.35
        }
    }

    EchoToolTip {
        visible: control.hovered && control.tip.length > 0
        text: control.tip
    }
}
