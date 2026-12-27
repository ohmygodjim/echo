pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import EchoTorrent
import "Format.js" as Format
import "ColorUtil.js" as ColorUtil
import "RenameReason.js" as RenameReason

Rectangle {
    id: drawer

    property string selectedHash: ""
    property bool selectedFinished: false
    property bool selectedPending: false
    property bool filmsEnabled: true
    property string offered: ""
    property bool rightToLeft: false
    property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    property color mutedColor: ColorUtil.mutedOn(Theme.foreground, drawer.surfaceColor, 4.6)
    property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, drawer.surfaceColor, 4.6)
    property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, drawer.surfaceColor, 4.6)

    property int activeTab: 0
    property var movieSuggestion: ({})
    readonly property var infoData: Details.info

    signal closeRequested()

    // Asked again whenever the renames change.
    readonly property var renameInfo: Movies.note && drawer.selectedHash.length > 0
                                      ? Movies.renameInfo(drawer.selectedHash) : ({})

    color: drawer.surfaceColor

    function refreshMoviePreview(nameOverride) {
        if (drawer.selectedHash.length === 0 || !drawer.selectedFinished) {
            drawer.movieSuggestion = {}
            return
        }
        drawer.movieSuggestion = Movies.suggest(drawer.selectedHash, nameOverride)
    }

    function offerName() {
        if (drawer.selectedHash.length > 0 && drawer.selectedFinished) {
            const s = Movies.suggest(drawer.selectedHash, "")
            drawer.movieSuggestion = s
            drawer.offered = s.folderName !== undefined ? String(s.folderName) : ""
        } else {
            drawer.movieSuggestion = {}
            drawer.offered = ""
        }
        inlineFolderField.text = drawer.offered
        inlineFolderField.cursorPosition = 0
    }

    onSelectedHashChanged: drawer.offerName()
    onSelectedFinishedChanged: drawer.offerName()

    Connections {
        target: Movies
        function onSuggestionChanged(hash: string) {
            if (hash !== drawer.selectedHash)
                return
            if (inlineFolderField.text !== drawer.offered)
                drawer.refreshMoviePreview(inlineFolderField.text)
            else
                drawer.offerName()
        }
    }

    // Leading divider
    Rectangle {
        width: 1
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: drawer.rightToLeft ? undefined : parent.left
        anchors.right: drawer.rightToLeft ? parent.right : undefined
        color: drawer.borderColor
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0
        LayoutMirroring.enabled: drawer.rightToLeft
        LayoutMirroring.childrenInherit: true

        // Header
        RowLayout {
            Layout.fillWidth: true
            Layout.margins: 10
            spacing: 6

            Label {
                Layout.fillWidth: true
                text: drawer.selectedHash.length > 0 && !drawer.selectedPending && Details.info.name !== undefined
                      ? String(Details.info.name)
                      : qsTr("Inspector")
                textFormat: Text.PlainText
                font.weight: Font.DemiBold
                font.pixelSize: Theme.textSize
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                maximumLineCount: 2
                elide: Text.ElideRight
            }

            EchoIconButton {
                implicitWidth: Math.max(28, Theme.textSize + 14)
                implicitHeight: Math.max(28, Theme.textSize + 14)
                iconName: "close"
                iconSize: 12
                iconColor: drawer.mutedColor
                tip: qsTr("Close Inspector")
                onClicked: drawer.closeRequested()
            }
        }

        // Tab strip
        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            spacing: 4

            Repeater {
                model: [qsTr("Info"), qsTr("Files"), qsTr("Peers"), qsTr("Options")]
                delegate: AbstractButton {
                    id: tabItem
                    Accessible.role: Accessible.PageTab
                    Accessible.name: tabItem.modelData
                    Accessible.checkable: true
                    Accessible.checked: drawer.activeTab === tabItem.index
                    required property int index
                    required property string modelData
                    Layout.fillWidth: true
                    implicitHeight: Math.max(30, tabLabel.implicitHeight + 12)
                    hoverEnabled: true
                    onClicked: drawer.activeTab = tabItem.index
                    HoverHandler { cursorShape: Qt.PointingHandCursor }

                    background: Item {
                        FocusRing { visible: tabItem.visualFocus }
                        Rectangle {
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            height: 2
                            color: Theme.accent
                            visible: drawer.activeTab === tabItem.index
                        }
                    }

                    contentItem: Label {
                        id: tabLabel
                        text: tabItem.modelData
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        font.weight: drawer.activeTab === tabItem.index ? Font.DemiBold : Font.Normal
                        color: drawer.activeTab === tabItem.index || tabItem.hovered ? Theme.foreground : drawer.mutedColor
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                    }
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: drawer.borderColor
        }

        // Empty state
        Label {
            visible: drawer.selectedHash.length === 0 || drawer.selectedPending
            Layout.fillWidth: true
            Layout.fillHeight: true
            text: drawer.selectedPending ? qsTr("Waiting for the engine") : qsTr("Select a transfer to inspect")
            color: drawer.mutedColor
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
            padding: 16
        }

        // Tab contents
        StackLayout {
            visible: drawer.selectedHash.length > 0 && !drawer.selectedPending
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: drawer.activeTab

            // Tab 0: Info
            Flickable {
                contentWidth: width
                contentHeight: infoCol.implicitHeight + 24
                clip: true

                ColumnLayout {
                    id: infoCol
                    width: parent.width - 24
                    x: 12
                    y: 12
                    spacing: 10

                    // What Echo renamed this from, or offers to rename it to.
                    ColumnLayout {
                        id: renameCard
                        readonly property string phase: drawer.renameInfo.state !== undefined ? drawer.renameInfo.state : ""
                        visible: drawer.filmsEnabled && (renameCard.phase === "renamed" || renameCard.phase === "offer")
                        Layout.fillWidth: true
                        spacing: 6

                        Label {
                            objectName: "renamedFrom"
                            Layout.fillWidth: true
                            text: renameCard.phase === "offer" ? qsTr("Rename to…")
                                  : renameCard.phase !== "renamed" ? ""
                                  : drawer.renameInfo.manual ? qsTr("Renamed from “%1”").arg(drawer.renameInfo.from)
                                  : qsTr("Renamed automatically from “%1”").arg(drawer.renameInfo.from)
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            font.pixelSize: Math.max(10, Theme.textSize - 1)
                        }
                        EchoButton {
                            objectName: "drawerUndo"
                            visible: renameCard.phase === "renamed"
                            bordered: true
                            fontPixelSize: Math.max(10, Theme.textSize - 1)
                            text: qsTr("Undo")
                            onClicked: Movies.undoRename(drawer.selectedHash)
                        }
                        EchoTextArea {
                            id: renameField
                            objectName: "renameField"
                            visible: renameCard.phase === "offer"
                            Layout.fillWidth: true
                            // Only a new offer replaces what was typed.
                            readonly property string offered: renameCard.phase === "offer" ? drawer.renameInfo.to : ""
                            onOfferedChanged: {
                                renameField.text = renameField.offered
                                renameField.cursorPosition = 0
                            }
                            onAccepted: if (renameButton.enabled) renameButton.clicked()
                        }
                        Label {
                            Layout.fillWidth: true
                            visible: renameCard.phase === "offer" && text.length > 0
                            text: renameCard.phase === "offer" ? RenameReason.text(drawer.renameInfo.reason) : ""
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            color: drawer.mutedColor
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                        }
                        EchoButton {
                            id: renameButton
                            objectName: "drawerRename"
                            bordered: true
                            visible: renameCard.phase === "offer"
                            Layout.fillWidth: true
                            text: qsTr("Rename")
                            fontPixelSize: Math.max(10, Theme.textSize - 1)
                            enabled: renameField.text.trim().length > 0
                            onClicked: Movies.rename(drawer.selectedHash, renameField.text)
                        }
                    }

                    // Inline Move to Movies card for finished torrents
                    Rectangle {
                        visible: drawer.filmsEnabled && drawer.selectedFinished && Engine.driveMounted
                        Layout.fillWidth: true
                        implicitHeight: moveCardCol.implicitHeight + 16
                        color: Qt.alpha(Theme.accent, 0.08)
                        border.color: Qt.alpha(Theme.accent, 0.3)
                        border.width: 1
                        radius: Math.min(6, Theme.radius)

                        ColumnLayout {
                            id: moveCardCol
                            anchors.fill: parent
                            anchors.margins: 8
                            spacing: 6

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Move to Movies")
                                font.weight: Font.DemiBold
                                font.pixelSize: Math.max(10, Theme.textSize - 1)
                            }

                            EchoTextArea {
                                id: inlineFolderField
                                objectName: "inlineFolderField"
                                Layout.fillWidth: true
                                // Only what is typed, not what is offered.
                                onTextChanged: if (activeFocus) drawer.refreshMoviePreview(inlineFolderField.text)
                                onAccepted: if (moveButton.enabled) moveButton.clicked()
                            }

                            Label {
                                Layout.fillWidth: true
                                text: drawer.movieSuggestion.targetPath !== undefined ? String(drawer.movieSuggestion.targetPath) : ""
                                wrapMode: Text.Wrap
                                font.pixelSize: Math.max(10, Theme.textSize - 2)
                                color: drawer.mutedColor
                                textFormat: Text.PlainText
                            }

                            Label {
                                Layout.fillWidth: true
                                visible: drawer.movieSuggestion.note !== undefined && String(drawer.movieSuggestion.note).length > 0
                                text: drawer.movieSuggestion.note !== undefined ? String(drawer.movieSuggestion.note) : ""
                                color: drawer.movieSuggestion.exists ? drawer.errorColor : drawer.warningColor
                                wrapMode: Text.Wrap
                                font.pixelSize: Math.max(10, Theme.textSize - 2)
                                textFormat: Text.PlainText
                            }

                            AccentButton {
                                id: moveButton
                                Layout.fillWidth: true
                                text: qsTr("Move & Keep Seeding")
                                fontPixelSize: Math.max(10, Theme.textSize - 1)
                                enabled: inlineFolderField.text.trim().length > 0
                                         && !drawer.movieSuggestion.exists
                                         && Movies.movingHash.length === 0
                                onClicked: Movies.move(drawer.selectedHash, inlineFolderField.text.trim())
                            }
                        }
                    }

                    Repeater {
                        model: [
                            { label: qsTr("Size"), value: Format.formatBytes(drawer.infoData.sizeBytes) },
                            { label: qsTr("Uploaded"), value: Format.formatBytes(drawer.infoData.uploadedBytes) },
                            { label: qsTr("Ratio"), value: drawer.infoData.ratio !== undefined ? Number(drawer.infoData.ratio).toFixed(2) : "—" },
                            { label: qsTr("Folder"), value: drawer.infoData.folder !== undefined ? String(drawer.infoData.folder) : "—" },
                            { label: qsTr("Added"), value: Format.formatDate(drawer.infoData.addedAt) },
                            { label: qsTr("Pieces"), value: drawer.infoData.pieceCount !== undefined ? (String(drawer.infoData.pieceCount) + " × " + Format.formatBytes(drawer.infoData.pieceSize)) : "—" },
                            { label: qsTr("Visibility"), value: drawer.infoData.isPrivate ? qsTr("Private") : qsTr("Public") },
                            { label: qsTr("Hash"), value: drawer.infoData.hash !== undefined ? String(drawer.infoData.hash) : "—" },
                            { label: qsTr("Creator"), value: drawer.infoData.creator !== undefined ? String(drawer.infoData.creator) : "—" },
                            { label: qsTr("Comment"), value: drawer.infoData.comment !== undefined ? String(drawer.infoData.comment) : "—" }
                        ]
                        delegate: ColumnLayout {
                            id: infoRow
                            required property var modelData
                            Layout.fillWidth: true
                            spacing: 2

                            Label {
                                text: infoRow.modelData.label
                                font.pixelSize: Math.max(9, Theme.textSize - 2)
                                color: drawer.mutedColor
                            }
                            Label {
                                Layout.fillWidth: true
                                text: infoRow.modelData.value
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                font.pixelSize: Math.max(10, Theme.textSize - 1)
                            }
                        }
                    }
                }
            }

            // Tab 1: Files
            ListView {
                clip: true
                model: Details.files
                delegate: Item {
                    id: fileRow
                    required property var model
                    width: ListView.view.width
                    implicitHeight: Math.max(44, fileCol.implicitHeight + 12)

                    RowLayout {
                        id: fileCol
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: 8
                        anchors.rightMargin: 8
                        spacing: 6

                        EchoCheckBox {
                            checked: fileRow.model.wanted
                            onToggled: Details.setFileWanted(fileRow.model.fileIndex, checked)
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            Label {
                                Layout.fillWidth: true
                                text: fileRow.model.name
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                font.pixelSize: Math.max(10, Theme.textSize - 1)
                            }
                            Label {
                                text: Format.formatBytes(fileRow.model.size) + " · " + Math.round(Format.clamp01(fileRow.model.progress) * 100) + "%"
                                color: drawer.mutedColor
                                font.pixelSize: Math.max(9, Theme.textSize - 2)
                            }
                        }

                        EchoButton {
                            bordered: true
                            implicitHeight: Math.max(28, Theme.textSize + 14)
                            leftPadding: 8
                            rightPadding: 8
                            fontPixelSize: Math.max(10, Theme.textSize - 2)
                            text: fileRow.model.priority > 0 ? qsTr("High") : (fileRow.model.priority < 0 ? qsTr("Low") : qsTr("Normal"))
                            onClicked: {
                                var next = fileRow.model.priority === 0 ? 1 : (fileRow.model.priority > 0 ? -1 : 0)
                                Details.setFilePriority(fileRow.model.fileIndex, next)
                            }
                        }
                    }

                    Rectangle {
                        height: 1
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        color: Qt.alpha(Theme.foreground, 0.08)
                    }
                }
            }

            // Tab 2: Peers
            ColumnLayout {
                spacing: 0

                Label {
                    Layout.fillWidth: true
                    Layout.margins: 10
                    text: qsTr("%Ln peers", "", peerList.count)
                    color: drawer.mutedColor
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                }

                ListView {
                    id: peerList
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    clip: true
                    model: Details.peers
                    delegate: Item {
                        id: peerRow
                        required property var model
                        width: ListView.view.width
                        implicitHeight: Math.max(44, peerCol.implicitHeight + 12)

                        ColumnLayout {
                            id: peerCol
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.leftMargin: 10
                            anchors.rightMargin: 10
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                Label {
                                    Layout.fillWidth: true
                                    text: peerRow.model.address
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                                }
                                Label {
                                    text: Math.round(Format.clamp01(peerRow.model.progress) * 100) + "%"
                                    color: drawer.mutedColor
                                    font.pixelSize: Math.max(9, Theme.textSize - 2)
                                }
                            }
                            RowLayout {
                                Layout.fillWidth: true
                                Label {
                                    Layout.fillWidth: true
                                    text: peerRow.model.client
                                    textFormat: Text.PlainText
                                    color: drawer.mutedColor
                                    elide: Text.ElideRight
                                    font.pixelSize: Math.max(9, Theme.textSize - 2)
                                }
                                Label {
                                    text: "↓ " + Format.formatRate(peerRow.model.downRate) + "  ↑ " + Format.formatRate(peerRow.model.upRate)
                                    color: drawer.mutedColor
                                    font.pixelSize: Math.max(9, Theme.textSize - 2)
                                    font.features: ({ "tnum": 1 })
                                }
                            }
                        }

                        Rectangle {
                            height: 1
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            color: Qt.alpha(Theme.foreground, 0.08)
                        }
                    }
                }
            }

            // Tab 3: Options
            Flickable {
                contentWidth: width
                contentHeight: optCol.implicitHeight + 24
                clip: true

                ColumnLayout {
                    id: optCol
                    width: parent.width - 24
                    x: 12
                    y: 12
                    spacing: 10

                    RowLayout {
                        Layout.fillWidth: true
                        EchoSwitch {
                            id: dlLimitSwitch
                            text: qsTr("Limit download (kB/s)")
                            checked: Boolean(Details.options.downloadLimited)
                            onToggled: Details.setOption("downloadLimited", checked)
                        }
                    }
                    EchoSpinBox {
                        Layout.fillWidth: true
                        enabled: dlLimitSwitch.checked
                        from: 0
                        to: 1000000
                        editable: true
                        value: Details.options.downloadLimit !== undefined ? Number(Details.options.downloadLimit) : 0
                        onValueModified: Details.setOption("downloadLimit", value)
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        EchoSwitch {
                            id: ulLimitSwitch
                            text: qsTr("Limit upload (kB/s)")
                            checked: Boolean(Details.options.uploadLimited)
                            onToggled: Details.setOption("uploadLimited", checked)
                        }
                    }
                    EchoSpinBox {
                        Layout.fillWidth: true
                        enabled: ulLimitSwitch.checked
                        from: 0
                        to: 1000000
                        editable: true
                        value: Details.options.uploadLimit !== undefined ? Number(Details.options.uploadLimit) : 0
                        onValueModified: Details.setOption("uploadLimit", value)
                    }

                    Label {
                        text: qsTr("Seed ratio mode")
                        color: drawer.mutedColor
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                    }
                    EchoComboBox {
                        Layout.fillWidth: true
                        model: [qsTr("Global"), qsTr("Custom"), qsTr("Unlimited")]
                        currentIndex: {
                            var m = Details.options.seedRatioMode
                            if (m === "custom") return 1
                            if (m === "unlimited") return 2
                            return 0
                        }
                        onActivated: function(idx) {
                            var modes = ["global", "custom", "unlimited"]
                            Details.setOption("seedRatioMode", modes[idx])
                        }
                    }

                    Label {
                        text: qsTr("Seed ratio limit")
                        color: drawer.mutedColor
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                    }
                    EchoSpinBox {
                        Layout.fillWidth: true
                        enabled: Details.options.seedRatioMode === "custom"
                        from: 0
                        to: 1000
                        value: Details.options.seedRatioLimit !== undefined ? Math.round(Number(Details.options.seedRatioLimit) * 10) : 20
                        textFromValue: function(v) { return (v / 10).toFixed(1) }
                        onValueModified: Details.setOption("seedRatioLimit", value / 10)
                    }

                    EchoCheckBox {
                        Layout.fillWidth: true
                        text: qsTr("Download pieces in order")
                        checked: Boolean(Details.options.sequential)
                        onToggled: Details.setOption("sequential", checked)
                    }

                    EchoCheckBox {
                        Layout.fillWidth: true
                        text: qsTr("Honour global speed limits")
                        checked: Boolean(Details.options.honorsSessionLimits)
                        onToggled: Details.setOption("honorsSessionLimits", checked)
                    }
                }
            }
        }
    }
}
