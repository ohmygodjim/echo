pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts
import EchoTorrent
import "Format.js" as Format
import "ColorUtil.js" as ColorUtil

ApplicationWindow {
    id: win

    width: 680
    height: 520
    minimumWidth: 520
    minimumHeight: 380
    visible: true
    title: qsTr("Echo")
    color: Theme.background
    font.family: win.appFontFamily
    font.pixelSize: Theme.textSize

    Material.theme: Theme.light ? Material.Light : Material.Dark
    Material.accent: Theme.accent
    Material.background: Theme.background
    Material.foreground: Theme.foreground

    readonly property bool rightToLeft: Application.layoutDirection === Qt.RightToLeft

    readonly property color surfaceColor: ColorUtil.surfaceElevated(Theme.background, Theme.foreground, Theme.light, Theme.colors.lighter_background)
    readonly property color borderColor: ColorUtil.hairline(Theme.foreground, Theme.light)
    readonly property color hoverColor: ColorUtil.hoverFill(Theme.background, Theme.foreground, Theme.light)
    readonly property color selectionColor: ColorUtil.selectedFill(Theme.background, Theme.foreground, Theme.accent, Theme.light, Theme.colors.selection)
    readonly property color mutedColor: ColorUtil.mutedOn(Theme.foreground, Theme.background, 4.6)
    readonly property color errorColor: ColorUtil.semanticOn(Theme.colors.red !== undefined ? Theme.colors.red : Theme.accent, Theme.foreground, Theme.background, 4.6)
    readonly property color errorTextColor: ColorUtil.textOnSolid(win.errorColor, Theme.foreground, Theme.background)
    readonly property color successColor: ColorUtil.semanticOn(Theme.colors.green !== undefined ? Theme.colors.green : Theme.accent, Theme.foreground, Theme.background, 4.6)
    readonly property color warningColor: ColorUtil.semanticOn(Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent, Theme.foreground, Theme.background, 4.6)

    // A wash is the theme's own yellow: darkened to be read as text it turns
    // muddy on a light theme.
    readonly property color warningWash: Theme.colors.yellow !== undefined ? Theme.colors.yellow : Theme.accent
    // Red and yellow text also has to read on a wash of its own colour.
    readonly property color errorOnWashColor: ColorUtil.semanticOn(win.errorColor, Theme.foreground, ColorUtil.mix(Theme.background, win.errorColor, 0.16), 4.6)
    readonly property color warningOnWashColor: ColorUtil.semanticOn(win.warningColor, Theme.foreground, ColorUtil.mix(Theme.background, win.warningColor, 0.16), 4.6)

    readonly property int rRow: Math.min(6, Theme.radius)
    readonly property int rChip: Math.min(4, Theme.radius)
    readonly property int rBar: Math.min(2, Theme.radius)
    property bool searchExpanded: false
    readonly property bool searchOpen: searchExpanded || searchField.text.length > 0
    // The search field and a wide VPN pill take the tabs' room in all but a wide window.
    readonly property bool showInlineTabs: win.width - (win.searchOpen ? 200 : 0) - vpnPill.implicitWidth >= 640 && Theme.textSize <= 14
    // Header, banners, rows and footer all start and end on this margin.
    readonly property int gutter: win.width < 560 ? 16 : 24
    // A narrow tile, or large text: the VPN badge and footer say less.
    readonly property bool compact: win.width < Theme.textSize * 40
    // The footer drops what it can do without.
    readonly property bool tight: win.width < Theme.textSize * 46

    // Omarchy's font, whichever it is, is what "monospace" resolves to.
    readonly property string appFontFamily: "monospace"
    readonly property real contentMaxWidth: 820

    function motionMs(ms) {
        return Theme.reducedMotion ? 0 : ms
    }

    // How many transfers are filling their files, which the engine does while
    // staying Ready.
    property int preparingCount: 0

    property string selectedHash: ""
    property bool inspectorOpen: false
    property string toastMessage: ""
    property bool toastOk: true

    // Torrents.get() is a getter: the revision makes the binding ask again.
    property int revision: 0
    readonly property var selectedTorrent: win.revision >= 0 && win.selectedHash.length > 0
                                           ? Torrents.get(win.selectedHash) : ({})
    readonly property bool selectedFinished: win.selectedTorrent && Boolean(win.selectedTorrent.finished)
    // Finished, with a film in it that isn't in the library yet.
    readonly property bool selectedMovable: selectedFinished && Boolean(win.selectedTorrent.video)
                                            && !win.selectedTorrent.filed
    readonly property bool textInputFocused: win.activeFocusItem instanceof TextInput
                                             || win.activeFocusItem instanceof TextEdit
    // The tunnel is up but the engine isn't verified to be on it: no green.
    readonly property bool vpnUnverified: Vpn.connected && Engine.state === Engine.Ready && !Vpn.locked
    // The VPN is on again, but the engine can't use it until it is restarted.
    readonly property bool engineCutOff: Engine.vpnBlocked && Vpn.connected && !Vpn.exposed
    // The drive that just came back, while it is worth saying.
    property string returnedDrive: ""
    // P0-ready bridge: swap `null` to `Setup` when the Setup singleton lands.
    property var setupModel: Setup
    // An older VPN lock: setup is offered, and its card shows only when asked for.
    readonly property bool lockUpdate: Boolean(win.setupModel && win.setupModel["lockUpdate"] === true)
    readonly property string lockUpdateText: qsTr("Echo's VPN lock needs updating, and your torrents and settings are kept.")
    property bool lockUpdateOpen: false
    onLockUpdateChanged: if (!lockUpdate) lockUpdateOpen = false
    readonly property bool needsSetup: Boolean(win.setupModel && win.setupModel["needsSetup"] === true)
                                       || (win.lockUpdate && win.lockUpdateOpen)
    readonly property bool filmsEnabled: (win.setupModel && win.setupModel["filmsEnabled"] !== undefined)
                                         ? Boolean(win.setupModel["filmsEnabled"]) : true
    readonly property bool vpnProtected: vpnBanner.lockState === "on" && !Vpn.exposed
    readonly property bool engineRunning: Engine.state !== Engine.Stopped && Engine.state !== Engine.Error
    readonly property string vpnDisplayName: ColorUtil.vpnProviderDisplayName(Vpn.providerName, Vpn.detected, Vpn.interfaceName)
    readonly property bool vpnDown: !Vpn.connected && !Vpn.connecting && Engine.state !== Engine.Stopped
    readonly property bool driveMissing: !Engine.driveMounted && Engine.state !== Engine.Stopped
    readonly property string diskFullMessage: qsTr("Drive is full — free space, then resume")
    property string diskFullHash: ""
    readonly property bool diskFull: diskFullHash.length > 0

    function refreshDiskFullHash() {
        const n = Torrents.count
        for (let i = 0; i < n; ++i) {
            const row = Torrents.at(i)
            if (row && row.errorText === win.diskFullMessage) {
                win.diskFullHash = row.hash || ""
                return
            }
        }
        win.diskFullHash = ""
    }

    // Only what the full drive stopped: the rest was paused for another reason.
    function resumeDiskFull() {
        const hashes = []
        for (let i = 0; i < Torrents.count; ++i) {
            const row = Torrents.at(i)
            if (row && row.errorText === win.diskFullMessage)
                hashes.push(row.hash)
        }
        hashes.forEach(hash => Torrents.resume(hash))
    }

    function updateDiskFullRange(topRow, bottomRow) {
        if (topRow < 0 || bottomRow < topRow) {
            win.refreshDiskFullHash()
            return
        }
        const n = Torrents.count
        const end = Math.min(bottomRow, n - 1)
        let currentStillInRange = false
        for (let i = topRow; i <= end; ++i) {
            const row = Torrents.at(i)
            if (!row) continue
            if (row.errorText === win.diskFullMessage) {
                win.diskFullHash = row.hash || ""
                return
            }
            if (win.diskFullHash.length > 0 && row.hash === win.diskFullHash)
                currentStillInRange = true
        }
        if (currentStillInRange)
            win.refreshDiskFullHash()
    }
    // Nothing that needs the engine can work: those actions are off.
    readonly property bool engineDown: Engine.state === Engine.Stopped || Engine.state === Engine.Error
    readonly property bool selectedPending: Boolean(win.selectedTorrent && win.selectedTorrent.pending)

    function resumable(state) {
        return state === "paused" || state === "queued" || state === "error"
    }
    readonly property bool isWideForDock: win.width >= 640

    function hashAt(index) {
        if (index < 0 || index >= shown.count)
            return ""
        var rowItem = list.itemAtIndex(index) as TorrentRow
        if (rowItem && rowItem.model && rowItem.model.hash !== undefined)
            return String(rowItem.model.hash)
        var saved = list.currentIndex
        list.positionViewAtIndex(index, ListView.Contain)
        rowItem = list.itemAtIndex(index) as TorrentRow
        if (rowItem && rowItem.model && rowItem.model.hash !== undefined)
            return String(rowItem.model.hash)
        list.currentIndex = saved
        return ""
    }

    function selectIndex(index) {
        if (shown.count === 0) {
            win.selectedHash = ""
            list.currentIndex = -1
            return
        }
        var clamped = Math.max(0, Math.min(shown.count - 1, index))
        list.currentIndex = clamped
        list.positionViewAtIndex(clamped, ListView.Contain)
        var h = win.hashAt(clamped)
        if (h.length > 0)
            win.selectedHash = h
    }

    // Keys act on the selection, so a row the filter hides can't stay selected.
    function dropHiddenSelection() {
        if (win.selectedHash.length === 0)
            return
        for (let i = 0; i < shown.count; i++) {
            if (shown.data(shown.index(i, 0), Qt.UserRole) === win.selectedHash) {
                list.currentIndex = i
                return
            }
        }
        win.selectedHash = ""
        list.currentIndex = -1
    }

    function toggleInspector() {
        var opening = !win.inspectorOpen
        if (opening && win.selectedHash.length === 0 && shown.count > 0)
            win.selectIndex(0)
        win.inspectorOpen = opening
    }

    // "", "stopping" or "failed", while Quit stops the engine.
    property string quitState: ""
    // A stop would cut a move short. Only this window starts one, and there is
    // one window.
    readonly property bool moveRunning: Movies.movingHash.length > 0
    readonly property bool transferring: Engine.state !== Engine.Stopped
                                         && downloadingNow.count + seedingNow.count > 0
    readonly property string cantQuitText: qsTr("Can't quit: moving files")

    function quitEcho() {
        if (win.quitState === "stopping")
            return
        if (win.moveRunning) {
            win.showToast(false, win.cantQuitText)
            return
        }
        if (win.needsSetup && !win.engineRunning) {
            win.close()
            return
        }
        // Always asked, even of an engine that looks stopped: its unit may be
        // about to start it again. Stopped is also what shows before any look.
        win.quitState = "stopping"
        Engine.stopEngine()
    }

    function finishQuit() {
        win.quitState = ""
        win.close()
    }

    TorrentFilter { id: downloadingNow; filter: TorrentFilter.Downloading }
    TorrentFilter { id: seedingNow; filter: TorrentFilter.Seeding }

    function showToast(ok, message) {
        if (!message || String(message).length === 0)
            return
        win.toastOk = ok
        win.toastMessage = String(message)
        toastTimer.restart()
    }

    function copyText(text) {
        if (!text || String(text).length === 0)
            return
        clipboardHelper.text = String(text)
        clipboardHelper.selectAll()
        clipboardHelper.copy()
        win.showToast(true, qsTr("Magnet link copied"))
    }

    Timer {
        id: toastTimer
        interval: 4000
        onTriggered: win.toastMessage = ""
    }

    Timer {
        id: returnedTimer
        interval: 10000
        onTriggered: win.returnedDrive = ""
    }

    TextEdit {
        id: clipboardHelper
        visible: false
        width: 0
        height: 0
    }

    TorrentFilter {
        id: shown
        filter: TorrentFilter.All
        search: searchField.text
        onFilterChanged: Qt.callLater(win.dropHiddenSelection)
        onSearchChanged: Qt.callLater(win.dropHiddenSelection)
        onCountChanged: Qt.callLater(win.dropHiddenSelection)
    }

    Binding {
        target: win
        property: "preparingCount"
        value: Torrents.preparingCount
    }

    Binding {
        target: Details
        property: "hash"
        value: win.inspectorOpen && !win.selectedPending ? win.selectedHash : ""
    }

    Connections {
        target: Torrents
        function onDataChanged(topLeft, bottomRight) {
            if (win.selectedHash.length === 0)
                return
            const selRow = Torrents.rowOf(win.selectedHash)
            if (selRow >= topLeft.row && selRow <= bottomRight.row)
                win.revision++
        }
        function onRowsRemoved() {
            if (win.selectedHash.length > 0 && Torrents.get(win.selectedHash).hash === undefined) {
                win.selectedHash = ""
                list.currentIndex = -1
            }
            win.revision++
        }
    }

    Connections {
        target: Engine
        function onActionFinished(action: string, ok: bool, message: string) {
            if (action === "stopEngine" && win.quitState === "stopping") {
                // A state with words was seen; a bare "stopped" is only the
                // default from before the first look.
                if (ok || (Engine.state === Engine.Stopped && Engine.stateText.length > 0)) {
                    win.finishQuit()
                } else {
                    win.quitState = "failed"
                }
                return
            }
            // The strip at the top already says what a film was renamed to.
            if (action === "rename" && ok)
                return
            win.showToast(ok, message)
        }
        function onDriveReturned(driveName: string) {
            win.returnedDrive = driveName
            returnedTimer.restart()
        }
    }

    Connections {
        target: Movies
        function onMoved(hash: string, targetPath: string) {
            win.showToast(true, qsTr("Moved to %1").arg(targetPath))
        }
        function onMoveFailed(hash: string, message: string) {
            win.showToast(false, message)
        }
    }

    // Keyboard shortcuts (disabled while typing in a text field)
    Shortcut { sequence: "Ctrl+O"; enabled: !win.textInputFocused; onActivated: addDialog.open() }
    Shortcut { sequence: "Ctrl+U"; enabled: !win.textInputFocused; onActivated: addDialog.open() }
    Shortcut { sequence: "Ctrl+I"; enabled: !win.textInputFocused; onActivated: win.toggleInspector() }
    Shortcut {
        sequence: "Ctrl+F"
        onActivated: {
            win.searchExpanded = true
            searchField.forceActiveFocus()
        }
    }
    Shortcut {
        sequence: "Up"
        enabled: !win.textInputFocused && shown.count > 0
        onActivated: win.selectIndex(list.currentIndex <= 0 ? 0 : list.currentIndex - 1)
    }
    Shortcut {
        sequence: "Down"
        enabled: !win.textInputFocused && shown.count > 0
        onActivated: win.selectIndex(list.currentIndex < 0 ? 0 : Math.min(shown.count - 1, list.currentIndex + 1))
    }
    Shortcut {
        sequence: "Ctrl+M"
        enabled: !win.textInputFocused && win.filmsEnabled && win.selectedFinished && win.selectedHash.length > 0 && !win.driveMissing
        onActivated: {
            var t = win.selectedTorrent
            moveDialog.torrentHash = win.selectedHash
            moveDialog.torrentName = (t && t.name !== undefined) ? String(t.name) : ""
            moveDialog.open()
        }
    }
    Shortcut {
        sequence: "Space"
        // A button reached with Tab takes Space itself.
        enabled: !win.textInputFocused && win.selectedHash.length > 0
                 && !(win.activeFocusItem instanceof AbstractButton && (win.activeFocusItem as AbstractButton).visualFocus)
        onActivated: {
            var t = Torrents.get(win.selectedHash)
            if (!t || t.state === undefined)
                return
            if (win.resumable(t.state)) {
                if (!Engine.driveMounted)
                    return
                Torrents.resume(win.selectedHash)
            } else {
                Torrents.pause(win.selectedHash)
            }
        }
    }
    Shortcut {
        sequence: "Delete"
        enabled: !win.textInputFocused && win.selectedHash.length > 0
        onActivated: {
            var t = Torrents.get(win.selectedHash)
            removeDialog.torrentHash = win.selectedHash
            removeDialog.torrentName = (t && t.name !== undefined) ? String(t.name) : ""
            removeDialog.open()
        }
    }
    Shortcut {
        sequence: "Escape"
        onActivated: {
            if (win.inspectorOpen)
                win.inspectorOpen = false
            else {
                searchField.text = ""
                win.searchExpanded = false
                list.forceActiveFocus()
            }
        }
    }

    // Whatever runs on (a move, a removal) finishes before the app exits.
    Shortcut { sequence: "Ctrl+Q"; onActivated: win.quitEcho() }
    // Opens Settings. An open dialog or popup blocks this, so closing is inside Settings.
    Shortcut {
        sequences: [StandardKey.Preferences, "Ctrl+,"]
        enabled: !Setup.needsSetup && !settingsPopup.visible
        onActivated: settingsPopup.open()
    }
    Shortcut {
        sequences: ["?", "Shift+?"]
        enabled: !win.textInputFocused
        onActivated: shortcutsDialog.open()
    }

    QuitDialog {
        objectName: "quitDialog"
        visible: win.quitState !== ""
        failed: win.quitState === "failed"
        rightToLeft: win.rightToLeft
        surfaceColor: Theme.background
        borderColor: win.borderColor
        mutedColor: win.mutedColor
        onRetry: win.quitEcho()
        onCloseAnyway: win.finishQuit()
    }

    ShortcutsDialog {
        id: shortcutsDialog
        objectName: "shortcuts"
        rightToLeft: win.rightToLeft
        surfaceColor: Theme.background
        borderColor: win.borderColor
        mutedColor: win.mutedColor
    }

    AddDialog {
        id: addDialog
        objectName: "addDialog"
        rightToLeft: win.rightToLeft
        surfaceColor: Theme.background
        borderColor: win.borderColor
        mutedColor: win.mutedColor
    }

    RemoveDialog {
        id: removeDialog
        objectName: "removeDialog"
        rightToLeft: win.rightToLeft
        surfaceColor: Theme.background
        borderColor: win.borderColor
        mutedColor: win.mutedColor
        errorColor: win.errorColor
    }

    MoveToMoviesDialog {
        id: moveDialog
        objectName: "moveDialog"
        rightToLeft: win.rightToLeft
        surfaceColor: Theme.background
        borderColor: win.borderColor
        mutedColor: win.mutedColor
        errorColor: win.errorColor
        warningColor: win.warningColor
    }

    UpdatesBridge {
        id: updatesBridge
        objectName: "updatesBridge"
    }

    UpdatesPopover {
        id: updatesPopover
        objectName: "updatesPopover"
        parent: win.contentItem
        updates: updatesBridge
        lockUpdate: win.lockUpdate
        rightToLeft: win.rightToLeft
        appFontFamily: win.appFontFamily
        surfaceColor: win.surfaceColor
        borderColor: win.borderColor
        mutedColor: win.mutedColor
        x: Math.max(12, Math.min(parent.width - width - 12,
                                 (win.width - Math.min(win.width, win.contentMaxWidth)) / 2 + win.gutter))
        y: Math.max(12, parent.height - height - 44)
    }

    Popup {
        id: settingsPopup
        objectName: "settings"
        Binding on enter { when: Theme.reducedMotion; value: null }
        Binding on exit { when: Theme.reducedMotion; value: null }
        parent: win.contentItem
        padding: 14
        width: Math.min(380, win.width - 32)
        y: headerBar.height + 6
        height: Math.min(settingsFlick.implicitHeight + 28, Math.max(180, parent.height - y - 16))
        x: {
            const contentLeft = (win.width - Math.min(win.width, win.contentMaxWidth)) / 2 + win.gutter
            const contentRight = win.width - contentLeft
            const desired = win.rightToLeft ? contentLeft : (contentRight - width)
            return Math.max(12, Math.min(parent.width - width - 12, desired))
        }
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        // The menu button closes Settings and opens the menu in one click: the
        // menu keeps the keyboard.
        onClosed: if (appMenu.visible) appMenu.forceActiveFocus()
        background: Rectangle {
            color: win.surfaceColor
            border.color: win.borderColor
            border.width: 1
            radius: Math.min(8, Theme.radius)
        }
        Connections {
            target: Setup
            ignoreUnknownSignals: true
            function onDownloadDirChosen(path) {
                if (!win.needsSetup)
                    Setup.setDownloadDir(path)
            }
            function onFilmsDirChosen(path) {
                if (!win.needsSetup)
                    Setup.setFilmsDir(path)
            }
        }
        contentItem: Flickable {
            id: settingsFlick
            clip: true
            contentWidth: width
            contentHeight: settingsCol.implicitHeight
            implicitHeight: settingsCol.implicitHeight
            boundsBehavior: Flickable.StopAtBounds

            ColumnLayout {
                id: settingsCol
                width: settingsFlick.width
                spacing: 12

                Shortcut {
                    enabled: settingsPopup.visible
                    sequences: [StandardKey.Preferences, "Ctrl+,"]
                    onActivated: settingsPopup.close()
                }

                // Folders & Films section
                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        textFormat: Text.PlainText
                        color: Theme.foreground
                        font.pixelSize: Theme.textSize
                        font.weight: Font.DemiBold
                        text: qsTr("Folders & Films")
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            Label {
                                textFormat: Text.PlainText
                                color: win.mutedColor
                                font.pixelSize: Math.max(10, Theme.textSize - 2)
                                text: qsTr("Download folder")
                            }
                            Label {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                font.family: win.appFontFamily
                                font.pixelSize: Math.max(10, Theme.textSize - 1)
                                color: Theme.foreground
                                text: Setup.downloadDir
                            }
                        }

                        EchoButton {
                            bordered: true
                            text: qsTr("Choose…")
                            fontPixelSize: Math.max(10, Theme.textSize - 2)
                            onClicked: Setup.browseDownloadDir()
                        }
                    }

                    EchoSwitch {
                        objectName: "organiseFilms"
                        Layout.fillWidth: true
                        text: qsTr("Organise finished films")
                        checked: Setup.filmsEnabled
                        onToggled: Setup.setFilmsEnabled(checked)
                    }

                    RowLayout {
                        visible: Setup.filmsEnabled
                        Layout.fillWidth: true
                        spacing: 8

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 1
                            Label {
                                textFormat: Text.PlainText
                                color: win.mutedColor
                                font.pixelSize: Math.max(10, Theme.textSize - 2)
                                text: qsTr("Films folder")
                            }
                            Label {
                                Layout.fillWidth: true
                                textFormat: Text.PlainText
                                elide: Text.ElideMiddle
                                font.family: win.appFontFamily
                                font.pixelSize: Math.max(10, Theme.textSize - 1)
                                color: Theme.foreground
                                text: Setup.filmsDir
                            }
                        }

                        EchoButton {
                            bordered: true
                            text: qsTr("Choose…")
                            fontPixelSize: Math.max(10, Theme.textSize - 2)
                            onClicked: Setup.browseFilmsDir()
                        }
                    }

                    EchoSwitch {
                        objectName: "autoRename"
                        visible: win.filmsEnabled
                        Layout.fillWidth: true
                        text: qsTr("Rename finished movies automatically")
                        checked: Movies.autoRename
                        onToggled: Movies.autoRename = checked
                    }

                    RowLayout {
                        visible: Setup.foldersPendingApply
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            color: win.warningColor
                            text: qsTr("Allow the engine to use these folders.")
                        }

                        EchoButton {
                            bordered: true
                            tint: win.warningColor
                            text: qsTr("Allow folders")
                            fontPixelSize: Math.max(10, Theme.textSize - 2)
                            onClicked: Setup.applyFolders()
                        }
                    }

                    RowLayout {
                        visible: Setup.engineRestartNeeded
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            color: win.mutedColor
                            text: qsTr("Restart the engine to use the updated folders.")
                        }

                        EchoButton {
                            bordered: true
                            text: qsTr("Restart engine")
                            fontPixelSize: Math.max(10, Theme.textSize - 2)
                            onClicked: Engine.startEngine()
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 1
                    color: win.borderColor
                }

                VpnSettingsSection {
                    engineRunning: win.engineRunning
                    Layout.fillWidth: true
                    vpn: Vpn
                    setupComplete: !win.needsSetup
                    appFontFamily: win.appFontFamily
                }
            }
        }
    }

    // Whole-window drop area for .torrent files or magnet links
    DropArea {
        id: dropArea
        anchors.fill: parent
        z: 100
        onEntered: function(drag) {
            if (drag.hasUrls || drag.hasText)
                drag.acceptProposedAction()
        }
        onDropped: function(drop) {
            if (drop.hasUrls) {
                for (let i = 0; i < drop.urls.length; i++) {
                    Engine.addFile(drop.urls[i])
                }
            } else if (drop.hasText) {
                const txt = String(drop.text).trim()
                if (txt.indexOf("magnet:") === 0)
                    Engine.addMagnet(txt)
            }
        }
    }

    Item {
        anchors.fill: parent
        LayoutMirroring.enabled: win.rightToLeft
        LayoutMirroring.childrenInherit: true

        ColumnLayout {
            anchors.fill: parent
            spacing: 0

            // Zone 1: Unified Quiet Header (single continuous Theme.background canvas)
            Item {
                id: headerBar
                z: 2
                Layout.fillWidth: true
                implicitHeight: Math.max(48, toolbarRow.implicitHeight + 16)

                RowLayout {
                    id: toolbarRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 8

                    AccentButton {
                        id: addBtn
                        objectName: "add"
                        enabled: !win.needsSetup
                        text: qsTr("+ Add")
                        fontPixelSize: Math.max(11, Theme.textSize - 1)
                        hPadding: 12
                        onClicked: addDialog.open()
                    }

                    Row {
                        spacing: 2

                        EchoIconButton {
                            objectName: "pauseAll"
                            enabled: !win.needsSetup && !win.engineDown && !win.driveMissing
                            iconName: "pause"
                            tip: qsTr("Pause All")
                            onClicked: Engine.pauseAll()
                        }

                        EchoIconButton {
                            objectName: "resumeAll"
                            enabled: !win.needsSetup && !win.engineDown && !win.driveMissing
                            iconName: "play"
                            tip: qsTr("Resume All")
                            onClicked: Engine.resumeAll()
                        }
                    }

                    Rectangle {
                        Layout.preferredWidth: 1
                        Layout.preferredHeight: 18
                        color: win.borderColor
                    }

                    // Responsive filters: inline quiet tabs when wide, compact EchoComboBox when narrow
                    Row {
                        id: tabRow
                        visible: win.showInlineTabs
                        spacing: 2

                        Repeater {
                            model: [
                                { label: qsTr("All"), value: TorrentFilter.All },
                                { label: qsTr("Active"), value: TorrentFilter.Active },
                                { label: qsTr("Downloading"), value: TorrentFilter.Downloading },
                                { label: qsTr("Seeding"), value: TorrentFilter.Seeding },
                                { label: qsTr("Paused"), value: TorrentFilter.Paused }
                            ]
                            delegate: AbstractButton {
                                id: fTab
                                Accessible.role: Accessible.PageTab
                                Accessible.name: fTab.modelData.label
                                Accessible.checkable: true
                                Accessible.checked: fTab.active
                                required property var modelData
                                readonly property bool active: shown.filter === fTab.modelData.value
                                implicitWidth: fLabel.implicitWidth + 12
                                implicitHeight: Math.max(32, fLabel.implicitHeight + 12)
                                hoverEnabled: true
                                onClicked: shown.filter = fTab.modelData.value
                                HoverHandler { cursorShape: Qt.PointingHandCursor }

                                background: Item {
                                    FocusRing { visible: fTab.visualFocus }
                                    Rectangle {
                                        anchors.left: parent.left
                                        anchors.right: parent.right
                                        anchors.bottom: parent.bottom
                                        anchors.leftMargin: 4
                                        anchors.rightMargin: 4
                                        height: 2
                                        radius: win.rBar
                                        color: Theme.accent
                                        visible: fTab.active
                                    }
                                }

                                contentItem: Label {
                                    id: fLabel
                                    text: fTab.modelData.label
                                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                                    font.weight: fTab.active ? Font.DemiBold : Font.Normal
                                    color: fTab.active || fTab.hovered ? Theme.foreground : win.mutedColor
                                    horizontalAlignment: Text.AlignHCenter
                                    verticalAlignment: Text.AlignVCenter
                                }
                            }
                        }
                    }

                    EchoComboBox {
                        id: filterCombo
                        visible: !win.showInlineTabs && (!win.searchOpen || win.width >= 640)
                        model: [qsTr("All"), qsTr("Active"), qsTr("Downloading"), qsTr("Seeding"), qsTr("Paused")]
                        currentIndex: {
                            if (shown.filter === TorrentFilter.Active) return 1
                            if (shown.filter === TorrentFilter.Downloading) return 2
                            if (shown.filter === TorrentFilter.Seeding) return 3
                            if (shown.filter === TorrentFilter.Paused) return 4
                            return 0
                        }
                        onActivated: function(idx) {
                            var values = [
                                TorrentFilter.All,
                                TorrentFilter.Active,
                                TorrentFilter.Downloading,
                                TorrentFilter.Seeding,
                                TorrentFilter.Paused
                            ]
                            shown.filter = values[idx]
                        }
                    }

                    Item { Layout.fillWidth: true }

                    // Expandable inline search
                    EchoTextField {
                        id: searchField
                        visible: win.searchOpen
                        Layout.preferredWidth: Math.min(200, Math.max(130, win.width * 0.25))
                        Layout.minimumWidth: 90
                        implicitHeight: Math.max(30, Theme.textSize + 16)
                        hint: qsTr("Filter by name")
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        rightPadding: searchField.text.length > 0 ? 30 : 10
                        onAccepted: list.forceActiveFocus()
                        onActiveFocusChanged: {
                            if (!activeFocus && searchField.text.length === 0)
                                win.searchExpanded = false
                        }

                        EchoIconButton {
                            visible: searchField.text.length > 0
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            implicitWidth: 28
                            implicitHeight: 28
                            iconName: "close"
                            iconSize: 12
                            tip: qsTr("Clear Filter")
                            onClicked: {
                                searchField.text = ""
                                win.searchExpanded = false
                                list.forceActiveFocus()
                            }
                        }
                    }

                    EchoIconButton {
                        visible: !win.searchOpen
                        iconName: "search"
                        tip: qsTr("Filter by name (Ctrl+F)")
                        onClicked: {
                            win.searchExpanded = true
                            searchField.forceActiveFocus()
                        }
                    }

                    // Sharp-rChip VPN Badge
                    Button {
                        id: vpnPill
                        objectName: "vpnPill"
                        // An older lock has no VPN to name here, and none to set up.
                        visible: !win.lockUpdate || Vpn.exposed || vpnBanner.lockState !== "none"
                        Accessible.name: Vpn.statusText
                        // In a narrow tile a healthy tunnel is just its dot.
                        readonly property bool dotOnly: win.compact && Vpn.connected
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        implicitHeight: Math.max(28, vpnPillRow.implicitHeight + 8)
                        implicitWidth: Math.max(28, vpnPillRow.implicitWidth + 18)
                        padding: 0
                        // Material sets these itself, over padding.
                        leftPadding: 0
                        rightPadding: 0
                        readonly property string effLockState: vpnBanner.lockState
                        readonly property bool pillProtected: vpnPill.effLockState === "on" && !Vpn.exposed
                        readonly property bool pillWarn: !Vpn.exposed && vpnPill.effLockState === "noTraffic"
                        readonly property bool pillCalm: !Vpn.exposed && (vpnPill.effLockState === "applying"
                                                                         || vpnPill.effLockState === "unverified"
                                                                         || (Setup.needsSetup && vpnPill.effLockState === "none"))
                        readonly property bool pillError: Vpn.exposed
                                                          || vpnPill.effLockState === "mismatch"
                                                          || vpnPill.effLockState === "failed"
                                                          || vpnPill.effLockState === "down"
                                                          || (!Setup.needsSetup && vpnPill.effLockState === "none")
                        EchoToolTip {
                            visible: vpnPill.hovered
                            text: {
                                let parts = []
                                if (win.vpnDisplayName.length > 0)
                                    parts.push(win.vpnDisplayName)
                                if (Vpn.interfaceName.length > 0)
                                    parts.push(Vpn.interfaceName)
                                if (Vpn.statusText.length > 0)
                                    parts.push(Vpn.statusText)
                                return parts.join(" · ")
                            }
                        }
                        onClicked: {
                            if (vpnPill.effLockState === "down" && Vpn.canConnect && !Vpn.connecting)
                                Vpn.connectVpn()
                        }
                        background: Rectangle {
                            radius: win.rChip
                            color: vpnPill.pillProtected || vpnPill.pillCalm
                                   ? Qt.alpha(Theme.foreground, 0.06)
                                   : (vpnPill.pillWarn
                                      ? Qt.alpha(win.warningColor, 0.16)
                                      : Qt.alpha(win.errorColor, 0.16))
                            border.color: vpnPill.pillProtected || vpnPill.pillCalm
                                          ? win.borderColor
                                          : (vpnPill.pillWarn ? win.warningColor : win.errorColor)
                            border.width: 1

                            FocusRing { visible: vpnPill.visualFocus }
                        }
                        contentItem: Item {
                            Row {
                                id: vpnPillRow
                                anchors.centerIn: parent
                                spacing: vpnPill.dotOnly ? 0 : 6
                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: vpnPill.pillProtected ? "●"
                                          : vpnPill.pillCalm ? "◌" : "▲"
                                    font.pixelSize: Math.max(9, Theme.textSize - 3)
                                    color: vpnPill.pillProtected ? win.successColor
                                           : vpnPill.pillCalm ? ColorUtil.mutedOn(Theme.foreground, ColorUtil.mix(Theme.background, Theme.foreground, 0.12), 4.6)
                                           : (vpnPill.pillWarn ? win.warningOnWashColor : win.errorOnWashColor)
                                }
                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: !vpnPill.dotOnly
                                    text: {
                                        if (Vpn.exposed)
                                            return qsTr("VPN Exposed")
                                        if (vpnPill.effLockState === "on") {
                                            if (Vpn.location.length > 0)
                                                return Vpn.location
                                            if (win.vpnDisplayName.length > 0)
                                                return win.vpnDisplayName
                                            return qsTr("VPN On")
                                        }
                                        if (vpnPill.effLockState === "unverified")
                                            return qsTr("Checking VPN…")
                                        if (vpnPill.effLockState === "noTraffic") {
                                            return win.vpnDisplayName.length > 0
                                                   ? qsTr("%1 · No Traffic").arg(win.vpnDisplayName)
                                                   : qsTr("VPN · No Traffic")
                                        }
                                        if (vpnPill.effLockState === "mismatch")
                                            return qsTr("VPN Lock Mismatch")
                                        if (vpnPill.effLockState === "failed")
                                            return qsTr("VPN Lock Failed")
                                        if (vpnPill.effLockState === "applying")
                                            return qsTr("Applying lock…")
                                        if (vpnPill.effLockState === "down") {
                                            return win.vpnDisplayName.length > 0
                                                   ? qsTr("%1 Off").arg(win.vpnDisplayName)
                                                   : qsTr("VPN Off")
                                        }
                                        return qsTr("No VPN Set")
                                    }
                                    textFormat: Text.PlainText
                                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                                    font.weight: vpnPill.pillProtected ? Font.Normal : Font.DemiBold
                                    color: vpnPill.pillProtected ? Theme.foreground
                                           : vpnPill.pillCalm ? ColorUtil.mutedOn(Theme.foreground, ColorUtil.mix(Theme.background, Theme.foreground, 0.12), 4.6)
                                           : (vpnPill.pillWarn ? win.warningOnWashColor : win.errorOnWashColor)
                                    elide: Text.ElideRight
                                    width: vpnPill.dotOnly ? 0 : Math.min(140, implicitWidth)
                                }
                            }
                        }
                    }

                    // Inspector toggle
                    EchoIconButton {
                        id: inspectorToggleBtn
                        iconName: "info"
                        iconColor: win.inspectorOpen ? Theme.accent : Theme.foreground
                        tip: qsTr("Inspector (Ctrl+I)")
                        onClicked: win.toggleInspector()

                        Rectangle {
                            anchors.fill: parent
                            visible: win.inspectorOpen
                            radius: win.rChip
                            color: Qt.alpha(Theme.accent, 0.12)
                            border.color: Theme.accent
                            border.width: 1
                        }
                    }

                    // Application menu
                    EchoIconButton {
                        id: menuBtn
                        objectName: "menuButton"
                        iconName: "menu"
                        tip: qsTr("Menu")
                        checked: appMenu.opened
                        onClicked: {
                            if (appMenu.opened)
                                appMenu.close()
                            else
                                appMenu.open()
                        }

                        Menu {
                            id: appMenu
                            objectName: "appMenu"
                            Binding on enter { when: Theme.reducedMotion; value: null }
                            Binding on exit { when: Theme.reducedMotion; value: null }
                            // Wide enough for the longest Quit label.
                            implicitWidth: Math.max(230, menuQuit.implicitContentWidth + 24)
                            topPadding: 4
                            bottomPadding: 4
                            leftPadding: 0
                            rightPadding: 0
                            x: win.rightToLeft ? 0 : (menuBtn.width - width)
                            y: menuBtn.height + Math.round((headerBar.height - menuBtn.height) / 2) + 6
                            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
                            // What an entry opens waits for the menu to close: a closing
                            // menu takes the keyboard back, and Esc would go nowhere.
                            property var openNext: null
                            onClosed: {
                                const next = openNext
                                openNext = null
                                if (next)
                                    next()
                            }

                            background: Rectangle {
                                implicitWidth: 230
                                color: win.surfaceColor
                                border.color: win.borderColor
                                border.width: 1
                                radius: Math.min(8, Theme.radius)
                            }

                            EchoMenuItem {
                                id: menuSettings
                                objectName: "menuSettings"
                                LayoutMirroring.enabled: win.rightToLeft
                                LayoutMirroring.childrenInherit: true
                                enabled: !win.needsSetup
                                text: qsTr("Settings")
                                shortcutText: "Ctrl+,"
                                onTriggered: appMenu.openNext = () => settingsPopup.open()
                            }

                            EchoMenuItem {
                                id: menuShortcuts
                                objectName: "menuShortcuts"
                                LayoutMirroring.enabled: win.rightToLeft
                                LayoutMirroring.childrenInherit: true
                                text: qsTr("Keyboard shortcuts")
                                shortcutText: "?"
                                onTriggered: appMenu.openNext = () => shortcutsDialog.open()
                            }

                            MenuSeparator {
                                padding: 0
                                topPadding: 4
                                bottomPadding: 4
                                leftPadding: 10
                                rightPadding: 10
                                contentItem: Rectangle {
                                    implicitWidth: 1
                                    implicitHeight: 1
                                    color: win.borderColor
                                }
                            }

                            EchoMenuItem {
                                id: menuQuit
                                objectName: "menuQuit"
                                LayoutMirroring.enabled: win.rightToLeft
                                LayoutMirroring.childrenInherit: true
                                enabled: !win.moveRunning
                                text: win.moveRunning ? win.cantQuitText
                                      : win.transferring ? qsTr("Quit and stop downloads") : qsTr("Quit")
                                shortcutText: "Ctrl+Q"
                                onTriggered: win.quitEcho()
                            }
                        }
                    }
                }

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: win.borderColor
                }
            }

            // Update strip (only visible when an update state is active)
            UpdateStrip {
                objectName: "updateStrip"
                updates: updatesBridge
                lockUpdate: win.lockUpdate
                maxWidth: win.contentMaxWidth
                gutter: win.gutter
                appFontFamily: win.appFontFamily
                motionDuration: win.motionMs(150)
                surfaceColor: win.surfaceColor
                borderColor: win.borderColor
                mutedColor: win.mutedColor
                errorColor: win.errorColor
                warningColor: win.warningColor
                successColor: win.successColor
            }

            RenameStrip {
                objectName: "renameStrip"
                maxWidth: win.contentMaxWidth
                gutter: win.gutter
                surfaceColor: win.surfaceColor
                borderColor: win.borderColor
                mutedColor: win.mutedColor
                onEditRequested: function(h) {
                    win.selectedHash = h
                    win.inspectorOpen = true
                }
            }

            // Zone 3: Contextual Status Banners

            // The loudest one: traffic may be leaving outside the VPN.
            Rectangle {
                objectName: "exposedBanner"
                z: 2
                visible: Vpn.exposed
                Layout.fillWidth: true
                implicitHeight: exposedRow.implicitHeight + 18
                color: win.errorColor

                RowLayout {
                    id: exposedRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 10

                    Label {
                        Layout.fillWidth: true
                        text: Vpn.statusText
                        textFormat: Text.PlainText
                        color: win.errorTextColor
                        font.weight: Font.DemiBold
                        wrapMode: Text.Wrap
                    }

                    Button {
                        id: stopBtn
                        objectName: "stopEngine"
                        topInset: 0
                        bottomInset: 0
                        implicitHeight: Math.max(32, Theme.textSize + 18)
                        leftPadding: 12
                        rightPadding: 12
                        onClicked: Engine.stopEngine()
                        background: Rectangle {
                            radius: Theme.radius
                            color: stopBtn.hovered ? Qt.darker(Theme.background, 1.1) : Theme.background

                            FocusRing {
                                anchors.margins: -3
                                border.color: win.errorTextColor
                                visible: stopBtn.visualFocus
                            }
                        }
                        contentItem: Label {
                            text: qsTr("Stop Engine")
                            color: win.errorColor
                            font.weight: Font.DemiBold
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }
                }
            }

            VpnBanner {
                engineRunning: win.engineRunning
                id: vpnBanner
                z: 2
                visible: !win.needsSetup && Engine.state !== Engine.Stopped && vpnBanner.mode !== "none"
                         && !(win.lockUpdate && vpnBanner.mode === "unconfigured")
                vpn: Vpn
                engineVpnBlocked: Engine.vpnBlocked
                maxWidth: win.contentMaxWidth
                gutter: win.gutter
                appFontFamily: win.appFontFamily
                onRestartEngineRequested: Engine.startEngine()
            }

            Rectangle {
                z: 2
                objectName: "lockUpdateBanner"
                visible: win.lockUpdate && !win.lockUpdateOpen
                Layout.fillWidth: true
                implicitHeight: lockUpdateRow.implicitHeight + 14
                color: Qt.alpha(win.warningWash, 0.16)

                RowLayout {
                    id: lockUpdateRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        verticalAlignment: Text.AlignVCenter
                        text: win.lockUpdateText
                        textFormat: Text.PlainText
                        color: win.warningOnWashColor
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        wrapMode: Text.Wrap
                    }

                    EchoButton {
                        objectName: "lockUpdateOpen"
                        text: qsTr("Update lock")
                        onClicked: win.lockUpdateOpen = true
                    }
                }

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: Qt.alpha(win.warningWash, 0.45)
                }
            }

            Rectangle {
                z: 2
                objectName: "driveMissingBanner"
                visible: win.driveMissing
                Layout.fillWidth: true
                implicitHeight: driveBannerLabel.implicitHeight + 14
                color: Qt.alpha(win.warningWash, 0.16)

                Label {
                    id: driveBannerLabel
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    verticalAlignment: Text.AlignVCenter
                    text: qsTr("%1 isn't connected. Downloads are paused").arg(Engine.driveName)
                    textFormat: Text.PlainText
                    color: win.warningOnWashColor
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                    wrapMode: Text.Wrap
                }

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: Qt.alpha(win.warningWash, 0.45)
                }
            }

            Rectangle {
                z: 2
                objectName: "driveReturnedBanner"
                visible: win.returnedDrive.length > 0 && !win.driveMissing
                Layout.fillWidth: true
                implicitHeight: driveReturnedLabel.implicitHeight + 14
                color: Qt.alpha(Theme.accent, 0.10)

                Label {
                    id: driveReturnedLabel
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    verticalAlignment: Text.AlignVCenter
                    text: qsTr("%1 is back. Checking and resuming your torrents").arg(win.returnedDrive)
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                    wrapMode: Text.Wrap
                }

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: win.borderColor
                }
            }

            Rectangle {
                z: 2
                objectName: "diskFullBanner"
                visible: win.diskFull && !win.driveMissing
                Layout.fillWidth: true
                implicitHeight: diskFullRow.implicitHeight + 14
                color: Qt.alpha(win.warningWash, 0.16)

                Connections {
                    target: Torrents
                    function onDataChanged(topLeft, bottomRight) {
                        win.updateDiskFullRange(topLeft.row, bottomRight.row)
                    }
                    function onCountChanged() { win.refreshDiskFullHash() }
                    function onModelReset() { win.refreshDiskFullHash() }
                }

                RowLayout {
                    id: diskFullRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 12

                    Label {
                        Layout.fillWidth: true
                        verticalAlignment: Text.AlignVCenter
                        text: Engine.driveName.length > 0
                              ? qsTr("%1 is full, so downloading paused. Free space or pick another folder").arg(Engine.driveName)
                              : qsTr("Your download drive is full, so downloading paused. Free space or pick another folder")
                        textFormat: Text.PlainText
                        color: win.warningOnWashColor
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        wrapMode: Text.Wrap
                    }

                    EchoButton {
                        objectName: "diskFullOpenFolder"
                        text: qsTr("Open Folder")
                        onClicked: Torrents.openFolder(win.diskFullHash)
                    }

                    EchoButton {
                        objectName: "diskFullResume"
                        text: qsTr("Resume")
                        onClicked: win.resumeDiskFull()
                    }

                    EchoButton {
                        objectName: "diskFullSettings"
                        text: qsTr("Settings")
                        onClicked: settingsPopup.open()
                    }
                }

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: Qt.alpha(win.warningWash, 0.45)
                }
            }

            Rectangle {
                z: 2
                objectName: "prepareBanner"
                visible: Engine.state === Engine.Preparing || win.preparingCount > 0
                Layout.fillWidth: true
                implicitHeight: prepBannerLabel.implicitHeight + 14
                color: Qt.alpha(Theme.accent, 0.12)

                Label {
                    id: prepBannerLabel
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    verticalAlignment: Text.AlignVCenter
                    text: Engine.driveName.length > 0
                          ? qsTr("Setting up space on %1 once, so downloading stays smooth. You can close Echo").arg(Engine.driveName)
                          : qsTr("Setting up drive space once, so downloading stays smooth. You can close Echo")
                    textFormat: Text.PlainText
                    color: Theme.foreground
                    font.pixelSize: Math.max(10, Theme.textSize - 1)
                    wrapMode: Text.Wrap
                }

                // As far as it can be told, else a sweep that only says "busy".
                Rectangle {
                    id: prepTrack
                    visible: Engine.state === Engine.Preparing
                    height: 3
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    color: Qt.alpha(Theme.accent, 0.25)
                    clip: true

                    Rectangle {
                        objectName: "prepareBar"
                        visible: Engine.prepareProgress >= 0
                        height: parent.height
                        width: parent.width * Format.clamp01(Engine.prepareProgress)
                        anchors.left: parent.left
                        color: Theme.accent
                    }

                    Rectangle {
                        id: prepSweep
                        visible: Engine.state === Engine.Preparing && Engine.prepareProgress < 0 && !Theme.reducedMotion
                        height: parent.height
                        width: parent.width * 0.25
                        color: Theme.accent

                        SequentialAnimation on x {
                            running: prepSweep.visible && Engine.state === Engine.Preparing && win.visible
                            loops: Animation.Infinite
                            NumberAnimation { from: -prepSweep.width; to: prepTrack.width; duration: 1400; easing.type: Easing.InOutSine }
                        }
                    }
                }
            }

            // With rows to show (the engine failed, or things wait for it),
                // the way back is here rather than in an empty state.
            Rectangle {
                objectName: "downBanner"
                z: 2
                visible: !vpnBanner.visible
                         && ((win.engineDown && Torrents.count > 0) || win.engineCutOff)
                         && !(Engine.state === Engine.Error && Vpn.lockState === "failed")
                Layout.fillWidth: true
                implicitHeight: errBannerRow.implicitHeight + 14
                color: Engine.state === Engine.Error || win.engineCutOff ? Qt.alpha(win.errorColor, 0.14) : Qt.alpha(Theme.foreground, 0.08)

                RowLayout {
                    id: errBannerRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 10

                    Label {
                        Layout.fillWidth: true
                        text: win.engineCutOff
                              ? Vpn.statusText
                              : (Engine.stateText.length > 0 ? Engine.stateText : qsTr("Engine error"))
                        textFormat: Text.PlainText
                        color: Engine.state === Engine.Error || win.engineCutOff ? win.errorOnWashColor : Theme.foreground
                        font.pixelSize: Math.max(10, Theme.textSize - 1)
                        wrapMode: Text.Wrap
                    }

                    AccentButton {
                        objectName: "startEngine"
                        visible: !win.engineCutOff
                        text: Engine.state === Engine.Error ? qsTr("Retry") : qsTr("Start Engine")
                        onClicked: Engine.startEngine()
                    }

                    // Starting an engine that is cut off restarts it.
                    AccentButton {
                        objectName: "restartEngine"
                        visible: win.engineCutOff
                        text: qsTr("Restart Engine")
                        onClicked: Engine.startEngine()
                    }
                }
            }

            // Zone 4: Main Content Area
            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                RowLayout {
                    anchors.fill: parent
                    spacing: 0

                    Item {
                        z: 1
                        clip: true
                        Layout.fillWidth: true
                        Layout.fillHeight: true

                        // Stopped empty state
                        ColumnLayout {
                            visible: Engine.state === Engine.Stopped && Torrents.count === 0
                            anchors.centerIn: parent
                            width: Math.min(340, parent.width - 40)
                            spacing: 12

                            EchoGlyph {
                                Layout.alignment: Qt.AlignHCenter
                                iconSize: 48
                                strokeColor: win.mutedColor
                            }
                            Label {
                                Layout.fillWidth: true
                                text: Engine.stateText.length > 0 ? Engine.stateText : qsTr("Engine stopped")
                                textFormat: Text.PlainText
                                font.pixelSize: Theme.textSize + 3
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Start the torrent engine to manage your transfers.")
                                color: win.mutedColor
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            AccentButton {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("Start Engine")
                                onClicked: Engine.startEngine()
                            }
                        }

                        // Error empty state
                        ColumnLayout {
                            visible: Engine.state === Engine.Error && Torrents.count === 0
                            anchors.centerIn: parent
                            width: Math.min(340, parent.width - 40)
                            spacing: 12

                            EchoGlyph {
                                Layout.alignment: Qt.AlignHCenter
                                iconSize: 48
                                strokeColor: win.errorColor
                                showAlertSlash: true
                            }
                            Label {
                                Layout.fillWidth: true
                                text: Engine.stateText.length > 0 ? Engine.stateText : qsTr("The engine stopped unexpectedly")
                                textFormat: Text.PlainText
                                color: win.errorColor
                                font.pixelSize: Theme.textSize + 2
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            AccentButton {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("Retry")
                                onClicked: Engine.startEngine()
                            }
                        }

                        // First-run setup card (scrollable so it fits at 580px / 380px heights)
                        Flickable {
                            id: firstRunScroll
                            visible: win.needsSetup
                            anchors.fill: parent
                            onVisibleChanged: {
                                if (visible)
                                    Qt.callLater(function() { firstRunCard.forceActiveFocus() })
                            }
                            clip: true
                            contentWidth: width
                            contentHeight: Math.max(height, firstRunCard.implicitHeight + 32)
                            boundsBehavior: Flickable.StopAtBounds
                            ScrollBar.vertical: ScrollBar {
                                id: firstRunVBar
                                policy: ScrollBar.AsNeeded
                                visible: firstRunScroll.contentHeight > firstRunScroll.height + 1
                                implicitWidth: 6
                                padding: 1
                                background: Item {}
                                contentItem: Rectangle {
                                    implicitWidth: 4
                                    radius: 2
                                    color: firstRunVBar.pressed
                                           ? Qt.alpha(Theme.foreground, 0.45)
                                           : (firstRunVBar.hovered ? Qt.alpha(Theme.foreground, 0.32) : Qt.alpha(Theme.foreground, 0.22))
                                }
                            }

                            FirstRunCard {
                                id: firstRunCard
                                anchors.centerIn: parent
                                width: Math.min(540, firstRunScroll.width - 40)
                                setup: win.setupModel
                                updateText: win.lockUpdateText
                                onLater: win.lockUpdateOpen = false
                                vpn: Vpn
                                appFontFamily: win.appFontFamily
                            }
                        }

                        // Nothing to show while drive space is prepared: say
                        // so, rather than go blank or claim there is nothing.
                        ColumnLayout {
                            id: preparingEmpty
                            objectName: "preparingEmpty"
                            visible: !win.needsSetup && Engine.state === Engine.Preparing && shown.count === 0
                            anchors.centerIn: parent
                            width: Math.min(340, parent.width - 40)
                            spacing: 12

                            EchoGlyph {
                                Layout.alignment: Qt.AlignHCenter
                                iconSize: 44
                                strokeColor: win.mutedColor
                            }
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Preparing drive space")
                                font.pixelSize: Theme.textSize + 3
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Your transfers will be back when it's done")
                                color: win.mutedColor
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            Rectangle {
                                id: emptyTrack
                                Layout.alignment: Qt.AlignHCenter
                                Layout.preferredWidth: 240
                                Layout.preferredHeight: 3
                                color: Qt.alpha(Theme.accent, 0.25)
                                clip: true

                                Rectangle {
                                    visible: Engine.prepareProgress >= 0
                                    height: parent.height
                                    width: parent.width * Format.clamp01(Engine.prepareProgress)
                                    color: Theme.accent
                                }
                                // How far along isn't known: a short piece that
                                // sweeps, never one that reads as a share done.
                                Rectangle {
                                    id: emptySweep
                                    visible: Engine.prepareProgress < 0
                                    height: parent.height
                                    width: 60
                                    x: (parent.width - width) / 2
                                    color: Theme.accent

                                    SequentialAnimation on x {
                                        running: preparingEmpty.visible && emptySweep.visible && !Theme.reducedMotion && win.visible
                                        loops: Animation.Infinite
                                        NumberAnimation { from: -emptySweep.width; to: emptyTrack.width; duration: 1400; easing.type: Easing.InOutSine }
                                    }
                                }
                            }
                            EchoButton {
                                Layout.alignment: Qt.AlignHCenter
                                visible: Torrents.count > 0
                                bordered: true
                                text: qsTr("Show all")
                                onClicked: {
                                    shown.filter = TorrentFilter.All
                                    searchField.text = ""
                                }
                            }
                        }

                        // Ready but no torrents
                        ColumnLayout {
                            visible: !win.needsSetup && Torrents.count === 0 && (Engine.state === Engine.Ready || Engine.state === Engine.Starting)
                            anchors.centerIn: parent
                            width: Math.min(340, parent.width - 40)
                            spacing: 12

                            EchoGlyph {
                                Layout.alignment: Qt.AlignHCenter
                                iconSize: 48
                                strokeColor: win.mutedColor
                            }
                            Label {
                                Layout.fillWidth: true
                                // Still starting, the list isn't known yet.
                                text: Engine.state === Engine.Starting && Engine.stateText.length > 0
                                      ? Engine.stateText : qsTr("No transfers")
                                font.pixelSize: Theme.textSize + 3
                                font.weight: Font.DemiBold
                                horizontalAlignment: Text.AlignHCenter
                            }
                            Label {
                                Layout.fillWidth: true
                                text: qsTr("Drop a .torrent file here or paste a magnet link")
                                color: win.mutedColor
                                horizontalAlignment: Text.AlignHCenter
                                wrapMode: Text.Wrap
                            }
                            AccentButton {
                                Layout.alignment: Qt.AlignHCenter
                                text: qsTr("+ Add Torrent")
                                onClicked: addDialog.open()
                            }
                        }

                        // Filter matched nothing
                        ColumnLayout {
                            visible: !win.needsSetup && Torrents.count > 0 && shown.count === 0 && Engine.state !== Engine.Preparing
                            anchors.centerIn: parent
                            width: Math.min(320, parent.width - 40)
                            spacing: 10

                            Label {
                                Layout.fillWidth: true
                                text: qsTr("No matching transfers")
                                color: win.mutedColor
                                font.pixelSize: Theme.textSize + 1
                                horizontalAlignment: Text.AlignHCenter
                            }
                            EchoButton {
                                Layout.alignment: Qt.AlignHCenter
                                bordered: true
                                text: qsTr("Clear Filter")
                                onClicked: {
                                    shown.filter = TorrentFilter.All
                                    searchField.text = ""
                                }
                            }
                        }

                        // Main transfer list
                        ListView {
                            id: list
                            objectName: "list"
                            anchors.fill: parent
                            topMargin: 8
                            bottomMargin: 8
                            spacing: 4
                            visible: !win.needsSetup && shown.count > 0
                            clip: true
                            model: shown

                            add: Transition {
                                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: win.motionMs(160); easing.type: Easing.OutCubic }
                            }
                            remove: Transition {
                                NumberAnimation { property: "opacity"; to: 0; duration: win.motionMs(160); easing.type: Easing.OutCubic }
                            }

                            ScrollBar.vertical: ScrollBar { policy: ScrollBar.AsNeeded }

                            delegate: TorrentRow {
                                id: entry
                                required property int index
                                selected: win.selectedHash === entry.model.hash
                                rightToLeft: win.rightToLeft
                                gutter: win.gutter
                                maxWidth: win.contentMaxWidth
                                appFontFamily: win.appFontFamily
                                heldBack: win.vpnDown || Engine.vpnBlocked
                                cutOff: win.engineCutOff
                                filmsEnabled: win.filmsEnabled
                                selectionColor: win.selectionColor
                                hoverColor: win.hoverColor
                                borderColor: win.borderColor
                                motion110: win.motionMs(110)
                                motion180: win.motionMs(180)

                                onClicked: function(h) {
                                    list.forceActiveFocus() // out of the filter
                                    list.currentIndex = entry.index
                                    win.selectedHash = h
                                }
                                onDoubleClicked: function(h) {
                                    list.currentIndex = entry.index
                                    win.selectedHash = h
                                    win.inspectorOpen = true
                                }
                                onInspectRequested: function(h) {
                                    list.currentIndex = entry.index
                                    win.selectedHash = h
                                    win.inspectorOpen = true
                                }
                                onMoveRequested: function(h, n) {
                                    moveDialog.torrentHash = h
                                    moveDialog.torrentName = n
                                    moveDialog.open()
                                }
                                onRemoveRequested: function(h, n) {
                                    removeDialog.torrentHash = h
                                    removeDialog.torrentName = n
                                    removeDialog.open()
                                }
                                onCopyMagnetRequested: function(m) {
                                    win.copyText(m)
                                }
                            }
                        }
                    }

                    // Docked Inspector (wide windows)
                    InspectorDrawer {
                        visible: win.inspectorOpen && win.isWideForDock
                        Layout.preferredWidth: 320
                        Layout.fillHeight: true
                        selectedHash: win.selectedHash
                        selectedFinished: win.selectedMovable
                        selectedPending: win.selectedPending
                        filmsEnabled: win.filmsEnabled
                        rightToLeft: win.rightToLeft
                        surfaceColor: win.surfaceColor
                        borderColor: win.borderColor
                        onCloseRequested: win.inspectorOpen = false
                    }
                }

                // Overlay Inspector (narrow windows)
                Rectangle {
                    visible: win.inspectorOpen && !win.isWideForDock
                    anchors.fill: parent
                    color: ColorUtil.scrimColor(Theme.background, Theme.foreground, Theme.colors.darker_background, Theme.light)
                    z: 20

                    MouseArea {
                        anchors.fill: parent
                        onClicked: win.inspectorOpen = false
                    }
                }

                InspectorDrawer {
                    visible: win.inspectorOpen && !win.isWideForDock
                    width: Math.min(330, parent.width - 40)
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.right: win.rightToLeft ? undefined : parent.right
                    anchors.left: win.rightToLeft ? parent.left : undefined
                    z: 21
                    selectedHash: win.selectedHash
                    selectedFinished: win.selectedMovable
                        selectedPending: win.selectedPending
                    filmsEnabled: win.filmsEnabled
                    rightToLeft: win.rightToLeft
                    surfaceColor: Theme.background
                    borderColor: win.borderColor
                    onCloseRequested: win.inspectorOpen = false
                }
            }

            // Zone 5: Quiet Footer (single continuous Theme.background canvas)
            Item {
                z: 2
                Layout.fillWidth: true
                implicitHeight: Math.max(36, statusBarRow.implicitHeight + 8)

                Rectangle {
                    height: 1
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    color: win.borderColor
                }

                RowLayout {
                    id: statusBarRow
                    anchors.top: parent.top
                    anchors.bottom: parent.bottom
                    anchors.horizontalCenter: parent.horizontalCenter
                    width: Math.max(0, Math.min(parent.width, win.contentMaxWidth) - 2 * win.gutter)
                    spacing: 12

                    Label {
                        objectName: "stateText"
                        text: Engine.stateText
                        textFormat: Text.PlainText
                        visible: false
                    }

                    Label {
                        visible: !win.tight
                        text: qsTr("%Ln transfers", "", Torrents.count)
                        font.pixelSize: Math.max(10, Theme.textSize - 2)
                        color: win.mutedColor
                    }

                    Button {
                        id: slowBtn
                        objectName: "slow"
                        Accessible.role: Accessible.Button
                        Accessible.name: Engine.altSpeed ? qsTr("Slow speed limits are on") : qsTr("Turn on slow speed limits")
                        Accessible.checkable: true
                        Accessible.checked: Engine.altSpeed
                        readonly property color slowBgColor: Engine.altSpeed
                            ? ColorUtil.mix(Theme.background, Theme.accent, 0.18)
                            : ColorUtil.mix(Theme.background, Theme.foreground, Theme.light ? 0.05 : 0.06)
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        flat: true
                        enabled: !win.engineDown
                        opacity: slowBtn.enabled ? 1 : 0.4
                        implicitHeight: Math.max(28, Theme.textSize + 12)
                        implicitWidth: slowLabel.implicitWidth + 18
                        padding: 0
                        topPadding: 0
                        bottomPadding: 0
                        leftPadding: 0
                        rightPadding: 0
                        EchoToolTip {
                            visible: slowBtn.hovered
                            text: Engine.altSpeed ? qsTr("Slow speed limits are on") : qsTr("Turn on slow speed limits")
                        }
                        onClicked: Engine.altSpeed = !Engine.altSpeed
                        background: Rectangle {
                            radius: win.rChip
                            color: Engine.altSpeed
                                   ? Qt.alpha(Theme.accent, 0.18)
                                   : (slowBtn.hovered ? win.hoverColor : "transparent")
                            border.color: Engine.altSpeed ? Theme.accent : win.borderColor
                            border.width: 1

                            FocusRing { visible: slowBtn.visualFocus }
                        }
                        contentItem: Label {
                            id: slowLabel
                            text: Engine.altSpeed ? qsTr("Slow on") : qsTr("Slow")
                            font.pixelSize: Math.max(10, Theme.textSize - 2)
                            font.weight: Engine.altSpeed ? Font.DemiBold : Font.Normal
                            color: Engine.altSpeed || slowBtn.hovered
                                   ? Theme.foreground
                                   : ColorUtil.mutedOn(Theme.foreground, slowBtn.slowBgColor, 4.8)
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                    }

                    Button {
                        id: updatesBtn
                        Accessible.name: qsTr("Updates")
                        objectName: "updatesButton"
                        visible: updatesBridge.available
                        readonly property bool hasNotice: updatesBridge.state === "available"
                                                          || updatesBridge.state === "ready"
                                                          || updatesBridge.state === "failed"
                        topInset: 0
                        bottomInset: 0
                        leftInset: 0
                        rightInset: 0
                        flat: true
                        implicitHeight: Math.max(28, Theme.textSize + 12)
                        implicitWidth: updatesBtnRow.implicitWidth + 16
                        padding: 0
                        topPadding: 0
                        bottomPadding: 0
                        leftPadding: 0
                        rightPadding: 0
                        onClicked: {
                            if (updatesPopover.visible)
                                updatesPopover.close()
                            else
                                updatesPopover.open()
                        }
                        background: Rectangle {
                            radius: win.rChip
                            color: updatesBtn.hovered || updatesPopover.visible ? win.hoverColor : "transparent"
                            border.color: updatesPopover.visible ? Theme.accent : win.borderColor
                            border.width: 1

                            FocusRing { visible: updatesBtn.visualFocus }
                        }
                        contentItem: Item {
                            Row {
                                id: updatesBtnRow
                                anchors.centerIn: parent
                                spacing: 5
                                Rectangle {
                                    visible: updatesBtn.hasNotice
                                    anchors.verticalCenter: parent.verticalCenter
                                    width: 6
                                    height: 6
                                    radius: 3
                                    color: updatesBridge.state === "failed" ? win.errorColor : Theme.accent
                                }
                                Label {
                                    anchors.verticalCenter: parent.verticalCenter
                                    text: qsTr("Updates")
                                    font.pixelSize: Math.max(10, Theme.textSize - 2)
                                    color: updatesBtn.hovered || updatesPopover.visible
                                           ? Theme.foreground
                                           : win.mutedColor
                                }
                            }
                        }
                    }

                    // Takes the room that's left, and gives way first.
                    Label {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        clip: true // never over the speeds
                        opacity: width < Theme.textSize * 5 ? 0 : 1 // "4…" says nothing
                        // With the engine down the free space isn't known.
                        readonly property bool known: (!Engine.driveMounted && Engine.driveName !== "")
                                                      || (Engine.driveMounted && (Engine.freeBytes > 0 || !win.engineDown))
                        text: !known ? ""
                              : !Engine.driveMounted ? qsTr("%1 isn't connected").arg(Engine.driveName)
                              : (win.compact || !Engine.driveRemovable || Engine.driveName.length === 0) ? qsTr("%1 free").arg(Format.formatBytes(Engine.freeBytes))
                              : qsTr("%1: %2 free").arg(Engine.driveName).arg(Format.formatBytes(Engine.freeBytes))
                        textFormat: Text.PlainText
                        font.pixelSize: Math.max(10, Theme.textSize - 2)
                        color: Engine.driveMounted ? win.mutedColor : win.errorColor
                        elide: Text.ElideRight
                    }

                    Label {
                        id: speedsLabel
                        objectName: "footerSpeeds"
                        text: "↓ " + Format.formatRate(Engine.downRate) + "  ↑ " + Format.formatRate(Engine.upRate)
                        textFormat: Text.PlainText
                        font.family: win.appFontFamily
                        font.pixelSize: Math.max(10, Theme.textSize - 2)
                        color: Theme.foreground
                    }
                }
            }
        }

        // Floating Toast Banner
        Rectangle {
            id: toastPill
            visible: win.toastMessage.length > 0
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 42
            z: 50
            width: Math.min(parent.width - 40, toastLabel.implicitWidth + 28)
            implicitHeight: toastLabel.implicitHeight + 14
            radius: win.rRow
            color: win.toastOk ? win.surfaceColor : Qt.alpha(win.errorColor, 0.94)
            border.color: win.toastOk ? win.borderColor : win.errorColor
            border.width: 1

            Label {
                id: toastLabel
                objectName: "toast"
                anchors.centerIn: parent
                width: Math.min(parent.width - 24, implicitWidth)
                text: win.toastMessage
                textFormat: Text.PlainText
                color: win.toastOk ? Theme.foreground : win.errorTextColor
                font.pixelSize: Math.max(10, Theme.textSize - 1)
                wrapMode: Text.Wrap
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }
}
