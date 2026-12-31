pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Rectangle {
    id: strip

    property var updates: null
    property bool lockUpdate: false // an older VPN lock: "Update lock" is what finishes it
    property real maxWidth: 820
    property int gutter: 24
    property string appFontFamily: "monospace"
    property int motionDuration: 150
    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, strip.surfaceColor, 4.6)
    property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, Theme.background, 4.6)
    property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, Theme.background, 4.6)
    property color successColor: ColorUtil.semanticOn(Theme.colors.green !== undefined ? Theme.colors.green : Theme.accent, Theme.foreground, Theme.background, 4.6)

    property string dismissedKey: ""

    readonly property string updateState: strip.updates ? String(strip.updates.state) : "idle"
    readonly property var items: strip.updates && strip.updates.items ? strip.updates.items : []
    readonly property bool isPackaged: Boolean(strip.updates && strip.updates.packaged === true)
    readonly property var firstItem: {
        for (let i = 0; i < strip.items.length; i++) {
            if (strip.items[i] && strip.items[i]["kind"] === "system")
                return strip.items[i]
        }
        for (let i = 0; i < strip.items.length; i++) {
            if (strip.items[i] && strip.items[i]["security"] === true)
                return strip.items[i]
        }
        return strip.items.length > 0 ? strip.items[0] : null
    }
    readonly property string itemKind: strip.firstItem && strip.firstItem["kind"] !== undefined ? String(strip.firstItem["kind"]) : ""
    readonly property string itemName: strip.firstItem && strip.firstItem["name"] !== undefined ? String(strip.firstItem["name"]) : strip.itemKind
    readonly property string itemLatest: strip.firstItem && strip.firstItem["latest"] !== undefined ? String(strip.firstItem["latest"]) : ""
    readonly property string itemCurrent: strip.firstItem && strip.firstItem["current"] !== undefined ? String(strip.firstItem["current"]) : ""
    readonly property string itemNotesUrl: strip.firstItem && strip.firstItem["notesUrl"] !== undefined ? String(strip.firstItem["notesUrl"]) : ""
    readonly property bool isSecurity: strip.firstItem && strip.firstItem["security"] === true
    readonly property string currentKey: strip.updateState + ":" + strip.itemKind + ":" + strip.itemLatest
    readonly property string statusMessage: strip.updates ? String(strip.updates.statusMessage) : ""
    // The system files come first in the list when they need finishing.
    readonly property bool needsFinishing: strip.itemKind === "system" && (strip.updateState === "available" || strip.updateState === "failed")

    readonly property bool activeState: strip.updateState === "available" || strip.updateState === "building"
                                        || strip.updateState === "ready" || strip.updateState === "failed"
    visible: strip.activeState && strip.dismissedKey !== strip.currentKey
             && !(strip.lockUpdate && strip.needsFinishing)

    Layout.fillWidth: true
    implicitHeight: innerRow.implicitHeight + 14

    color: {
        if (strip.updateState === "failed")
            return ColorUtil.mix(Theme.background, strip.errorColor, 0.16)
        if (strip.updateState === "ready")
            return ColorUtil.mix(Theme.background, strip.successColor, 0.14)
        if (strip.updateState === "available" && strip.isSecurity)
            return ColorUtil.mix(Theme.background, strip.warningColor, 0.16)
        return strip.surfaceColor
    }

    Rectangle {
        visible: (strip.updateState === "available" && strip.isSecurity)
                 || strip.updateState === "ready"
                 || strip.updateState === "failed"
        width: 2
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        color: strip.updateState === "failed"
               ? strip.errorColor
               : (strip.updateState === "ready" ? strip.successColor : strip.warningColor)
    }

    Rectangle {
        height: 1
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        color: strip.updateState === "failed"
               ? Qt.alpha(strip.errorColor, 0.35)
               : (strip.updateState === "ready" ? Qt.alpha(strip.successColor, 0.35) : strip.borderColor)
    }

    RowLayout {
        id: innerRow
        anchors.verticalCenter: parent.verticalCenter
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(0, Math.min(parent.width, strip.maxWidth) - strip.gutter * 2)
        spacing: 10

        Rectangle {
            visible: strip.updateState === "available" && !strip.isSecurity
            Layout.preferredWidth: 6
            Layout.preferredHeight: 6
            radius: 3
            color: Theme.accent
        }

        Label {
            objectName: "updateStripText"
            Layout.fillWidth: true
            font.family: strip.appFontFamily
            font.pixelSize: Math.max(10, Theme.textSize - 1)
            font.weight: (strip.updateState === "available" && strip.isSecurity) ? Font.DemiBold : Font.Normal
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: {
                if (strip.updateState === "failed")
                    return strip.errorColor
                if (strip.updateState === "ready")
                    return strip.successColor
                if (strip.updateState === "available" && strip.isSecurity)
                    return strip.warningColor
                return Theme.foreground
            }
            // While it works, waits or has failed, the updater's own words say
            // which of its cases this is.
            text: {
                if (strip.updateState === "available" && strip.itemKind !== "system") {
                    if (strip.isPackaged) {
                        if (strip.isSecurity)
                            return qsTr("Security update: %1 %2 — update through your package manager").arg(strip.itemName).arg(strip.itemLatest)
                        return qsTr("%1 %2 available via system update").arg(strip.itemName).arg(strip.itemLatest)
                    }
                    if (strip.isSecurity)
                        return qsTr("Security update: %1 %2").arg(strip.itemName).arg(strip.itemLatest)
                    return qsTr("%1 %2 available (from %3)").arg(strip.itemName).arg(strip.itemLatest).arg(strip.itemCurrent)
                }
                if (strip.statusMessage.length > 0)
                    return strip.statusMessage
                return strip.updateState === "failed" ? qsTr("Update failed") : qsTr("Building update…")
            }
        }

        EchoButton {
            visible: strip.updateState === "available" && strip.itemNotesUrl.startsWith("https://")
            text: qsTr("Release notes")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: Qt.openUrlExternally(strip.itemNotesUrl)
        }

        EchoButton {
            visible: strip.updateState === "available" && strip.itemKind !== "system"
            text: qsTr("Skip")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (strip.updates)
                    strip.updates.skip(strip.itemKind, strip.itemLatest)
                strip.dismissedKey = strip.currentKey
            }
        }

        AccentButton {
            objectName: strip.itemLatest === "folders" ? "allowFoldersButton" : "finishUpdateButton"
            visible: strip.needsFinishing
            text: strip.itemLatest === "folders" ? qsTr("Allow folders") : qsTr("Finish update")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (strip.itemLatest === "folders")
                    Setup.applyFolders()
                else if (strip.updates)
                    strip.updates.install("system")
            }
        }

        AccentButton {
            visible: !strip.needsFinishing
                     && ((strip.updateState === "available" && !strip.isPackaged) || strip.updateState === "failed")
            text: strip.updateState === "failed" ? qsTr("Retry") : (strip.isSecurity ? qsTr("Update now") : qsTr("Update"))
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (!strip.updates)
                    return
                if (strip.updateState === "failed")
                    strip.updates.check()
                else
                    strip.updates.install(strip.itemKind)
            }
        }

        EchoIconButton {
            visible: strip.updateState === "available" || strip.updateState === "failed"
            implicitWidth: 28
            implicitHeight: 28
            iconName: "close"
            iconSize: 12
            tip: qsTr("Dismiss")
            onClicked: strip.dismissedKey = strip.currentKey
        }
    }
}
