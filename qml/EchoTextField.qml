pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

// Material floats its placeholder onto the field's border, which a field with
// its own background can't make room for, so the hint is a label inside.
TextField {
    id: control

    property string hint: ""

    implicitHeight: Math.max(32, Theme.textSize + 18)
    // Material insets the background to make room for a floating placeholder.
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    leftPadding: 10
    rightPadding: 10
    topPadding: 0
    bottomPadding: 0
    verticalAlignment: TextInput.AlignVCenter
    selectByMouse: true
    clip: true

    background: Rectangle {
        color: Qt.alpha(Theme.foreground, Theme.light ? 0.04 : 0.06)
        border.color: control.activeFocus ? Theme.accent : Qt.alpha(Theme.foreground, 0.16)
        border.width: control.activeFocus ? 2 : 1
        radius: Math.min(4, Theme.radius)
    }

    Label {
        anchors.fill: parent
        anchors.leftMargin: control.leftPadding
        anchors.rightMargin: control.rightPadding
        visible: control.text.length === 0
        text: control.hint
        textFormat: Text.PlainText
        color: ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
        font.pixelSize: control.font.pixelSize
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
