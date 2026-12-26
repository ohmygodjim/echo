pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

ToolTip {
    id: control
    Binding on enter { when: Theme.reducedMotion; value: null }
    Binding on exit { when: Theme.reducedMotion; value: null }

    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    readonly property string appFontFamily: "monospace"

    delay: 350
    padding: 0
    leftPadding: 8
    rightPadding: 8
    topPadding: 5
    bottomPadding: 5

    background: Rectangle {
        color: control.surfaceColor
        border.color: control.borderColor
        border.width: 1
        radius: Math.min(4, Theme.radius)
    }

    contentItem: Label {
        text: control.text
        textFormat: Text.PlainText
        font.family: control.appFontFamily
        font.pixelSize: Math.max(10, Theme.textSize - 1)
        color: Theme.foreground
        wrapMode: Text.Wrap
    }
}
