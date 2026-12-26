pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil
import "RenameReason.js" as RenameReason

// The quiet note under the header: what was last renamed, or could be.
Rectangle {
    id: strip

    property real maxWidth: 820
    property int gutter: 24
    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, strip.surfaceColor, 4.6)

    readonly property var note: Movies.note
    readonly property bool offer: strip.note.state === "offer"
    readonly property int smallText: Math.max(10, Theme.textSize - 1)

    signal editRequested(string hash)

    visible: strip.note.hash !== undefined
    Layout.fillWidth: true
    implicitHeight: row.implicitHeight + 14
    color: strip.surfaceColor

    Rectangle {
        height: 1
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        color: strip.borderColor
    }

    RowLayout {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(0, Math.min(parent.width, strip.maxWidth) - 2 * strip.gutter)
        spacing: 8

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            Label {
                objectName: "renameNote"
                Layout.fillWidth: true
                text: strip.note.to === undefined ? ""
                      : strip.offer ? qsTr("Rename to “%1”?").arg(strip.note.to)
                      : qsTr("Renamed to “%1”").arg(strip.note.to)
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.pixelSize: strip.smallText
                color: Theme.foreground
            }
            Label {
                Layout.fillWidth: true
                visible: strip.offer && text.length > 0
                text: strip.offer ? RenameReason.text(strip.note.reason) : ""
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.pixelSize: Math.max(10, Theme.textSize - 2)
                color: strip.mutedColor
            }
        }

        // A name that is taken has to be changed first.
        EchoButton {
            objectName: "renameNow"
            visible: strip.offer && strip.note.reason !== "clash"
            bordered: true
            fontPixelSize: strip.smallText
            text: qsTr("Rename")
            onClicked: Movies.rename(strip.note.hash, strip.note.to)
        }
        EchoButton {
            objectName: "renameEdit"
            visible: strip.offer
            fontPixelSize: strip.smallText
            text: qsTr("Edit…")
            onClicked: strip.editRequested(strip.note.hash)
        }
        EchoButton {
            objectName: "renameUndo"
            visible: strip.note.state === "renamed"
            bordered: true
            fontPixelSize: strip.smallText
            text: qsTr("Undo")
            onClicked: Movies.undoRename(strip.note.hash)
        }
        EchoIconButton {
            objectName: "renameDismiss"
            implicitWidth: 28
            implicitHeight: 28
            iconName: "close"
            iconSize: 14
            tip: qsTr("Dismiss")
            onClicked: Movies.dismissRename(strip.note.hash)
        }
    }
}
