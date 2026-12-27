pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

ColumnLayout {
    id: section

    property var vpn: null
    property bool setupComplete: true
    property bool engineRunning: true
    property string appFontFamily: "monospace"

    readonly property bool isExposed: section.vpn ? section.vpn.exposed === true : false
    readonly property bool isConfigured: section.vpn ? section.vpn.configured === true : false
    readonly property bool isPendingApply: section.vpn ? section.vpn.pendingApply === true : false
    readonly property bool isApplying: section.vpn ? section.vpn.applying === true : false
    readonly property bool isConnected: section.vpn ? section.vpn.connected === true : false
    readonly property string rawLockState: section.vpn && section.vpn.lockState ? String(section.vpn.lockState) : ""
    readonly property string applyMessage: section.vpn && section.vpn.applyMessage ? String(section.vpn.applyMessage) : ""
    readonly property string providerName: section.vpn
                                           ? ColorUtil.vpnProviderDisplayName(section.vpn.providerName, section.vpn.detected, section.interfaceName)
                                           : ""
    readonly property string interfaceName: section.vpn && section.vpn.interfaceName ? String(section.vpn.interfaceName) : ""
    readonly property string selectedInterface: section.vpn && section.vpn.selectedInterface ? String(section.vpn.selectedInterface) : ""

    readonly property string lockState: {
        var state = ""
        if (section.rawLockState.length > 0)
            state = section.rawLockState
        else if (!section.isConfigured)
            state = "none"
        else if (section.isApplying)
            state = "applying"
        else
            state = section.isConnected ? "on" : "down"
        if (state === "down" && section.isConfigured && section.isConnected && !section.isExposed && section.engineRunning)
            return "unverified"
        return state
    }
    readonly property bool isProtected: section.lockState === "on" && !section.isExposed

    readonly property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    readonly property color mutedColor: ColorUtil.mutedOn(Theme.foreground, section.surfaceColor, 4.6)
    readonly property color successColor: ColorUtil.semanticOn(Theme.colors.green !== undefined ? Theme.colors.green : Theme.accent, Theme.foreground, section.surfaceColor, 4.6)
    readonly property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, section.surfaceColor, 4.6)
    readonly property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, section.surfaceColor, 4.6)

    readonly property color statusColor: {
        if (section.isExposed || section.lockState === "mismatch" || section.lockState === "failed" || section.lockState === "down")
            return section.errorColor
        if (section.lockState === "noTraffic")
            return section.warningColor
        if (section.isProtected)
            return section.successColor
        return section.mutedColor
    }

    readonly property string statusLabel: {
        if (section.isExposed)
            return qsTr("Exposed")
        if (section.lockState === "on")
            return qsTr("VPN On")
        if (section.lockState === "noTraffic")
            return qsTr("No traffic")
        if (section.lockState === "mismatch")
            return qsTr("Lock mismatch")
        if (section.lockState === "failed")
            return qsTr("Lock failed")
        if (section.lockState === "applying")
            return qsTr("Applying lock…")
        if (section.lockState === "unverified")
            return qsTr("Checking…")
        if (section.lockState === "down")
            return qsTr("Off")
        return qsTr("Not set")
    }

    spacing: 10

    // Header showing lock state pill + locked provider/interface badge
    RowLayout {
        Layout.fillWidth: true
        spacing: 8

        Label {
            textFormat: Text.PlainText
            color: Theme.foreground
            font.pixelSize: Theme.textSize
            font.weight: Font.DemiBold
            text: qsTr("VPN lock")
        }

        Rectangle {
            implicitWidth: pillRow.implicitWidth + 12
            implicitHeight: Math.max(20, pillRow.implicitHeight + 4)
            radius: Math.min(10, Theme.radius + 5)
            color: ColorUtil.mix(section.surfaceColor, section.statusColor, 0.14)
            border.width: 1
            border.color: Qt.alpha(section.statusColor, 0.35)

            RowLayout {
                id: pillRow
                anchors.centerIn: parent
                spacing: 5

                Rectangle {
                    visible: section.isProtected
                    Layout.preferredWidth: 6
                    Layout.preferredHeight: 6
                    radius: 3
                    color: section.successColor
                }

                Label {
                    textFormat: Text.PlainText
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    font.weight: Font.DemiBold
                    color: section.statusColor
                    text: section.statusLabel
                }
            }
        }

        Item { Layout.fillWidth: true }

        RowLayout {
            visible: section.isConfigured
            spacing: 6

            Label {
                visible: section.providerName.length > 0
                textFormat: Text.PlainText
                color: Theme.foreground
                font.pixelSize: Math.max(10, Theme.textSize - 1)
                text: section.providerName
            }

            Rectangle {
                visible: section.interfaceName.length > 0
                implicitWidth: lockedIfaceLabel.implicitWidth + 10
                implicitHeight: lockedIfaceLabel.implicitHeight + 4
                radius: Math.min(4, Theme.radius)
                color: Qt.alpha(Theme.foreground, Theme.light ? 0.06 : 0.10)

                Label {
                    id: lockedIfaceLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    font.family: section.appFontFamily
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    color: section.mutedColor
                    text: section.interfaceName
                }
            }
        }
    }

    // Inline picker to switch VPN
    VpnPicker {
        Layout.fillWidth: true
        vpn: section.vpn
        compact: true
        appFontFamily: section.appFontFamily
        selectedInterface: section.selectedInterface.length > 0 ? section.selectedInterface : section.interfaceName
        selectedProvider: section.providerName
    }

    // Pending apply / applying row
    RowLayout {
        visible: section.setupComplete && section.isConfigured && (section.isPendingApply || section.isApplying)
        Layout.fillWidth: true
        spacing: 10

        Label {
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.pixelSize: Math.max(10, Theme.textSize - 1)
            color: section.isApplying ? section.mutedColor : section.warningColor
            text: section.isApplying
                  ? (section.applyMessage.length > 0 ? section.applyMessage : qsTr("Applying VPN lock…"))
                  : qsTr("Apply the VPN lock to switch to %1.").arg(section.selectedInterface)
        }

        AccentButton {
            enabled: !section.isApplying
            text: section.isApplying ? qsTr("Applying VPN lock…") : qsTr("Apply VPN lock")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (section.vpn && typeof section.vpn.applyLock === "function")
                    section.vpn.applyLock()
            }
        }
    }

    // IPv6 always-blocked note (Echo 1.0 §7)
    Label {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font.pixelSize: Math.max(10, Theme.textSize - 2)
        color: section.mutedColor
        text: qsTr("IPv6 traffic is always blocked for the torrent engine.")
    }
}
