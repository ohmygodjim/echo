pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

// Over the window while Quit stops the engine. It closes by no key or click
// outside: the window goes once the engine has stopped, or by a choice here.
Dialog {
    id: root
    Binding on enter { when: Theme.reducedMotion; value: null }
    Binding on exit { when: Theme.reducedMotion; value: null }

    property bool rightToLeft: false
    property bool failed: false
    property color surfaceColor: Theme.background
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, root.surfaceColor, 4.6)

    signal retry()
    signal closeAnyway()

    title: root.failed ? qsTr("Echo couldn't stop the engine") : qsTr("Stopping…")
    modal: true
    focus: true
    closePolicy: Popup.NoAutoClose
    anchors.centerIn: Overlay.overlay
    width: Math.min(420, (parent ? parent.width : 520) - 32)
    padding: 18

    onFailedChanged: if (root.failed) retryBtn.forceActiveFocus()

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
        textFormat: Text.PlainText
        font.pixelSize: Theme.textSize + 4
        font.weight: Font.DemiBold
        color: Theme.foreground
        leftPadding: 18
        rightPadding: 18
        topPadding: 16
        bottomPadding: 4
        wrapMode: Text.Wrap
    }

    contentItem: ColumnLayout {
        LayoutMirroring.enabled: root.rightToLeft
        LayoutMirroring.childrenInherit: true
        spacing: 12

        Label {
            objectName: "quitMessage"
            Layout.fillWidth: true
            text: root.failed ? qsTr("It didn't finish stopping in time.")
                              : qsTr("Echo closes once the engine has stopped.")
            color: root.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        Label {
            Layout.fillWidth: true
            visible: root.failed
            text: qsTr("Downloads may still be running.")
            color: root.mutedColor
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
        }

        // In a row where the words fit, else one under another.
        GridLayout {
            id: buttons
            readonly property bool stacked: anywayBtn.implicitWidth + retryBtn.implicitWidth
                + 2 * columnSpacing > root.availableWidth
            visible: root.failed
            Layout.fillWidth: true
            Layout.topMargin: 6
            columns: stacked ? 1 : 3
            columnSpacing: 8
            rowSpacing: 8

            Item {
                visible: !buttons.stacked
                Layout.fillWidth: true
            }

            EchoButton {
                id: anywayBtn
                objectName: "quitAnyway"
                Layout.fillWidth: buttons.stacked
                text: qsTr("Close anyway")
                onClicked: root.closeAnyway()
            }

            AccentButton {
                id: retryBtn
                objectName: "quitRetry"
                Layout.fillWidth: buttons.stacked
                text: qsTr("Try again")
                onClicked: root.retry()
            }
        }
    }
}
