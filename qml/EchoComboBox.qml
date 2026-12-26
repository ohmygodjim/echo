pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import EchoTorrent
import "ColorUtil.js" as ColorUtil

ComboBox {
    id: control

    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color hoverColor: ColorUtil.hoverFill(Theme.background, Theme.foreground, Theme.light)
    readonly property int rRow: Math.min(6, Theme.radius)
    readonly property int rChip: Math.min(4, Theme.radius)

    readonly property string appFontFamily: "monospace"

    implicitHeight: Math.max(30, Theme.textSize + 16)
    implicitWidth: Math.max(96, Theme.textSize * 9)
    topInset: 0
    bottomInset: 0
    leftInset: 0
    rightInset: 0
    leftPadding: 10
    rightPadding: 24
    topPadding: 0
    bottomPadding: 0
    font.family: control.appFontFamily
    font.pixelSize: Math.max(10, Theme.textSize - 1)

    background: Rectangle {
        implicitWidth: 96
        implicitHeight: control.implicitHeight
        radius: control.rChip
        color: control.hovered || control.popup.visible ? control.hoverColor : "transparent"
        border.width: 1
        border.color: control.visualFocus || control.popup.visible ? Theme.accent : control.borderColor
    }

    indicator: EchoIcon {
        x: control.mirrored ? 8 : control.width - width - 8
        y: (control.height - height) / 2
        name: "chevron"
        size: 12
        color: ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
    }

    contentItem: Label {
        text: control.displayText
        textFormat: Text.PlainText
        font.pixelSize: control.font.pixelSize
        font.weight: Font.Medium
        color: Theme.foreground
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }

    delegate: ItemDelegate {
        id: itemDelegate
        required property int index
        required property var modelData
        width: control.popup.width
        implicitHeight: Math.max(30, Theme.textSize + 16)
        highlighted: control.highlightedIndex === itemDelegate.index

        background: Rectangle {
            radius: Math.max(0, control.rChip - 1)
            color: itemDelegate.highlighted ? control.hoverColor : "transparent"
        }

        contentItem: Label {
            text: itemDelegate.modelData !== undefined ? String(itemDelegate.modelData) : ""
            textFormat: Text.PlainText
            font.pixelSize: control.font.pixelSize
            font.weight: control.currentIndex === itemDelegate.index ? Font.DemiBold : Font.Normal
            color: control.currentIndex === itemDelegate.index
                   ? ColorUtil.semanticOn(Theme.accent, Theme.foreground, control.surfaceColor, 4.6) : Theme.foreground
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }

    popup: Popup {
        Binding on enter { when: Theme.reducedMotion; value: null }
        Binding on exit { when: Theme.reducedMotion; value: null }
        y: control.height + 4
        width: Math.max(control.width, 132)
        implicitHeight: contentItem.implicitHeight + 8
        padding: 4

        background: Rectangle {
            color: control.surfaceColor
            border.color: control.borderColor
            border.width: 1
            radius: control.rRow
        }

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            ScrollIndicator.vertical: ScrollIndicator {}
        }
    }
}
