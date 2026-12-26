pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

CheckBox {
    id: control

    readonly property int rChip: Math.min(4, Theme.radius)

    implicitWidth: Math.max(indicator.width, indicator.width + (control.text.length > 0 ? control.spacing + label.implicitWidth : 0))
    implicitHeight: Math.max(28, indicator.height, label.implicitHeight)
    spacing: 8
    padding: 2

    indicator: Rectangle {
        id: box

        FocusRing {
            anchors.margins: -3
            visible: control.visualFocus
        }

        implicitWidth: 16
        implicitHeight: 16
        x: control.leftPadding
        y: (control.height - height) / 2
        radius: control.rChip
        color: control.checked ? Theme.accent : "transparent"
        border.width: 1
        border.color: control.checked
                      ? Theme.accent
                      : (control.activeFocus ? Theme.accent : Qt.alpha(Theme.foreground, control.hovered ? 0.55 : 0.35))

        Label {
            anchors.centerIn: parent
            visible: control.checked
            text: "✓"
            font.pixelSize: 11
            font.weight: Font.Bold
            color: Theme.accentForeground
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
