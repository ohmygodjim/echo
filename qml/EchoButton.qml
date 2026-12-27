pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent

// The quiet button beside an AccentButton: flat, or outlined when it would
// otherwise read as a label.
Button {
    id: control

    property bool bordered: false
    property color tint: Theme.foreground
    property color borderColor: bordered ? Qt.alpha(tint, 0.28) : "transparent"
    property int fontPixelSize: Theme.textSize
    // Shown instead of the word, borderless, like an EchoIconButton.
    property string iconName: ""

    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    topPadding: 4
    bottomPadding: 4
    leftPadding: 12
    rightPadding: 12
    implicitHeight: Math.max(32, label.implicitHeight + 10)
    implicitWidth: control.iconName.length > 0 ? Math.max(30, Theme.textSize + 16)
                                               : label.implicitWidth + leftPadding + rightPadding

    Keys.onReturnPressed: if (control.enabled) control.clicked()
    Keys.onEnterPressed: if (control.enabled) control.clicked()

    background: Rectangle {
        radius: Theme.radius
        color: control.down ? Qt.alpha(control.tint, 0.18)
                            : (control.hovered ? Qt.alpha(control.tint, 0.10) : "transparent")
        border.width: 1
        border.color: control.iconName.length > 0 ? "transparent" : control.borderColor

        FocusRing { visible: control.visualFocus }
    }

    contentItem: Item {
        Label {
            id: label
            anchors.fill: parent
            visible: control.iconName.length === 0
            text: control.text
            textFormat: Text.PlainText
            color: control.tint
            opacity: control.enabled ? 1 : 0.5
            font.pixelSize: control.fontPixelSize
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
        }
        EchoIcon {
            anchors.centerIn: parent
            visible: control.iconName.length > 0
            name: control.iconName
            color: control.tint
            size: 15
        }
    }
}
