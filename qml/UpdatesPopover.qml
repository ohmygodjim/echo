pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Popup {
    id: popup
    Binding on enter { when: Theme.reducedMotion; value: null }
    Binding on exit { when: Theme.reducedMotion; value: null }

    property var updates: null
    property bool lockUpdate: false // an older VPN lock: "Update lock" is what finishes it
    property bool rightToLeft: false
    property string appFontFamily: "monospace"
    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, popup.surfaceColor, 4.6)
    property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, popup.surfaceColor, 4.6)

    readonly property string state: popup.updates ? String(popup.updates.state) : "idle"
    readonly property var items: popup.updates && popup.updates.items ? popup.updates.items : []
    readonly property bool busy: popup.state === "checking" || popup.state === "building"
    readonly property bool isPackaged: Boolean(popup.updates && popup.updates.packaged === true)

    padding: 14
    // Wider with larger text; scrolls where the window is too low for it.
    width: Math.min(Math.max(340, Theme.textSize * 28), (popup.parent ? popup.parent.width : 380) - 32)
    height: Math.min(implicitHeight, (popup.parent ? popup.parent.height : 520) - 24)
    modal: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: popup.surfaceColor
        border.color: popup.borderColor
        border.width: 1
        radius: Math.min(8, Theme.radius)
    }

    contentItem: Flickable {
        LayoutMirroring.enabled: popup.rightToLeft
        LayoutMirroring.childrenInherit: true
        implicitHeight: column.implicitHeight
        contentHeight: column.implicitHeight
        boundsBehavior: Flickable.StopAtBounds
        clip: true

        ColumnLayout {
            id: column
            width: parent.width
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    text: qsTr("Updates")
                    font.family: popup.appFontFamily
                    font.pixelSize: Theme.textSize
                    font.weight: Font.DemiBold
                    color: Theme.foreground
                }

                EchoIconButton {
                    implicitWidth: 28
                    implicitHeight: 28
                    iconName: "close"
                    iconSize: 12
                    tip: qsTr("Dismiss")
                    onClicked: popup.close()
                }
            }

            Label {
                Layout.fillWidth: true
                font.family: popup.appFontFamily
                font.pixelSize: Math.max(10, Theme.textSize - 1)
                color: popup.mutedColor
                wrapMode: Text.Wrap
                objectName: "updatesStatusText"
                // It may hold a build's output or a path: never read as markup.
                textFormat: Text.PlainText
                text: {
                    if (popup.updates && popup.updates.statusMessage.length > 0)
                        return popup.updates.statusMessage
                    switch (popup.state) {
                    case "checking": return qsTr("Checking for updates…")
                    case "available": return qsTr("Update available")
                    case "building": return qsTr("Building update…")
                    case "ready": return qsTr("Update ready")
                    case "failed": return qsTr("Update failed")
                    default: return popup.updates && popup.updates.checked ? qsTr("Up to date") : qsTr("Not checked yet")
                    }
                }
            }

            EchoSwitch {
                Layout.fillWidth: true
                text: qsTr("Check on startup")
                checked: popup.updates ? Boolean(popup.updates.autoCheck) : true
                onToggled: {
                    if (popup.updates)
                        popup.updates.setAutoCheck(checked)
                }
            }

            Repeater {
                // Finishing the system files stays on offer whatever else happened.
                model: popup.state === "available" ? popup.items
                       : popup.state === "building" ? [] : popup.items.filter(item => item.kind === "system")
                delegate: RowLayout {
                    id: itemRow
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 6

                    readonly property string kind: itemRow.modelData && itemRow.modelData["kind"] !== undefined ? String(itemRow.modelData["kind"]) : ""
                    readonly property string name: itemRow.modelData && itemRow.modelData["name"] !== undefined ? String(itemRow.modelData["name"]) : itemRow.kind
                    readonly property string latest: itemRow.modelData && itemRow.modelData["latest"] !== undefined ? String(itemRow.modelData["latest"]) : ""
                    readonly property bool isSecurity: itemRow.modelData && itemRow.modelData["security"] === true
                    // Made by the updater from the repository it was built
                    // with and a version that passed its check (updater.cpp).
                    readonly property string notesUrl: itemRow.modelData && itemRow.modelData["notesUrl"] !== undefined ? String(itemRow.modelData["notesUrl"]) : ""

                    Rectangle {
                        visible: itemRow.isSecurity
                        Layout.preferredWidth: 6
                        Layout.preferredHeight: 6
                        radius: 3
                        color: popup.warningColor
                    }

                    Label {
                        Layout.fillWidth: true
                        text: itemRow.kind === "system" ? itemRow.name : itemRow.name + " " + itemRow.latest
                        textFormat: Text.PlainText
                        font.family: popup.appFontFamily
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        font.weight: itemRow.isSecurity ? Font.DemiBold : Font.Normal
                        color: itemRow.isSecurity ? popup.warningColor : Theme.foreground
                        wrapMode: Text.Wrap
                    }

                    EchoButton {
                        objectName: "popoverReleaseNotes"
                        visible: itemRow.notesUrl.startsWith("https://")
                        text: qsTr("Release notes")
                        fontPixelSize: Math.max(10, Theme.textSize - 2)
                        leftPadding: 6
                        rightPadding: 6
                        onClicked: Qt.openUrlExternally(itemRow.notesUrl)
                    }

                    EchoButton {
                        visible: itemRow.kind !== "system"
                        text: qsTr("Skip")
                        fontPixelSize: Math.max(10, Theme.textSize - 2)
                        onClicked: {
                            if (popup.updates)
                                popup.updates.skip(itemRow.kind, itemRow.latest)
                        }
                    }

                    AccentButton {
                        objectName: itemRow.kind === "system" ? "finishUpdateButton" : ""
                        visible: itemRow.kind === "system" ? !popup.lockUpdate : !popup.isPackaged
                        text: itemRow.kind !== "system" ? (itemRow.isSecurity ? qsTr("Update now") : qsTr("Update"))
                              : itemRow.latest === "folders" ? qsTr("Allow folders") : qsTr("Finish update")
                        fontPixelSize: Math.max(10, Theme.textSize - 2)
                        onClicked: {
                            if (itemRow.kind === "system" && itemRow.latest === "folders")
                                Setup.applyFolders()
                            else if (popup.updates)
                                popup.updates.install(itemRow.kind)
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: !popup.isPackaged && popup.state === "available" && popup.items.some(item => item.kind === "engine")
                text: qsTr("Transmission's maintainers don't sign 4.1 releases: only GitHub does, which says a release was made on GitHub, not who approved it.")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: popup.appFontFamily
                font.pixelSize: Math.max(10, Theme.textSize - 2)
                color: popup.mutedColor
            }

            Label {
                Layout.fillWidth: true
                objectName: "packagedUpdatesNote"
                visible: popup.isPackaged && popup.state === "available" && popup.items.some(item => item.kind !== "system")
                text: qsTr("Updates arrive through your system package manager.")
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: popup.appFontFamily
                font.pixelSize: Math.max(10, Theme.textSize - 2)
                color: popup.mutedColor
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Item { Layout.fillWidth: true }

                EchoButton {
                    bordered: true
                    enabled: !popup.busy
                    text: qsTr("Check now")
                    fontPixelSize: Math.max(10, Theme.textSize - 1)
                    onClicked: {
                        if (popup.updates)
                            popup.updates.check()
                    }
                }
            }
        }
    }
}
