pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent

// A desktop-sized menu row; Material's is 48 px, made for fingers.
MenuItem {
    id: control

    implicitHeight: Math.max(32, Theme.textSize + 18)
    height: visible ? implicitHeight : 0
    topPadding: 0
    bottomPadding: 0
    leftPadding: 12
    rightPadding: 12

    background: Rectangle {
        anchors.fill: parent
        anchors.leftMargin: 4
        anchors.rightMargin: 4
        radius: Math.min(4, Theme.radius)
        color: control.highlighted ? Qt.alpha(Theme.foreground, 0.10) : "transparent"
    }

    contentItem: Label {
        text: control.text
        textFormat: Text.PlainText
        color: Theme.foreground
        font.pixelSize: Theme.textSize
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
