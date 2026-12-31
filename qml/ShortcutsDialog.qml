pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Dialog {
    id: root
    Binding on enter { when: Theme.reducedMotion; value: null }
    Binding on exit { when: Theme.reducedMotion; value: null }

    property bool rightToLeft: false
    property color surfaceColor: Theme.background
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, root.surfaceColor, 4.6)

    title: qsTr("Keyboard Shortcuts")
    modal: true
    focus: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(420, (parent ? parent.width : 520) - 32)
    height: Math.min(implicitHeight, (parent ? parent.height : 520) - 24)
    padding: 18

    background: Rectangle {
        color: root.surfaceColor
        border.color: root.borderColor
        border.width: 1
        radius: Theme.radius
    }

    Overlay.modal: Rectangle {
        color: ColorUtil.scrimColor(Theme.background, Theme.foreground, Theme.colors.darker_background, Theme.light)
    }

    header: Label {
        text: root.title
        font.pixelSize: Theme.textSize + 4
        font.weight: Font.DemiBold
        color: Theme.foreground
        leftPadding: 18
        rightPadding: 18
        topPadding: 16
        bottomPadding: 4
        elide: Text.ElideRight
    }

    contentItem: Flickable {
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        implicitHeight: keys.implicitHeight
        contentHeight: keys.implicitHeight
        clip: true

        GridLayout {
            id: keys
            width: parent.width
            columns: 2
            columnSpacing: 18
            rowSpacing: 7

            Repeater {
                model: [
                    "Ctrl+O", qsTr("Add a torrent"),
                    "Ctrl+F", qsTr("Filter by name"),
                    "↑ ↓", qsTr("Select a transfer"),
                    "Space", qsTr("Pause or resume"),
                    "Ctrl+I", qsTr("Show or hide the inspector"),
                    "Ctrl+M", qsTr("Move to Movies"),
                    "Delete", qsTr("Remove…"),
                    "Esc", qsTr("Close or clear"),
                    "Ctrl+,", qsTr("Settings"),
                    "?", qsTr("Show these shortcuts"),
                    "Ctrl+Q", qsTr("Quit")
                ]
                delegate: Label {
                    id: cell
                    required property int index
                    required property string modelData
                    Layout.fillWidth: cell.index % 2 === 1
                    text: cell.modelData
                    textFormat: Text.PlainText
                    wrapMode: cell.index % 2 === 1 ? Text.Wrap : Text.NoWrap
                    color: cell.index % 2 === 1 ? Theme.foreground : root.mutedColor
                    font.weight: cell.index % 2 === 1 ? Font.Normal : Font.DemiBold
                }
            }
        }
    }
}
