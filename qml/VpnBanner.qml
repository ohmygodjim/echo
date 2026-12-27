pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Rectangle {
    id: banner
    objectName: "vpnBanner"

    property var vpn: null
    property bool engineVpnBlocked: false
    property bool engineRunning: true
    property real maxWidth: 820
    property int gutter: 24
    property string appFontFamily: "monospace"

    signal setupRequested()
    signal restartEngineRequested()

    readonly property bool isExposed: banner.vpn ? banner.vpn.exposed === true : false
    readonly property bool isConfigured: banner.vpn && banner.vpn["configured"] !== undefined ? Boolean(banner.vpn["configured"]) : true
    readonly property bool isPendingApply: banner.vpn ? banner.vpn.pendingApply === true : false
    readonly property bool isApplying: banner.vpn ? banner.vpn.applying === true : false
    readonly property string applyMessage: banner.vpn && banner.vpn.applyMessage ? String(banner.vpn.applyMessage) : ""
    readonly property string rawLockState: banner.vpn && banner.vpn["lockState"] !== undefined && banner.vpn.lockState ? String(banner.vpn.lockState) : ""
    readonly property bool isConnected: banner.vpn ? banner.vpn.connected === true : false
    readonly property bool isConnecting: banner.vpn ? banner.vpn.connecting === true : false
    readonly property bool canConnect: banner.vpn && banner.vpn["canConnect"] !== undefined ? Boolean(banner.vpn["canConnect"]) : true
    readonly property string statusText: banner.vpn && banner.vpn.statusText ? String(banner.vpn.statusText) : ""
    readonly property string providerName: banner.vpn
                                           ? ColorUtil.vpnProviderDisplayName(banner.vpn.providerName, banner.vpn.detected, banner.interfaceName)
                                           : ""
    readonly property string interfaceName: banner.vpn && banner.vpn.interfaceName ? String(banner.vpn.interfaceName) : ""
    readonly property string selectedInterface: banner.vpn && banner.vpn.selectedInterface ? String(banner.vpn.selectedInterface) : ""
    readonly property string connectError: banner.vpn && banner.vpn.connectError ? String(banner.vpn.connectError) : ""

    // Effective lock state: falls back gracefully when lockState is absent.
    readonly property string lockState: {
        var state = ""
        if (banner.rawLockState.length > 0)
            state = banner.rawLockState
        else if (!banner.isConfigured)
            state = "none"
        else if (banner.isApplying)
            state = "applying"
        else
            state = banner.isConnected ? "on" : "down"
        if (state === "down" && banner.isConfigured && banner.isConnected && !banner.isExposed && banner.engineRunning)
            return "unverified"
        return state
    }

    // Priority order matches Echo 1.0 security invariants: exposed always wins.
    readonly property string mode: {
        if (!banner.vpn)
            return "none"
        if (banner.isExposed)
            return "exposed"
        if (banner.lockState === "none" || !banner.isConfigured)
            return "unconfigured"
        if (banner.lockState === "applying" || banner.isApplying)
            return "applying"
        if (banner.lockState === "unverified")
            return "unverified"
        if (banner.lockState === "mismatch")
            return "mismatch"
        if (banner.lockState === "failed")
            return "failed"
        if (banner.lockState === "noTraffic")
            return "noTraffic"
        if (banner.lockState === "down")
            return banner.canConnect ? "off-connectable" : "off-manual"
        if (banner.lockState === "on" && banner.engineVpnBlocked)
            return "restart-engine"
        if (banner.lockState === "on" && banner.isPendingApply)
            return "pending"
        return "none"
    }

    readonly property bool isError: banner.mode === "exposed"
                                    || banner.mode === "unconfigured"
                                    || banner.mode === "mismatch"
                                    || banner.mode === "failed"
                                    || banner.mode === "off-connectable"
                                    || banner.mode === "off-manual"
    readonly property bool isCalm: banner.mode === "applying" || banner.mode === "unverified"
    readonly property color errorBase: Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent
    readonly property color warningBase: Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent
    readonly property color toneBase: banner.isCalm
                                      ? ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
                                      : (banner.isError ? banner.errorBase : banner.warningBase)
    readonly property color washColor: ColorUtil.mix(Theme.background, banner.toneBase, banner.isCalm ? 0.08 : 0.16)
    readonly property color accentColor: banner.isCalm
                                         ? ColorUtil.mutedOn(Theme.foreground, banner.washColor, 4.6)
                                         : ColorUtil.semanticOn(banner.toneBase, Theme.foreground, banner.washColor, 4.6)

    visible: banner.mode !== "none"
    Layout.fillWidth: true
    implicitHeight: innerRow.implicitHeight + 14
    color: banner.washColor

    Rectangle {
        width: 2
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        color: banner.accentColor
    }

    Rectangle {
        height: 1
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        color: Qt.alpha(banner.accentColor, 0.35)
    }

    RowLayout {
        id: innerRow
        anchors.verticalCenter: parent.verticalCenter
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(0, Math.min(parent.width, banner.maxWidth) - banner.gutter * 2)
        spacing: 12

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 2

            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: banner.appFontFamily
                font.pixelSize: Math.max(10, Theme.textSize - 1)
                font.weight: Font.DemiBold
                color: banner.accentColor
                text: {
                    if (banner.mode === "exposed")
                        return qsTr("VPN protection is not active — traffic may leave directly.")
                    if (banner.mode === "unconfigured")
                        return qsTr("No VPN is set. Set up a VPN before downloading.")
                    if (banner.mode === "applying")
                        return banner.applyMessage.length > 0 ? banner.applyMessage : qsTr("Applying VPN lock…")
                    if (banner.mode === "unverified") {
                        if (banner.providerName.length > 0)
                            return qsTr("Checking that %1 carries Echo's traffic…").arg(banner.providerName)
                        return qsTr("Checking that the VPN carries Echo's traffic…")
                    }
                    if (banner.mode === "mismatch") {
                        const target = banner.providerName.length > 0 ? banner.providerName : banner.interfaceName
                        if (target.length > 0)
                            return qsTr("The VPN lock or firewall rules don't match %1, so torrents are stopped. Apply the VPN lock to restore them.").arg(target)
                        return qsTr("The VPN lock or firewall rules don't match this tunnel, so torrents are stopped. Apply the VPN lock to restore them.")
                    }
                    if (banner.mode === "failed")
                        return qsTr("The VPN lock or firewall rule failed to load, so nothing can leave. Choose Retry lock to restore it.")
                    if (banner.mode === "noTraffic") {
                        const label = banner.providerName.length > 0 ? banner.providerName : banner.interfaceName
                        if (label.length > 0)
                            return qsTr("Connected to %1, but nothing gets through.").arg(label)
                        return qsTr("VPN is connected, but nothing gets through.")
                    }
                    if (banner.mode === "pending") {
                        const currentLabel = banner.providerName.length > 0 ? banner.providerName : banner.interfaceName
                        const nextLabel = banner.selectedInterface
                        return qsTr("Echo is still locked to %1. Apply the VPN lock to switch to %2.")
                            .arg(currentLabel).arg(nextLabel)
                    }
                    if (banner.mode === "off-connectable") {
                        if (banner.providerName.length > 0)
                            return qsTr("%1 is off, so torrents are held back.").arg(banner.providerName)
                        if (banner.statusText.length > 0)
                            return banner.statusText
                        return qsTr("Your VPN is off, so torrents are held back.")
                    }
                    if (banner.mode === "off-manual") {
                        const name = banner.interfaceName.length > 0 ? banner.interfaceName : banner.providerName
                        return qsTr("Connect your VPN (%1) to resume.").arg(name)
                    }
                    if (banner.mode === "restart-engine") {
                        const backName = banner.providerName.length > 0 ? banner.providerName : banner.interfaceName
                        return qsTr("%1 is back. Restart the engine to resume.").arg(backName)
                    }
                    return ""
                }
            }

            Label {
                visible: banner.mode === "off-connectable" && banner.connectError.length > 0
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font.family: banner.appFontFamily
                font.pixelSize: Math.max(10, Theme.textSize - 2)
                color: ColorUtil.mutedOn(Theme.foreground, banner.washColor, 4.6)
                text: banner.connectError
            }
        }

        AccentButton {
            visible: banner.mode === "unconfigured"
            text: qsTr("Set up VPN")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: banner.setupRequested()
        }

        AccentButton {
            visible: banner.mode === "applying"
            enabled: false
            text: qsTr("Applying VPN lock…")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
        }

        AccentButton {
            visible: banner.mode === "mismatch" || banner.mode === "pending"
            enabled: !banner.isApplying
            text: qsTr("Apply VPN lock")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (banner.vpn && typeof banner.vpn.applyLock === "function")
                    banner.vpn.applyLock()
            }
        }

        AccentButton {
            visible: banner.mode === "failed"
            enabled: !banner.isApplying
            text: qsTr("Retry lock")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (banner.vpn && typeof banner.vpn.applyLock === "function")
                    banner.vpn.applyLock()
            }
        }

        EchoButton {
            visible: banner.mode === "noTraffic"
            bordered: true
            tint: banner.accentColor
            text: qsTr("Check again")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (banner.vpn && typeof banner.vpn.detect === "function")
                    banner.vpn.detect()
            }
        }

        AccentButton {
            objectName: "connectVpn"
            visible: banner.mode === "off-connectable"
            enabled: !banner.isConnecting
            text: banner.isConnecting
                  ? qsTr("Connecting…")
                  : (banner.providerName.length > 0
                     ? qsTr("Connect %1").arg(banner.providerName)
                     : qsTr("Connect VPN"))
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (banner.vpn && typeof banner.vpn.connectVpn === "function")
                    banner.vpn.connectVpn()
            }
        }

        EchoButton {
            visible: banner.mode === "off-manual"
            bordered: true
            tint: banner.accentColor
            text: qsTr("Check again")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: {
                if (banner.vpn && typeof banner.vpn.detect === "function")
                    banner.vpn.detect()
            }
        }

        AccentButton {
            visible: banner.mode === "restart-engine" || banner.mode === "noTraffic"
            text: qsTr("Restart engine")
            fontPixelSize: Math.max(10, Theme.textSize - 2)
            onClicked: banner.restartEngineRequested()
        }
    }
}
