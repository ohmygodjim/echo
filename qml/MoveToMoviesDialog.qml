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
    property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, root.surfaceColor, 4.6)

    property var suggestion: ({})
    // The name offered, to tell whether the user has changed it.
    property string offered: ""

    title: qsTr("Move to Movies")
    modal: true
    anchors.centerIn: Overlay.overlay
    width: Math.min(480, (parent ? parent.width : 520) - 32)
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

    function refreshSuggestion(nameOverride) {
        if (root.torrentHash.length === 0) {
            root.suggestion = {}
            return
        }
        root.suggestion = Movies.suggest(root.torrentHash, nameOverride)
    }

    onAboutToShow: {
        var s = Movies.suggest(root.torrentHash, "")
        root.suggestion = s
        root.offered = s.folderName !== undefined ? String(s.folderName) : ""
        folderField.text = root.offered
        folderField.forceActiveFocus()
    }

    // The resolution and HDR tags come from reading the video, which can end
    // after the dialog opened. What the user typed is never written over.
    Connections {
        target: Movies
        enabled: root.opened
        function onSuggestionChanged(hash: string) {
            if (hash !== root.torrentHash)
                return
            if (folderField.text !== root.offered) {
                root.refreshSuggestion(folderField.text)
                return
            }
            root.refreshSuggestion("")
            root.offered = root.suggestion.folderName !== undefined ? String(root.suggestion.folderName) : ""
            folderField.text = root.offered
        }
    }

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        Label {
            Layout.fillWidth: true
            text: root.torrentName
            font.weight: Font.DemiBold
            elide: Text.ElideRight
            textFormat: Text.PlainText
        }

        Label {
            Layout.fillWidth: true
            text: qsTr("Folder name:")
            color: root.mutedColor
            textFormat: Text.PlainText
        }

        EchoTextField {
            id: folderField
            Layout.fillWidth: true
            objectName: "folderName"
            onTextEdited: root.refreshSuggestion(folderField.text)
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: previewCol.implicitHeight + 16
            color: Qt.alpha(Theme.foreground, 0.05)
            border.color: root.borderColor
            border.width: 1
            radius: Math.min(6, Theme.radius)

            ColumnLayout {
                id: previewCol
                anchors.fill: parent
                anchors.margins: 8
                spacing: 4

                Label {
                    Layout.fillWidth: true
                    text: root.suggestion.targetPath !== undefined ? String(root.suggestion.targetPath) : ""
                    wrapMode: Text.Wrap
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                    textFormat: Text.PlainText
                }

                Label {
                    Layout.fillWidth: true
                    visible: root.suggestion.note !== undefined && String(root.suggestion.note).length > 0
                    text: root.suggestion.note !== undefined ? String(root.suggestion.note) : ""
                    color: root.suggestion.exists ? root.errorColor : root.warningColor
                    wrapMode: Text.Wrap
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                    textFormat: Text.PlainText
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 4
            spacing: 8

            Item { Layout.fillWidth: true }

            EchoButton {
                text: qsTr("Cancel")
                onClicked: root.reject()
            }

            AccentButton {
                text: qsTr("Move & Keep Seeding")
                enabled: folderField.text.trim().length > 0
                         && !root.suggestion.exists
                         && Movies.movingHash.length === 0
                onClicked: {
                    Movies.move(root.torrentHash, folderField.text.trim())
                    root.accept()
                }
            }
        }
    }
}
