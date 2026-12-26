pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Switch {
    id: control

    readonly property int rChip: Math.min(4, Theme.radius)

    implicitWidth: Math.max(indicator.width, indicator.width + (control.text.length > 0 ? control.spacing + label.implicitWidth : 0))
    implicitHeight: Math.max(28, indicator.height, label.implicitHeight)
    spacing: 10
    padding: 2

    indicator: Rectangle {
        id: track

        FocusRing {
            anchors.margins: -3
            visible: control.visualFocus
        }

        implicitWidth: 34
        implicitHeight: 18
        x: control.leftPadding
        y: (control.height - height) / 2
        radius: control.rChip
        color: control.checked ? Theme.accent : Qt.alpha(Theme.foreground, 0.14)
        border.width: 1
        border.color: control.checked
                      ? Theme.accent
                      : (control.activeFocus ? Theme.accent : Qt.alpha(Theme.foreground, control.hovered ? 0.45 : 0.25))

        Rectangle {
            id: thumb
            width: 12
            height: 12
            y: (parent.height - height) / 2
            x: control.checked ? parent.width - width - 3 : 3
            radius: Math.max(0, control.rChip - 1)
            color: control.checked ? Theme.accentForeground : Theme.foreground

            Behavior on x {
                NumberAnimation { duration: Theme.reducedMotion ? 0 : 120; easing.type: Easing.OutCubic }
            }
        }
    }

    contentItem: Label {
        id: label
        text: control.text
        textFormat: Text.PlainText
        font.pixelSize: Theme.textSize
        color: control.enabled ? Theme.foreground : ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
        opacity: control.enabled ? 1.0 : 0.6
        leftPadding: control.indicator.width + control.spacing
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
