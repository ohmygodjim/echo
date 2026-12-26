import QtQuick
import EchoTorrent

// Drawn just outside its control, so it shows on an accent fill too.
Rectangle {
    anchors.fill: parent
    anchors.margins: -2
    color: "transparent"
    border.width: 2
    border.color: Theme.accent
    radius: Math.min(6, Theme.radius)
}
