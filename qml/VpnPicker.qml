pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import EchoTorrent
import "ColorUtil.js" as ColorUtil

ColumnLayout {
    id: picker

    property var vpn: null
    property string selectedInterface: ""
    property string selectedProvider: ""
    property bool compact: false
    property string appFontFamily: "monospace"

    signal picked(string iface, string provider)

    property bool showManual: false
    property string manualText: ""
    property string manualError: ""

    readonly property bool isApplying: picker.vpn ? picker.vpn.applying === true : false
    readonly property var detectedList: picker.vpn && picker.vpn.detected ? picker.vpn.detected : []
    readonly property int detectedCount: picker.detectedList.length
    readonly property var singleUsableItem: {
        if (picker.detectedCount !== 1)
            return null
        var item = picker.detectedList[0]
        if (!item || item.usable !== true)
            return null
        if (String(item.provider || "") === "Tailscale")
            return null
        return item
    }

    readonly property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    readonly property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    readonly property color mutedColor: ColorUtil.mutedOn(Theme.foreground, picker.surfaceColor, 4.6)
    readonly property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, picker.surfaceColor, 4.6)
    readonly property color successColor: ColorUtil.semanticOn(Theme.colors.green !== undefined ? Theme.colors.green : Theme.accent, Theme.foreground, picker.surfaceColor, 4.6)

    function genericLabel(item) {
        if (!item)
            return qsTr("VPN")
        const friendly = ColorUtil.vpnTunnelDisplayName(item)
        if (friendly.length > 0)
            return friendly
        const kind = String(item.kind || "")
        if (kind === "wireguard")
            return qsTr("WireGuard")
        if (kind === "ovpn")
            return qsTr("OpenVPN")
        if (kind === "tun")
            return qsTr("Tunnel")
        return qsTr("VPN")
    }

    function selectEntry(iface, provider) {
        picker.selectedInterface = iface
        picker.selectedProvider = provider
        if (picker.vpn && typeof picker.vpn.selectInterface === "function")
            picker.vpn.selectInterface(iface)
        picker.picked(iface, provider)
    }

    function autoSelectSingle() {
        if (picker.singleUsableItem && picker.selectedInterface.length === 0 && !picker.showManual) {
            const iface = String(picker.singleUsableItem.interface || "")
            const provider = String(picker.singleUsableItem.provider || "")
            if (iface.length > 0)
                picker.selectEntry(iface, provider)
        }
    }

    function validateManual() {
        const trimmed = picker.manualText.trim()
        if (trimmed.length === 0) {
            picker.manualError = ""
            return
        }
        if (picker.vpn && typeof picker.vpn.validateInterface === "function") {
            const reason = String(picker.vpn.validateInterface(trimmed))
            picker.manualError = reason
            if (reason.length === 0)
                picker.selectEntry(trimmed, "")
        } else {
            picker.manualError = ""
        }
    }

    Component.onCompleted: picker.autoSelectSingle()
    onSingleUsableItemChanged: picker.autoSelectSingle()

    spacing: picker.compact ? 8 : 10

    // State 1: exactly 1 usable VPN detected
    Rectangle {
        visible: picker.singleUsableItem !== null && !picker.showManual
        Layout.fillWidth: true
        implicitHeight: singleRow.implicitHeight + (picker.compact ? 12 : 14)
        radius: Math.min(8, Theme.radius + 2)
        color: ColorUtil.mix(picker.surfaceColor, Theme.accent, Theme.light ? 0.10 : 0.14)
        border.width: 1
        border.color: Qt.alpha(Theme.accent, 0.45)

        RowLayout {
            id: singleRow
            anchors.fill: parent
            anchors.leftMargin: picker.compact ? 12 : 14
            anchors.rightMargin: picker.compact ? 12 : 14
            anchors.topMargin: picker.compact ? 8 : 10
            anchors.bottomMargin: picker.compact ? 8 : 10
            spacing: 10

            ColumnLayout {
                Layout.fillWidth: true
                spacing: 2

                Label {
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.pixelSize: Theme.textSize
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                    text: {
                        const item = picker.singleUsableItem
                        if (!item)
                            return ""
                        const name = picker.genericLabel(item)
                        const iface = String(item.interface || "")
                        return qsTr("Found %1 (%2)").arg(name).arg(iface)
                    }
                }

                Label {
                    visible: picker.singleUsableItem && (String(picker.singleUsableItem.location || "").length > 0 || picker.singleUsableItem.approved !== undefined || picker.singleUsableItem.onDemand === true)
                    textFormat: Text.PlainText
                    color: picker.mutedColor
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    text: {
                        if (!picker.singleUsableItem)
                            return ""
                        const parts = []
                        const loc = String(picker.singleUsableItem.location || "")
                        if (loc.length > 0)
                            parts.push(loc)
                        if (picker.singleUsableItem.onDemand === true)
                            parts.push(qsTr("Connects on demand"))
                        if (picker.singleUsableItem.approved !== undefined)
                            parts.push(picker.singleUsableItem.approved === true
                                       ? qsTr("No password")
                                       : qsTr("Needs password once"))
                        return parts.join(" · ")
                    }
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }

            Rectangle {
                readonly property bool isOn: picker.singleUsableItem && picker.singleUsableItem.connected === true
                implicitWidth: statusPillLabel.implicitWidth + 14
                implicitHeight: Math.max(22, statusPillLabel.implicitHeight + 6)
                radius: Math.min(11, Theme.radius + 6)
                color: ColorUtil.mix(picker.surfaceColor, picker.mutedColor, 0.16)
                border.width: 1
                border.color: Qt.alpha(picker.mutedColor, 0.35)

                Label {
                    id: statusPillLabel
                    anchors.centerIn: parent
                    textFormat: Text.PlainText
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    font.weight: Font.DemiBold
                    color: picker.mutedColor
                    text: parent.isOn ? qsTr("Connected") : qsTr("Off")
                }
            }
        }
    }

    // State 2: multiple VPNs detected (or 1 unusable entry)
    ColumnLayout {
        visible: picker.detectedCount > 1 || (picker.detectedCount === 1 && picker.singleUsableItem === null)
        Layout.fillWidth: true
        spacing: picker.compact ? 6 : 8

        Repeater {
            model: picker.detectedList

            delegate: Rectangle {
                id: rowItem
                required property var modelData
                readonly property string iface: String(rowItem.modelData.interface || "")
                readonly property string provider: String(rowItem.modelData.provider || "")
                readonly property bool isUsable: rowItem.modelData.usable === true
                readonly property bool isConnected: rowItem.modelData.connected === true
                readonly property bool hasApproved: rowItem.modelData.approved !== undefined
                readonly property bool isApproved: rowItem.modelData.approved === true
                readonly property bool isOnDemand: rowItem.modelData.onDemand === true
                readonly property bool isInteractive: rowItem.isUsable && !picker.isApplying
                readonly property string unusableReason: String(rowItem.modelData.unusableReason || "")
                readonly property bool isSelected: picker.selectedInterface === rowItem.iface && rowItem.isUsable

                Layout.fillWidth: true
                implicitHeight: entryRow.implicitHeight + (picker.compact ? 10 : 14)
                radius: Math.min(8, Theme.radius + 2)
                color: rowItem.isSelected
                       ? ColorUtil.mix(picker.surfaceColor, Theme.accent, Theme.light ? 0.10 : 0.14)
                       : (mouseArea.containsMouse && rowItem.isInteractive
                          ? ColorUtil.hoverFill(picker.surfaceColor, Theme.foreground, Theme.light)
                          : picker.surfaceColor)
                border.width: 1
                border.color: rowItem.isSelected ? Qt.alpha(Theme.accent, 0.5) : picker.borderColor
                opacity: rowItem.isInteractive ? 1.0 : 0.65

                FocusRing {
                    visible: rowItem.activeFocus
                }

                activeFocusOnTab: rowItem.isInteractive
                Accessible.role: Accessible.RadioButton
                Accessible.name: rowItem.provider + (rowItem.iface.length > 0 ? " " + rowItem.iface : "") + (rowItem.unusableReason.length > 0 ? " — " + rowItem.unusableReason : "")
                Accessible.checkable: true
                Accessible.checked: rowItem.isSelected

                Keys.onReturnPressed: if (rowItem.isInteractive) picker.selectEntry(rowItem.iface, rowItem.provider)
                Keys.onEnterPressed: if (rowItem.isInteractive) picker.selectEntry(rowItem.iface, rowItem.provider)
                Keys.onSpacePressed: if (rowItem.isInteractive) picker.selectEntry(rowItem.iface, rowItem.provider)

                MouseArea {
                    id: mouseArea
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: rowItem.isInteractive
                    cursorShape: rowItem.isInteractive ? Qt.PointingHandCursor : Qt.ArrowCursor
                    onClicked: picker.selectEntry(rowItem.iface, rowItem.provider)
                }

                RowLayout {
                    id: entryRow
                    anchors.fill: parent
                    anchors.leftMargin: 12
                    anchors.rightMargin: 12
                    anchors.topMargin: picker.compact ? 7 : 9
                    anchors.bottomMargin: picker.compact ? 7 : 9
                    spacing: 10

                    // Radio dot
                    Rectangle {
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16
                        radius: 8
                        color: "transparent"
                        border.width: rowItem.isSelected ? 5 : 1.5
                        border.color: rowItem.isSelected
                                      ? Theme.accent
                                      : (rowItem.isUsable ? Qt.alpha(Theme.foreground, 0.35) : Qt.alpha(Theme.foreground, 0.2))
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 6

                            Label {
                                textFormat: Text.PlainText
                                color: Theme.foreground
                                font.pixelSize: Theme.textSize
                                font.weight: rowItem.isSelected ? Font.DemiBold : Font.Normal
                                text: picker.genericLabel(rowItem.modelData)
                            }

                            Rectangle {
                                implicitWidth: ifaceBadge.implicitWidth + 10
                                implicitHeight: ifaceBadge.implicitHeight + 4
                                radius: Math.min(4, Theme.radius)
                                color: Qt.alpha(Theme.foreground, Theme.light ? 0.06 : 0.10)

                                Label {
                                    id: ifaceBadge
                                    anchors.centerIn: parent
                                    textFormat: Text.PlainText
                                    font.family: picker.appFontFamily
                                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                                    color: picker.mutedColor
                                    text: rowItem.iface
                                }
                            }
                        }

                        Label {
                            visible: rowItem.isUsable && (rowItem.hasApproved || rowItem.isOnDemand)
                            textFormat: Text.PlainText
                            color: picker.mutedColor
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            Layout.fillWidth: true
                            text: {
                                const parts = []
                                if (rowItem.isOnDemand)
                                    parts.push(qsTr("Connects on demand"))
                                if (rowItem.hasApproved)
                                    parts.push(rowItem.isApproved ? qsTr("No password") : qsTr("Needs password once"))
                                return parts.join(" · ")
                            }
                        }

                        Label {
                            visible: rowItem.isUsable && String(rowItem.modelData && rowItem.modelData.provider ? rowItem.modelData.provider : "") === "Tailscale"
                            textFormat: Text.PlainText
                            color: picker.mutedColor
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            text: qsTr("Exit node — choose manually if you want Echo to use it")
                        }

                        Label {
                            visible: !rowItem.isUsable && rowItem.unusableReason.length > 0
                            textFormat: Text.PlainText
                            color: picker.mutedColor
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            wrapMode: Text.Wrap
                            Layout.fillWidth: true
                            text: rowItem.unusableReason
                        }
                    }

                    Label {
                        visible: rowItem.isUsable
                        textFormat: Text.PlainText
                        font.pixelSize: Math.max(10, Theme.textSize - 2)
                        font.weight: Font.DemiBold
                        color: picker.mutedColor
                        text: rowItem.isConnected ? qsTr("Connected") : qsTr("Off")
                    }
                }
            }
        }
    }

    // State 3: 0 VPNs detected
    Rectangle {
        visible: picker.detectedCount === 0
        Layout.fillWidth: true
        implicitHeight: emptyCol.implicitHeight + 24
        radius: Math.min(8, Theme.radius + 2)
        color: picker.surfaceColor
        border.width: 1
        border.color: picker.borderColor

        ColumnLayout {
            id: emptyCol
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: Theme.foreground
                font.pixelSize: Theme.textSize
                text: qsTr("No VPN found. Connect NordVPN or another WireGuard/OpenVPN tunnel, then check again.")
            }

            RowLayout {
                spacing: 8

                EchoButton {
                    bordered: true
                    text: picker.vpn && picker.vpn.scanning ? qsTr("Checking…") : qsTr("Check again")
                    enabled: !(picker.vpn && picker.vpn.scanning)
                    fontPixelSize: Math.max(10, Theme.textSize - 1)
                    onClicked: {
                        if (picker.vpn && typeof picker.vpn.detect === "function")
                            picker.vpn.detect()
                    }
                }

                EchoButton {
                    visible: !picker.showManual
                    text: qsTr("Enter interface…")
                    tint: picker.mutedColor
                    fontPixelSize: Math.max(10, Theme.textSize - 1)
                    onClicked: {
                        picker.showManual = true
                        manualField.forceActiveFocus()
                    }
                }
            }
        }
    }

    // Subtle link to reveal manual entry when >= 1 VPN is detected
    RowLayout {
        visible: picker.detectedCount > 0 && !picker.showManual
        Layout.fillWidth: true

        EchoButton {
            text: picker.singleUsableItem !== null ? qsTr("Choose another…") : qsTr("Enter interface…")
            enabled: !picker.isApplying
            tint: picker.mutedColor
            leftPadding: 4
            rightPadding: 4
            fontPixelSize: Math.max(10, Theme.textSize - 1)
            onClicked: {
                picker.showManual = true
                manualField.forceActiveFocus()
            }
        }

        Item { Layout.fillWidth: true }
    }

    // Manual interface entry expander
    ColumnLayout {
        visible: picker.showManual
        Layout.fillWidth: true
        spacing: 6

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            EchoTextField {
                id: manualField
                Layout.fillWidth: true
                enabled: !picker.isApplying
                hint: qsTr("e.g. nordlynx, wg0, tun0")
                font.family: picker.appFontFamily
                text: picker.manualText
                onTextChanged: {
                    picker.manualText = text
                    picker.validateManual()
                }
            }

            EchoButton {
                visible: picker.detectedCount > 0
                text: qsTr("Cancel")
                tint: picker.mutedColor
                fontPixelSize: Math.max(10, Theme.textSize - 1)
                onClicked: {
                    picker.showManual = false
                    picker.manualText = ""
                    picker.manualError = ""
                    picker.autoSelectSingle()
                }
            }
        }

        Label {
            visible: picker.manualError.length > 0
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.pixelSize: Math.max(10, Theme.textSize - 2)
            color: picker.errorColor
            text: picker.manualError
        }
    }
}
