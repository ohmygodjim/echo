pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent

// Material's spin box is 56 px tall; this one matches the other fields.
SpinBox {
    id: control

    implicitHeight: Math.max(32, Theme.textSize + 18)
    implicitWidth: 140
    leftPadding: implicitHeight
    rightPadding: implicitHeight
    topPadding: 0
    bottomPadding: 0
    topInset: 0
    bottomInset: 0

    component Step: Item {
        id: step
        property string iconName
        property bool pressed
        property bool hovered

        implicitWidth: control.height
        implicitHeight: control.height

        Rectangle {
            anchors.fill: parent
            anchors.margins: 2
            radius: Math.min(4, Theme.radius)
            color: step.pressed ? Qt.alpha(Theme.foreground, 0.16)
                                : (step.hovered && step.enabled ? Qt.alpha(Theme.foreground, 0.09) : "transparent")
        }
        EchoIcon {
            anchors.centerIn: parent
            name: step.iconName
            color: Theme.foreground
            size: 14
            opacity: step.enabled ? 0.9 : 0.35
        }
    }

    down.indicator: Step {
        x: control.mirrored ? control.width - width : 0
        iconName: "minus"
        pressed: control.down.pressed
        hovered: control.down.hovered
    }
    up.indicator: Step {
        x: control.mirrored ? 0 : control.width - width
        iconName: "plus"
        pressed: control.up.pressed
        hovered: control.up.hovered
    }

    contentItem: TextInput {
        text: control.displayText
        font.pixelSize: Theme.textSize
        color: Theme.foreground
        opacity: control.enabled ? 1 : 0.5
        selectionColor: Theme.accent
        selectedTextColor: Theme.accentForeground
        horizontalAlignment: TextInput.AlignHCenter
        verticalAlignment: TextInput.AlignVCenter
        readOnly: !control.editable
        validator: control.validator
        inputMethodHints: Qt.ImhFormattedNumbersOnly
        selectByMouse: true
    }

    background: Rectangle {
        color: Qt.alpha(Theme.foreground, Theme.light ? 0.04 : 0.06)
        border.width: control.activeFocus ? 2 : 1
        border.color: control.activeFocus ? Theme.accent : Qt.alpha(Theme.foreground, 0.16)
        radius: Math.min(4, Theme.radius)
    }
}
