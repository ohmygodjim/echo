import QtQuick
import EchoTorrent
import "ColorUtil.js" as ColorUtil

// Drawn just outside its control, so it shows on an accent fill too.
Rectangle {
    anchors.fill: parent
    anchors.margins: -2
    color: "transparent"
    border.width: 2
    border.color: ColorUtil.semanticOn(Theme.accent, Theme.foreground, Theme.background, 3.0)
    radius: Math.min(6, Theme.radius)
}
