pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import EchoTorrent
import "Format.js" as Format
import "ColorUtil.js" as ColorUtil

Item {
    id: row
    Accessible.role: Accessible.ListItem
    Accessible.name: String(row.model.name || "") + ", " + String(row.model.state || "") + ", " + Math.round(Number(row.model.progress || 0) * 100) + "%"

    required property var model
    property bool selected: false
    property bool rightToLeft: false
    // The VPN is down, so what would be moving is waiting for it.
    property bool heldBack: false
    // Held back with the VPN on: it is the engine that has to be restarted.
    property bool cutOff: false
    property bool filmsEnabled: true
    // The page margin: the card takes half of it and its padding the rest.
    property int gutter: 24
    property real maxWidth: 820
    property string appFontFamily: "monospace"
    property color selectionColor: ColorUtil.selectedFill(Theme.background, Theme.foreground, Theme.accent, Theme.light, Theme.colors.selection)
    property color hoverColor: ColorUtil.hoverFill(Theme.background, Theme.foreground, Theme.light)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property int motion110: 110
    property int motion180: 180

    // Text has to read on whatever the card is filled with just now.
    property color defaultMutedColor: ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
    property color defaultErrorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, Theme.background, 4.6)
    property color defaultSuccessColor: ColorUtil.semanticOn(Theme.colors.green !== undefined ? Theme.colors.green : Theme.accent, Theme.foreground, Theme.background, 4.6)
    property color defaultWarningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, Theme.background, 4.6)
    property color defaultAccentTextColor: ColorUtil.semanticOn(Theme.accent, Theme.foreground, Theme.background, 4.6)

    readonly property bool onDefaultSurface: !row.selected && !hoverHandler.hovered
    readonly property color surfaceColor: row.selected ? row.selectionColor
                                          : (hoverHandler.hovered ? row.hoverColor : Theme.background)
    readonly property color mutedColor: row.onDefaultSurface ? row.defaultMutedColor : ColorUtil.mutedOn(Theme.foreground, row.surfaceColor, 4.6)
    readonly property color errorColor: row.onDefaultSurface ? row.defaultErrorColor : row.readable(Theme.colors.red)
    readonly property color successColor: row.onDefaultSurface ? row.defaultSuccessColor : row.readable(Theme.colors.green)
    readonly property color warningColor: row.onDefaultSurface ? row.defaultWarningColor : row.readable(Theme.colors.yellow)
    readonly property color accentTextColor: row.onDefaultSurface ? row.defaultAccentTextColor : row.readable(Theme.accent)

    function readable(token) {
        return ColorUtil.semanticOn(token !== undefined ? token : Theme.accent, Theme.foreground, row.surfaceColor, 4.6)
    }

    readonly property int rRow: Math.min(6, Theme.radius)
    readonly property int rChip: Math.min(4, Theme.radius)
    readonly property int rBar: Math.min(2, Theme.radius)
    readonly property int smallText: Math.max(10, Theme.textSize - 1)

    signal clicked(string hash)
    signal doubleClicked(string hash)
    signal inspectRequested(string hash)
    signal moveRequested(string hash, string name)
    signal removeRequested(string hash, string name)
    signal copyMagnetRequested(string magnet)

    // Waiting for the engine: nothing can be done with it but removing it.
    readonly property bool pending: row.model.pending
    // An errored torrent has stopped, so what it can do is start again.
    readonly property bool resumable: row.model.state === "paused" || row.model.state === "queued"
                                      || row.model.state === "error"
    // Filling before it may start. -1 ahead: not queued; 0 total: not known yet.
    readonly property int prepareAhead: row.model.prepareAhead
    readonly property real preparedBytes: row.model.preparedBytes
    readonly property real prepareTotal: row.model.prepareTotal
    readonly property real prepareRate: row.model.prepareRate
    readonly property real prepareEta: row.model.prepareEta

    // Disk work goes on without the VPN; only the network states wait for it.
    readonly property bool waitingForVpn: row.heldBack && (row.model.state === "downloading" || row.model.state === "seeding")
    readonly property bool actionsRevealed: hoverHandler.hovered || row.selected || (row.model.state === "error" && Engine.driveMounted)

    readonly property color barColor: {
        if (row.model.state === "error")
            return row.errorColor
        if (row.waitingForVpn)
            return row.mutedColor
        if (row.model.state === "seeding")
            return row.successColor
        if (row.model.state === "preparing" && row.prepareAhead >= 1)
            return row.mutedColor
        if (row.model.state === "downloading" || row.model.state === "preparing" || row.model.state === "checking")
            return Theme.accent
        return row.mutedColor
    }

    readonly property real barProgress: {
        if (row.model.state === "preparing" && row.prepareTotal > 0)
            return Format.clamp01(row.preparedBytes / row.prepareTotal)
        return Format.clamp01(row.model.progress)
    }

    readonly property string heldWord: row.cutOff ? qsTr("Waiting for the engine") : qsTr("Waiting for VPN")

    // The state in a word, in its colour; the figures follow in quiet text.
    readonly property string stateWord: {
        if (row.pending)
            return ""
        switch (row.model.state) {
        case "downloading": return row.waitingForVpn ? row.heldWord : qsTr("Downloading")
        case "seeding": return row.waitingForVpn ? row.heldWord : qsTr("Seeding")
        case "paused": return qsTr("Paused")
        case "queued": return qsTr("Queued")
        case "checking": return qsTr("Verifying")
        case "preparing": return row.prepareAhead >= 1 ? qsTr("Waiting to prepare (%1 ahead)").arg(row.prepareAhead)
                                                       : qsTr("Preparing drive space")
        }
        return ""
    }

    readonly property color stateColor: {
        if (row.waitingForVpn)
            return row.mutedColor
        switch (row.model.state) {
        case "downloading": return row.accentTextColor
        case "seeding": return row.successColor
        case "preparing": return row.prepareAhead >= 1 ? row.mutedColor : row.warningColor
        }
        return row.mutedColor
    }

    // Everything known about the transfer, or with short set, what matters
    // most when the line has no room for the sizes.
    function details(short) {
        if (row.pending)
            return Engine.state === Engine.Ready && Engine.driveMounted && !Vpn.locked
                   ? qsTr("Waiting for the VPN check") : qsTr("Waiting for the engine")
        if (row.model.state === "error")
            return row.model.errorText ? String(row.model.errorText) : qsTr("Error")

        const progress = Format.clamp01(row.model.progress)
        const size = Format.formatBytes(row.model.sizeBytes)
        const done = Format.formatBytes(row.model.doneBytes)
        let parts = []
        if (row.model.state === "downloading" && row.model.sizeBytes <= 0) {
            // A magnet: the peers haven't said yet what it holds.
            parts.push(qsTr("Getting the file list"))
        } else if (row.model.state === "downloading") {
            const eta = Format.formatEta(row.model.eta)
            parts.push((Math.floor(progress * 1000) / 10).toFixed(1) + "%")
            if (!short || eta.length === 0)
                parts.push(qsTr("%1 of %2").arg(done).arg(size))
            if (eta.length > 0 && !row.waitingForVpn)
                parts.push(qsTr("%1 left").arg(eta))
        } else if (row.model.state === "preparing") {
            if (row.prepareAhead >= 1 || row.prepareTotal <= 0)
                return ""
            const percent = Math.floor(row.barProgress * 100)
            const eta = row.prepareEta >= 0 ? Format.formatEta(row.prepareEta) : ""
            if (short && eta.length > 0)
                parts.push(percent + "%")
            else
                parts.push(qsTr("%1 of %2 (%3%)").arg(Format.formatBytes(row.preparedBytes))
                           .arg(Format.formatBytes(row.prepareTotal)).arg(percent))
            if (eta.length > 0)
                parts.push(qsTr("~%1 left").arg(eta))
        } else if (row.model.state === "checking") {
            parts.push(Math.floor(progress * 100) + "%")
        } else if (row.model.state === "paused") {
            parts.push(qsTr("%1 of %2 (%3%)").arg(done).arg(size).arg(Math.floor(progress * 100)))
        } else {
            parts.push(size)
        }
        return (row.stateWord.length > 0 ? " · " : "") + parts.join(" · ")
    }

    readonly property string fullDetails: row.details(false)
    // A narrow row keeps the download rate and lets the upload rate go.
    readonly property bool narrow: row.width - 2 * row.gutter < Theme.textSize * 34

    // Only what is moving: a column of zeroes says nothing.
    readonly property string rightStatText: {
        if (row.model.state === "preparing")
            return row.prepareAhead >= 1 || row.prepareRate <= 0 ? "" : Format.formatRate(row.prepareRate)
        let rates = []
        if (row.model.downRate > 0)
            rates.push("↓ " + Format.formatRate(row.model.downRate))
        if (row.model.upRate > 0 && !(row.narrow && rates.length > 0))
            rates.push("↑ " + Format.formatRate(row.model.upRate))
        return rates.join("  ")
    }

    // The widest the rates get, so the line doesn't shift as they change.
    readonly property string rateTemplate: row.model.state === "downloading" ? (row.narrow ? "↓ 0000 KB/s" : "↓ 0000 KB/s  ↑ 0000 KB/s")
                                           : (row.model.state === "preparing" ? "0000 KB/s" : "↑ 0000 KB/s")

    implicitHeight: contentCol.implicitHeight + 24
    height: implicitHeight
    width: ListView.view ? ListView.view.width : 480

    // Floating cardless band (no full-bleed horizontal dividers)
    Rectangle {
        id: cardBg
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.max(0, Math.min(parent.width, row.maxWidth) - row.gutter)
        radius: row.rRow
        color: row.selected ? row.selectionColor : (hoverHandler.hovered ? row.hoverColor : "transparent")

        Behavior on color {
            ColorAnimation { duration: row.motion110; easing.type: Easing.OutCubic }
        }

        // Crisp 2px leading selection accent bar
        Rectangle {
            width: 2
            anchors.top: parent.top
            anchors.bottom: parent.bottom
            anchors.topMargin: row.rRow > 0 ? 4 : 0
            anchors.bottomMargin: row.rRow > 0 ? 4 : 0
            anchors.left: row.rightToLeft ? undefined : parent.left
            anchors.right: row.rightToLeft ? parent.right : undefined
            color: Theme.accent
            visible: row.selected
            radius: Math.min(1, Theme.radius)
        }
    }

    HoverHandler { id: hoverHandler }

    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: function(mouse) {
            row.clicked(row.model.hash)
            if (mouse.button === Qt.RightButton)
                contextMenu.popup()
        }
        onDoubleClicked: function(mouse) {
            if (mouse.button === Qt.LeftButton)
                row.doubleClicked(row.model.hash)
        }
    }

    ColumnLayout {
        id: contentCol
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.verticalCenter: parent.verticalCenter
        width: Math.max(0, Math.min(parent.width, row.maxWidth) - 2 * row.gutter)
        spacing: 7

        // As tall as the name: the actions overlap the card's padding, so
        // showing them never changes a row's height.
        Item {
            Layout.fillWidth: true
            implicitHeight: nameLabel.implicitHeight

            Label {
                id: nameLabel
                anchors.left: parent.left
                anchors.right: actions.left
                anchors.rightMargin: actions.width > 0 ? 8 : 0
                anchors.verticalCenter: parent.verticalCenter
                text: row.model.name
                textFormat: Text.PlainText
                font.pixelSize: Theme.textSize + 1
                font.weight: Font.DemiBold
                color: Theme.foreground
                elide: Text.ElideRight
            }

            // Hover reveals the routine actions to the left of whatever stays
            // at rest, so that never moves under the pointer.
            Row {
                id: actions
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                spacing: 4

                EchoIconButton {
                    id: openFolderBtn
                    visible: !row.pending && opacity > 0
                    enabled: hoverHandler.hovered || row.selected
                    opacity: hoverHandler.hovered || row.selected ? 1.0 : 0.0
                    implicitWidth: 32
                    implicitHeight: 32
                    iconName: "folder"
                    iconSize: 16
                    tip: qsTr("Open Folder")
                    onClicked: Torrents.openFolder(row.model.hash)
                    Behavior on opacity {
                        NumberAnimation { duration: row.motion110; easing.type: Easing.OutCubic }
                    }
                }

                EchoIconButton {
                    id: removeBtn
                    objectName: "removeRow"
                    visible: opacity > 0
                    enabled: hoverHandler.hovered || row.selected
                    opacity: hoverHandler.hovered || row.selected ? 1.0 : 0.0
                    implicitWidth: 32
                    implicitHeight: 32
                    iconName: "trash"
                    iconSize: 15
                    iconColor: removeBtn.hovered ? row.errorColor : Theme.foreground
                    tip: qsTr("Remove transfer")
                    onClicked: row.removeRequested(row.model.hash, row.model.name)
                    Behavior on opacity {
                        NumberAnimation { duration: row.motion110; easing.type: Easing.OutCubic }
                    }
                }

                // Pause or Resume; quietly visible at rest for mouse-first discovery.
                ToolButton {
                    id: pauseResumeBtn
                    objectName: "pauseResume"
                    Accessible.name: row.resumable ? qsTr("Resume") : qsTr("Pause")
                    readonly property bool errored: row.model.state === "error"
                    visible: !row.pending && !(row.resumable && !Engine.driveMounted)
                    opacity: hoverHandler.hovered || row.selected || pauseResumeBtn.errored ? 1.0 : 0.42
                    implicitWidth: errored ? pauseResumeContent.implicitWidth + 18 : 32
                    implicitHeight: Math.max(32, Theme.textSize + 14)
                    padding: 0
                    topInset: 0
                    bottomInset: 0
                    leftInset: 0
                    rightInset: 0
                    Behavior on opacity {
                        NumberAnimation { duration: row.motion110; easing.type: Easing.OutCubic }
                    }
                    EchoToolTip {
                        visible: pauseResumeBtn.hovered && !pauseResumeBtn.errored
                        text: row.resumable ? qsTr("Resume") : qsTr("Pause")
                    }
                    onClicked: {
                        if (row.resumable)
                            Torrents.resume(row.model.hash)
                        else
                            Torrents.pause(row.model.hash)
                    }
                    background: Rectangle {
                        radius: row.rChip
                        color: pauseResumeBtn.hovered ? Qt.alpha(Theme.foreground, 0.09) : "transparent"
                        border.width: pauseResumeBtn.errored ? 1 : 0
                        border.color: Qt.alpha(row.errorColor, 0.55)

                        FocusRing { visible: pauseResumeBtn.visualFocus }
                    }
                    contentItem: Item {
                        Row {
                            id: pauseResumeContent
                            anchors.centerIn: parent
                            spacing: 5
                            EchoIcon {
                                anchors.verticalCenter: parent.verticalCenter
                                name: row.resumable ? "play" : "pause"
                                color: Theme.foreground
                                size: pauseResumeBtn.errored ? 12 : 16
                            }
                            Label {
                                anchors.verticalCenter: parent.verticalCenter
                                visible: pauseResumeBtn.errored
                                text: qsTr("Resume")
                                color: Theme.foreground
                                font.pixelSize: row.smallText
                                font.weight: Font.DemiBold
                            }
                        }
                    }
                }

                // Always there on a finished film that isn't filed yet.
                Button {
                    id: moveChip
                    Accessible.name: qsTr("Move to Movies")
                    objectName: "moveToMovies"
                    topInset: 0
                    bottomInset: 0
                    leftInset: 0
                    rightInset: 0
                    visible: Boolean(row.filmsEnabled && row.model.finished && row.model.video && !row.model.filed && Engine.driveMounted)
                    implicitHeight: Math.max(28, Theme.textSize + 14)
                    implicitWidth: moveChipRow.implicitWidth + 16
                    padding: 0
                    leftPadding: 0
                    rightPadding: 0
                    onClicked: row.moveRequested(row.model.hash, row.model.name)
                    background: Rectangle {
                        radius: row.rChip
                        color: Qt.alpha(Theme.accent, moveChip.down ? 0.28 : (moveChip.hovered ? 0.20 : 0.10))
                        border.color: Qt.alpha(Theme.accent, moveChip.hovered ? 0.8 : 0.5)
                        border.width: 1

                        FocusRing { visible: moveChip.visualFocus }
                    }
                    contentItem: Item {
                        Row {
                            id: moveChipRow
                            anchors.centerIn: parent
                            spacing: 5
                            Label {
                                text: qsTr("Move to Movies")
                                color: Theme.foreground
                                font.pixelSize: row.smallText
                                font.weight: Font.DemiBold
                            }
                            Label {
                                text: row.rightToLeft ? "←" : "→"
                                color: Theme.foreground
                                font.pixelSize: row.smallText
                            }
                        }
                    }
                }
            }
        }

        Rectangle {
            id: track
            Layout.fillWidth: true
            Layout.preferredHeight: 3
            radius: row.rBar
            color: Qt.alpha(Theme.foreground, 0.12)

            Rectangle {
                id: fill
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.left: row.rightToLeft ? undefined : parent.left
                anchors.right: row.rightToLeft ? parent.right : undefined
                // Whole pixels, and a glide only for a step big enough to see:
                // live transfers creep by less, and animating that redraws the
                // window many times a second for nothing.
                width: Math.round(Math.max(row.barProgress > 0 ? 4 : 0, parent.width * row.barProgress))
                radius: track.radius
                color: row.barColor

                Behavior on width {
                    id: glide
                    enabled: Math.abs(glide.targetValue - fill.width) > 3
                    NumberAnimation { duration: row.motion180; easing.type: Easing.OutCubic }
                }
            }
        }

        RowLayout {
            id: statusRow
            Layout.fillWidth: true
            spacing: 0

            Label {
                id: stateLabel
                visible: text.length > 0
                text: row.stateWord
                textFormat: Text.PlainText
                font.pixelSize: row.smallText
                font.weight: Font.DemiBold
                color: row.stateColor
                elide: Text.ElideRight
            }

            Label {
                id: statusLabel
                Layout.fillWidth: true
                // The text depends on the room, so it mustn't ask for any.
                Layout.preferredWidth: 0
                objectName: "status"
                // Sizes give way to the time left when both don't fit.
                text: fullMetrics.advanceWidth <= statusRow.width - (stateLabel.visible ? stateLabel.implicitWidth : 0)
                      - (rateLabel.visible ? rateLabel.Layout.preferredWidth + rateLabel.Layout.leftMargin : 0)
                      ? row.fullDetails : row.details(true)
                textFormat: Text.PlainText
                font.pixelSize: row.smallText
                color: row.model.state === "error" ? row.errorColor : row.mutedColor
                elide: Text.ElideRight

                TextMetrics {
                    id: fullMetrics
                    font: statusLabel.font
                    text: row.fullDetails
                }
            }

            Label {
                id: rateLabel
                visible: row.rightStatText.length > 0
                Layout.leftMargin: 10
                Layout.preferredWidth: Math.ceil(rateMetrics.advanceWidth)
                horizontalAlignment: Text.AlignRight
                text: row.rightStatText
                textFormat: Text.PlainText
                font.family: row.appFontFamily
                font.pixelSize: row.smallText
                color: row.mutedColor

                TextMetrics {
                    id: rateMetrics
                    font: rateLabel.font
                    text: row.rateTemplate
                }
            }
        }
    }

    Menu {
        id: contextMenu
        Binding on enter { when: Theme.reducedMotion; value: null }
        Binding on exit { when: Theme.reducedMotion; value: null }
        topPadding: 4
        bottomPadding: 4

        // A Menu takes its width from its background: without one it opens 0 wide.
        background: Rectangle {
            implicitWidth: 230
            color: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
            border.color: row.borderColor
            border.width: 1
            radius: Theme.radius
        }

        EchoMenuItem {
            visible: !row.pending && !(row.resumable && !Engine.driveMounted)
            text: row.resumable ? qsTr("Resume") : qsTr("Pause")
            onTriggered: {
                if (row.resumable)
                    Torrents.resume(row.model.hash)
                else
                    Torrents.pause(row.model.hash)
            }
        }

        EchoMenuItem {
            visible: Boolean(row.filmsEnabled && row.model.finished && row.model.video && !row.model.filed && Engine.driveMounted)
            text: qsTr("Move and Rename to Movies…")
            onTriggered: row.moveRequested(row.model.hash, row.model.name)
        }

        EchoMenuItem {
            visible: !row.pending
            text: qsTr("Inspect")
            onTriggered: row.inspectRequested(row.model.hash)
        }

        EchoMenuItem {
            visible: !row.pending
            text: qsTr("Verify Local Data")
            onTriggered: Torrents.verify(row.model.hash)
        }

        EchoMenuItem {
            visible: !row.pending
            text: qsTr("Copy Magnet Link")
            onTriggered: row.copyMagnetRequested(Torrents.magnet(row.model.hash))
        }

        EchoMenuItem {
            visible: !row.pending
            text: qsTr("Open Folder")
            onTriggered: Torrents.openFolder(row.model.hash)
        }

        MenuSeparator {
            topPadding: 4
            bottomPadding: 4
            contentItem: Rectangle {
                implicitHeight: 1
                color: row.borderColor
            }
        }

        EchoMenuItem {
            text: qsTr("Remove…")
            onTriggered: row.removeRequested(row.model.hash, row.model.name)
        }
    }
}
