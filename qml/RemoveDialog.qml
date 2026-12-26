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
    property string torrentHash: ""
    property string torrentName: ""
    property color surfaceColor: Theme.background
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, root.surfaceColor, 4.6)
    property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, root.surfaceColor, 4.6)

    title: qsTr("Remove Transfer")
    modal: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(460, (parent ? parent.width : 520) - 32)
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

    onAboutToShow: {
        keepFilesBtn.forceActiveFocus()
    }

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        Label {
            Layout.fillWidth: true
            text: root.torrentName
            font.weight: Font.DemiBold
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Choose whether to keep the downloaded files on disk or move them to the trash.")
            color: root.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        // In a row where the words fit, else one under another: the language and
        // the text size decide.
        GridLayout {
            id: buttons
            readonly property bool stacked: trashBtn.implicitWidth + cancelBtn.implicitWidth
                + keepFilesBtn.implicitWidth + 3 * columnSpacing > root.availableWidth
            Layout.fillWidth: true
            Layout.topMargin: 6
            columns: stacked ? 1 : 4
            columnSpacing: 8
            rowSpacing: 8

            EchoButton {
                id: trashBtn
                Layout.fillWidth: buttons.stacked
                text: qsTr("Remove & Trash Files")
                bordered: true
                tint: root.errorColor
                borderColor: root.errorColor
                onClicked: {
                    if (root.torrentHash.length > 0)
                        Torrents.remove(root.torrentHash, true)
                    root.accept()
                }
            }

            Item {
                visible: !buttons.stacked
                Layout.fillWidth: true
            }

            EchoButton {
                id: cancelBtn
                Layout.fillWidth: buttons.stacked
                text: qsTr("Cancel")
                onClicked: root.reject()
            }

            AccentButton {
                id: keepFilesBtn
                Layout.fillWidth: buttons.stacked
                text: qsTr("Remove (Keep Files)")
                Keys.onReturnPressed: keepFilesBtn.clicked()
                Keys.onEnterPressed: keepFilesBtn.clicked()
                onClicked: {
                    if (root.torrentHash.length > 0)
                        Torrents.remove(root.torrentHash, false)
                    root.accept()
                }
            }
        }
    }
}
