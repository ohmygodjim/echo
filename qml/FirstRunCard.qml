pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Shapes
import EchoTorrent
import "ColorUtil.js" as ColorUtil

Rectangle {
    id: card

    property var vpn: null
    property var setup: null
    // Replacing an older lock: folders and films stay as they are, so only the VPN
    // is asked for.
    readonly property bool updating: Boolean(card.setup && card.setup.lockUpdate === true)
    property bool updateStarted: false
    property string updateText: ""
    signal later()
    property string appFontFamily: "monospace"

    property string pickedInterface: ""
    property string pickedProvider: ""
    // What is saved, which the backend reads after the card is made, until the
    // switch is used.
    property bool filmsEnabled: card.setup ? card.setup.filmsEnabled === true : false
    property bool autoRenameFilms: false

    readonly property bool isApplying: card.setup ? card.setup.applying === true : false
    readonly property string applyMessage: card.setup && card.setup.applyMessage ? String(card.setup.applyMessage) : ""
    readonly property string lastError: card.setup && card.setup.lastError ? String(card.setup.lastError) : ""
    readonly property string downloadDir: card.setup && card.setup.downloadDir ? String(card.setup.downloadDir) : ""
    readonly property string filmsDir: card.setup && card.setup.filmsDir ? String(card.setup.filmsDir) : ""

    readonly property bool hasValidVpn: {
        if (card.pickedInterface.length === 0)
            return false
        if (card.vpn && typeof card.vpn.validateInterface === "function")
            return String(card.vpn.validateInterface(card.pickedInterface)).length === 0
        return true
    }

    readonly property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    readonly property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    readonly property color mutedColor: ColorUtil.mutedOn(Theme.foreground, card.surfaceColor, 4.6)
    readonly property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, card.surfaceColor, 4.6)

    Component.onCompleted: {
        if (card.visible)
            card.forceActiveFocus()
    }

    onVisibleChanged: {
        if (card.visible)
            card.forceActiveFocus()
    }

    Connections {
        target: card.setup
        ignoreUnknownSignals: true

        function onSetupFinished(ok) {
            if (ok && !card.updateStarted)
                Movies.autoRename = card.filmsEnabled && card.autoRenameFilms
        }

        function onDownloadDirChosen(path) {
            if (card.setup && typeof card.setup.setDownloadDir === "function")
                card.setup.setDownloadDir(path)
        }

        function onFilmsDirChosen(path) {
            if (card.setup && typeof card.setup.setFilmsDir === "function")
                card.setup.setFilmsDir(path)
        }
    }

    implicitWidth: Math.min(520, parent ? parent.width : 520)
    implicitHeight: (card.isApplying ? applyingCol.implicitHeight : formCol.implicitHeight) + 28
    width: Math.min(520, parent ? parent.width : 520)
    radius: Math.min(12, Theme.radius + 6)
    color: card.surfaceColor
    border.width: 1
    border.color: card.borderColor

    // Reusable 40px Dish Return mark matching share/echo-torrent.svg
    component DishReturnMark: Shape {
        width: 40
        height: 40
        preferredRendererType: Shape.CurveRenderer

        ShapePath {
            fillColor: "transparent"
            strokeColor: Theme.foreground
            strokeWidth: 2
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            startX: 20; startY: 4.2
            PathLine { x: 20; y: 20.3 }
        }
        ShapePath {
            fillColor: "transparent"
            strokeColor: Theme.foreground
            strokeWidth: 2
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            startX: 13.7; startY: 14.5
            PathLine { x: 20; y: 20.8 }
            PathLine { x: 26.3; y: 14.5 }
        }
        ShapePath {
            fillColor: "transparent"
            strokeColor: Qt.alpha(Theme.foreground, 0.65)
            strokeWidth: 2
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            startX: 5.8; startY: 23.0
            PathArc { x: 34.2; y: 23.0; radiusX: 19.2; radiusY: 19.2; direction: PathArc.Counterclockwise }
        }
        ShapePath {
            fillColor: "transparent"
            strokeColor: Qt.alpha(Theme.foreground, 0.42)
            strokeWidth: 2
            capStyle: ShapePath.RoundCap
            joinStyle: ShapePath.RoundJoin
            startX: 12.5; startY: 32.7
            PathArc { x: 27.5; y: 32.7; radiusX: 12.5; radiusY: 12.5; direction: PathArc.Counterclockwise }
        }
    }

    // Transient applying state
    ColumnLayout {
        id: applyingCol
        visible: card.isApplying
        anchors.centerIn: parent
        width: Math.max(0, parent.width - 56)
        spacing: 16

        DishReturnMark {
            Layout.alignment: Qt.AlignHCenter
        }

        Label {
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.foreground
            font.pixelSize: Theme.textSize + 1
            font.weight: Font.DemiBold
            text: card.applyMessage.length > 0
                  ? card.applyMessage
                  : qsTr("Locking Echo to %1 and starting engine…").arg(card.pickedProvider.length > 0 ? card.pickedProvider : card.pickedInterface)
        }

        // Subtle indeterminate progress strip
        Item {
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredWidth: 180
            Layout.preferredHeight: 3
            clip: true

            Rectangle {
                anchors.fill: parent
                radius: 2
                color: Qt.alpha(Theme.foreground, 0.12)
            }

            Rectangle {
                id: runner
                width: Theme.reducedMotion ? parent.width * 0.45 : 64
                height: parent.height
                radius: 2
                color: Theme.accent
                x: Theme.reducedMotion ? (parent.width - width) * 0.5 : -width

                SequentialAnimation on x {
                    running: card.isApplying && !Theme.reducedMotion
                    loops: Animation.Infinite
                    NumberAnimation { from: -64; to: 180; duration: 1200; easing.type: Easing.InOutCubic }
                    NumberAnimation { from: 180; to: -64; duration: 1200; easing.type: Easing.InOutCubic }
                }
            }
        }
    }

    // Main first-run setup form
    ColumnLayout {
        id: formCol
        visible: !card.isApplying
        anchors.fill: parent
        anchors.margins: 14
        spacing: 10

        // Header
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 4

            DishReturnMark {
                Layout.alignment: Qt.AlignLeft
                scale: 0.7
                transformOrigin: Item.TopLeft
                Layout.preferredWidth: 28
                Layout.preferredHeight: 28
            }

            Label {
                Layout.fillWidth: true
                textFormat: Text.PlainText
                color: Theme.foreground
                font.pixelSize: Theme.textSize + 8
                font.weight: Font.Bold
                text: qsTr("Set up Echo")
            }

            Label {
                visible: !card.updating
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: card.mutedColor
                font.pixelSize: Theme.textSize
                text: qsTr("Pick your VPN and where downloads go. Change these in Settings anytime.")
            }

            Label {
                objectName: "lockUpdateNote"
                visible: card.updating
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: card.mutedColor
                font.pixelSize: Theme.textSize
                text: card.updateText
            }
        }

        // Group 1 — VPN
        ColumnLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                textFormat: Text.PlainText
                color: Theme.foreground
                font.pixelSize: Theme.textSize
                font.weight: Font.DemiBold
                text: qsTr("VPN")
            }

            VpnPicker {
                Layout.fillWidth: true
                vpn: card.vpn
                appFontFamily: card.appFontFamily
                selectedInterface: card.pickedInterface
                selectedProvider: card.pickedProvider
                onPicked: function(iface, provider) {
                    card.pickedInterface = iface
                    card.pickedProvider = provider
                    if (card.vpn && typeof card.vpn.selectInterface === "function")
                        card.vpn.selectInterface(iface)
                }
            }

            RowLayout {
                visible: card.pickedInterface.length > 0
                         && card.vpn
                         && card.vpn.connected !== true
                         && card.vpn.canConnect === true
                Layout.fillWidth: true
                spacing: 8

                Label {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    color: card.mutedColor
                    text: card.vpn && card.vpn.connectError ? String(card.vpn.connectError) : qsTr("This VPN is currently off.")
                }

                EchoButton {
                    bordered: true
                    enabled: !(card.vpn && card.vpn.connecting === true)
                    text: card.vpn && card.vpn.connecting === true
                          ? qsTr("Connecting…")
                          : qsTr("Connect")
                    fontPixelSize: Math.max(10, Theme.textSize - 2)
                    onClicked: {
                        if (card.vpn && typeof card.vpn.connectVpn === "function")
                            card.vpn.connectVpn()
                    }
                }
            }
        }

        // Group 2 — Download folder
        ColumnLayout {
            objectName: "setupFolders"
            visible: !card.updating
            Layout.fillWidth: true
            spacing: 8

            Label {
                textFormat: Text.PlainText
                color: Theme.foreground
                font.pixelSize: Theme.textSize
                font.weight: Font.DemiBold
                text: qsTr("Download folder")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: Math.max(34, dlPathLabel.implicitHeight + 12)
                    radius: Math.min(6, Theme.radius)
                    color: Qt.alpha(Theme.foreground, Theme.light ? 0.04 : 0.06)
                    border.width: 1
                    border.color: card.borderColor

                    Label {
                        id: dlPathLabel
                        anchors.fill: parent
                        anchors.leftMargin: 10
                        anchors.rightMargin: 10
                        verticalAlignment: Text.AlignVCenter
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        font.family: card.appFontFamily
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        color: Theme.foreground
                        text: card.downloadDir
                    }
                }

                EchoButton {
                    bordered: true
                    text: qsTr("Choose folder…")
                    fontPixelSize: Math.max(10, Theme.textSize - 1)
                    onClicked: {
                        if (card.setup && typeof card.setup.browseDownloadDir === "function")
                            card.setup.browseDownloadDir()
                    }
                }
            }
        }

        // Group 3 — Films (optional)
        ColumnLayout {
            objectName: "setupFilms"
            visible: !card.updating
            Layout.fillWidth: true
            spacing: 8

            EchoSwitch {
                checked: card.filmsEnabled
                text: qsTr("Organise finished films")
                onToggled: {
                    card.filmsEnabled = checked
                    if (card.setup && typeof card.setup.setFilmsEnabled === "function")
                        card.setup.setFilmsEnabled(checked)
                }
            }

            ColumnLayout {
                visible: card.filmsEnabled
                Layout.fillWidth: true
                Layout.leftMargin: 44
                spacing: 8

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        visible: card.filmsDir.length > 0
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        elide: Text.ElideMiddle
                        font.family: card.appFontFamily
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        color: card.mutedColor
                        text: card.filmsDir
                    }

                    EchoButton {
                        bordered: true
                        text: qsTr("Choose films folder…")
                        fontPixelSize: Math.max(10, Theme.textSize - 1)
                        onClicked: {
                            if (card.setup && typeof card.setup.browseFilmsDir === "function")
                                card.setup.browseFilmsDir()
                        }
                    }

                    Item { visible: card.filmsDir.length === 0; Layout.fillWidth: true }
                }

                Label {
                    textFormat: Text.PlainText
                    font.family: card.appFontFamily
                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                    color: card.mutedColor
                    text: qsTr("Title (2026) (2160p) (DV)")
                }

                EchoSwitch {
                    checked: card.autoRenameFilms
                    text: qsTr("Auto-rename finished films")
                    onToggled: card.autoRenameFilms = checked
                }
            }
        }

        // Error line
        Label {
            objectName: "setupError"
            visible: card.lastError.length > 0
            Layout.fillWidth: true
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font.pixelSize: Math.max(10, Theme.textSize - 1)
            color: card.errorColor
            text: card.lastError
        }

        // Footer CTA
        RowLayout {
            Layout.fillWidth: true

            Item { Layout.fillWidth: true }

            EchoButton {
                objectName: "lockUpdateLater"
                visible: card.updating
                bordered: true
                text: qsTr("Not now")
                onClicked: card.later()
            }

            AccentButton {
                text: qsTr("Lock VPN & Start Engine")
                enabled: card.hasValidVpn && !card.isApplying
                onClicked: {
                    if (card.setup && typeof card.setup.runSetup === "function") {
                        card.updateStarted = card.updating
                        card.setup.runSetup(
                            card.pickedInterface,
                            card.pickedProvider,
                            card.downloadDir,
                            card.filmsEnabled,
                            card.filmsDir
                        )
                    }
                }
            }
        }
    }
}
