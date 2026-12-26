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

    title: qsTr("Add Torrent")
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
        inputField.text = ""
        inputField.forceActiveFocus()
    }

    function submit() {
        var raw = inputField.text.trim()
        if (raw.length === 0)
            return
        if (raw.indexOf("magnet:") === 0) {
            Engine.addMagnet(raw)
        } else if (raw.indexOf("file://") === 0) {
            Engine.addFile(raw)
        } else {
            Engine.addFile("file://" + raw.split("/").map(encodeURIComponent).join("/"))
        }
        root.accept()
    }

    Connections {
        target: Engine
        function onTorrentFileChosen() {
            root.close()
        }
    }

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        Label {
            Layout.fillWidth: true
            text: qsTr("Paste a magnet link or .torrent file path:")
            color: root.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            EchoTextField {
                id: inputField
                Layout.fillWidth: true
                hint: qsTr("magnet:?xt=urn:btih:…")
                onAccepted: root.submit()
            }

            EchoButton {
                objectName: "browse"
                text: qsTr("Browse…")
                bordered: true
                onClicked: Engine.browseTorrent()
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
                text: qsTr("Add")
                enabled: inputField.text.trim().length > 0
                onClicked: root.submit()
            }
        }
    }
}
