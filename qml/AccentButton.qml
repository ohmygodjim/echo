pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Button {
    id: control

    property color accentColor: Theme.accent
    property color textColor: Theme.accentForeground
    property int fontPixelSize: Theme.textSize
    property int hPadding: 14

    readonly property color safeAccent: ColorUtil.accentBgForText(control.accentColor, control.textColor, 4.5)

    leftPadding: control.hPadding
    rightPadding: control.hPadding
    // Material insets its background by 6, which would squash a custom one.
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    topPadding: 6
    bottomPadding: 6
    implicitHeight: Math.max(32, label.implicitHeight + 12)
    implicitWidth: label.implicitWidth + control.hPadding * 2

    Keys.onReturnPressed: if (control.enabled) control.clicked()
    Keys.onEnterPressed: if (control.enabled) control.clicked()

    background: Rectangle {
        implicitHeight: Math.max(32, label.implicitHeight + 12)
        implicitWidth: label.implicitWidth + control.hPadding * 2
        radius: Theme.radius
        color: !control.enabled
               ? Qt.alpha(control.safeAccent, 0.35)
               : (control.down
                  ? Qt.darker(control.safeAccent, 1.15)
                  : (control.hovered ? Qt.lighter(control.safeAccent, 1.08) : control.safeAccent))

        FocusRing {
            anchors.margins: -3
            visible: control.visualFocus
        }
    }

    contentItem: Label {
        id: label
        text: control.text
        textFormat: Text.PlainText
        color: control.enabled ? control.textColor : Qt.alpha(control.textColor, 0.72)
        font.pixelSize: control.fontPixelSize
        font.weight: Font.DemiBold
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }
}
