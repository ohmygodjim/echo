pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent

// A desktop-sized menu row; Material's is 48 px, made for fingers.
MenuItem {
    id: control

    property string shortcutText: ""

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

    contentItem: RowLayout {
        spacing: 12
        opacity: control.enabled ? 1.0 : 0.45

        Label {
            Layout.fillWidth: true
            text: control.text
            textFormat: Text.PlainText
            color: Theme.foreground
            font.pixelSize: Theme.textSize
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }

        Label {
            visible: control.shortcutText.length > 0
            text: control.shortcutText
            textFormat: Text.PlainText
            color: Qt.alpha(Theme.foreground, 0.58)
            font.pixelSize: Math.max(10, Theme.textSize - 1)
            verticalAlignment: Text.AlignVCenter
        }
    }
}
