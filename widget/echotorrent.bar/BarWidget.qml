pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

BarWidget {
  id: root
  moduleName: "echotorrent.bar"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  readonly property string echoBin: Quickshell.env("ECHO_APP_BIN") || "echo-torrent"

  // State from `echo-torrent status --json`
  property bool popupOpen: false
  property string engineStatus: "stopped"
  property string vpnStatus: "connected"
  property bool driveMounted: true
  property bool driveReturned: false
  property bool driveRemovable: false
  property bool ejecting: false
  // What an eject said when it worked; its failures show as errors.
  property string actionNotice: ""
  property string driveName: ""
  // Only what the app verified from the engine's sockets counts as a lock.
  property bool vpnLocked: false
  property bool vpnExposed: false
  property bool vpnBlocked: false
  // Why the last pause or resume was refused.
  property string actionError: ""
  property real downRate: 0
  property real upRate: 0
  property int activeCount: 0
  property var torrents: []
  property string engineText: ""
  // A command that can't be started never reports an exit.
  property bool commandExited: false
  property bool commandMissing: false
  property string statusStdout: ""

  // Keyboard navigation cursor (-1 = none, 0..N-1 = torrent row)
  property int cursorIndex: -1

  Commons.Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  // Theme-derived surface & semantic colours (light- and dark-theme safe)
  readonly property color popupText: Commons.Color.popups.text
  readonly property color surfaceFaint: Qt.alpha(popupText, 0.06)
  readonly property color trackColor: Qt.alpha(popupText, 0.12)
  readonly property color borderSubtle: Qt.alpha(popupText, 0.10)
  readonly property color errorColor: readable(Commons.Color.urgent, Commons.Color.popups.background)
  readonly property color warningColor: Commons.Color.warning
  readonly property color successColor: readable(themeGreen, Commons.Color.popups.background)
  // The shell's Color has no green, so read the theme's own, as the app does.
  property color themeGreen: "#4ade80"
  function greenOf(colors) {
    for (const key of ["green", "color2"]) {
      const found = String(colors || "").match(new RegExp("^\\s*" + key + "\\s*=\\s*([\"']?)(#[0-9a-fA-F]{6})\\1\\s*(#.*)?$", "m"))
      if (found) return found[2]
    }
    return "#4ade80"
  }
  FileView {
    id: themeColors
    path: Quickshell.env("HOME") + "/.local/state/omarchy/current/theme/colors.toml"
    watchChanges: true
    printErrors: false
    onFileChanged: reload()
    onLoaded: root.themeGreen = root.greenOf(text())
    onLoadFailed: root.themeGreen = "#4ade80"
  }
  // A theme switch swaps the whole folder, and the shell is told the new
  // colours rather than watching for them: read again when they change.
  Connections {
    target: Commons.Color
    function onForegroundChanged() { themeColors.reload() }
    function onBackgroundChanged() { themeColors.reload() }
    function onAccentChanged() { themeColors.reload() }
  }
  // Quiet text stays at 4.5:1 on light themes too, where a fixed fade can't.
  readonly property color mutedText: {
    const background = Commons.Color.popups.background
    for (let share = 0.62; share < 1; share += 0.02) {
      const candidate = mix(background, popupText, share)
      if (contrast(candidate, background) >= 4.8) return candidate
    }
    return popupText
  }

  function mix(a, b, share) {
    return Qt.rgba(a.r + (b.r - a.r) * share, a.g + (b.g - a.g) * share, a.b + (b.b - a.b) * share, 1)
  }

  function contrast(a, b) {
    function luminance(c) {
      function channel(v) { return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4) }
      return 0.2126 * channel(c.r) + 0.7152 * channel(c.g) + 0.0722 * channel(c.b)
    }
    const x = luminance(a)
    const y = luminance(b)
    return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05)
  }

  // A status colour, moved toward the text colour until it reads on a surface.
  function readable(token, surface) {
    for (let share = 0; share < 1; share += 0.05) {
      const candidate = mix(token, popupText, share)
      if (contrast(candidate, surface) >= 4.6) return candidate
    }
    return popupText
  }
  readonly property real chipRadius: Math.min(Style.space(4), Style.cornerRadius)
  readonly property real barRadius: Math.min(2, Style.cornerRadius)

  // Derived flags
  readonly property bool hasTorrents: torrents && torrents.length > 0
  readonly property bool engineRunning: engineStatus === "starting" || engineStatus === "ready" || engineStatus === "preparing"
  readonly property bool vpnDown: vpnStatus === "disconnected" || vpnBlocked
  // Held back with the VPN on: the engine has to be restarted to use it.
  readonly property bool cutOff: vpnBlocked && vpnStatus !== "disconnected"
  readonly property bool driveMissing: !driveMounted
  // Stopping is possible whenever there is an engine, even one that hangs.
  readonly property bool engineThere: engineStatus !== "stopped"
  readonly property bool vpnUnverified: engineStatus === "ready" && !vpnDown && !vpnLocked && !vpnExposed
  readonly property string driveLabel: plain(driveName) || strings.t("drive.generic")

  readonly property int downloadingCount: {
    let count = 0
    for (let i = 0; i < torrents.length; i++) {
      if (torrents[i].state === "downloading") count++
    }
    return count
  }

  readonly property var activePreparingTorrent: {
    for (let i = 0; i < torrents.length; i++) {
      const t = torrents[i]
      if (t.state === "preparing" && !(Number(t.prepareAhead) >= 1)) return t
    }
    for (let i = 0; i < torrents.length; i++) {
      if (torrents[i].state === "preparing") return torrents[i]
    }
    return null
  }

  readonly property int activePreparingPct: {
    const t = activePreparingTorrent
    if (!t) return 0
    const total = Number(t.prepareTotal) || 0
    const done = Number(t.preparedBytes) || 0
    if (total > 0) return Math.floor(Math.max(0, Math.min(1, done / total)) * 100)
    return Math.floor(Math.max(0, Math.min(1, Number(t.progress) || 0)) * 100)
  }

  readonly property bool anyPreparing: {
    if (engineStatus === "preparing") return true
    for (let i = 0; i < torrents.length; i++) {
      if (torrents[i].state === "preparing") return true
    }
    return false
  }

  // What waits for the engine isn't in it yet, so it can't be paused or resumed.
  readonly property bool anyActiveTransfer: {
    for (let i = 0; i < torrents.length; i++) {
      const st = torrents[i].state
      if (torrents[i].pending === true) continue
      if (st === "downloading" || st === "preparing" || st === "checking" || st === "queued" || st === "seeding") return true
    }
    return false
  }

  readonly property bool anyResumable: {
    for (let i = 0; i < torrents.length; i++) {
      if (torrents[i].pending === true) continue
      if (torrents[i].state === "paused" || torrents[i].state === "error") return true
    }
    return false
  }

  readonly property var singleDownloadingTorrent: {
    let found = null
    for (let i = 0; i < torrents.length; i++) {
      if (torrents[i].state === "downloading") {
        if (found !== null) return null
        found = torrents[i]
      }
    }
    return found
  }

  // Strictly monochrome bar presentation
  readonly property real glyphOpacity: {
    if (vpnExposed || driveMissing || (vpnDown && hasTorrents)) return 1.0
    if (downloadingCount > 0 || anyPreparing) return 1.0
    if (engineRunning && upRate >= 10240) return 0.65
    return 0.45
  }

  // While nothing is coming down (a magnet still waiting for its file list
  // counts as downloading), the space being set up is the thing to report.
  readonly property string barLabel: {
    if (vpnExposed) return strings.t("label.vpn")
    if (driveMissing) return strings.t("label.drive")
    if (vpnDown && hasTorrents) return strings.t("label.vpn")
    if (!engineRunning) return ""
    if (anyPreparing && downRate <= 0) {
      return activePreparingPct > 0
        ? strings.t("label.preparingPct").arg(activePreparingPct)
        : strings.t("label.preparing")
    }
    if (downloadingCount > 0) {
      const dl = "\u2193 " + formatCompactRate(downRate)
      if (singleDownloadingTorrent !== null) {
        const pct = Math.floor(Math.max(0, Math.min(1, Number(singleDownloadingTorrent.progress) || 0)) * 100)
        return dl + " \u00B7 " + pct + "%"
      }
      return dl
    }
    if (upRate >= 10240) return "\u2191 " + formatCompactRate(upRate)
    return ""
  }

  readonly property string heroMeta: {
    if (vpnExposed) return strings.t("meta.exposed")
    if (cutOff) return strings.t("meta.restartNeeded")
    if (vpnDown) return strings.t(vpnLocked || vpnBlocked ? "meta.vpnOffBlocked" : "meta.vpnOff")
    if (driveMissing) return strings.t("meta.driveMissing")
    if (!engineRunning) return strings.t("meta.engineStopped")
    if (anyPreparing && downRate <= 0) {
      return activePreparingPct > 0
        ? strings.t("meta.preparing") + " \u00B7 " + activePreparingPct + "%"
        : strings.t("meta.preparing")
    }
    const statusPart = strings.t(vpnLocked ? "meta.vpnLocked" : "meta.vpnChecking")
    if (downloadingCount > 0) {
      const rates = "\u2193 " + formatRate(downRate) + (upRate >= 10240 ? "  \u2191 " + formatRate(upRate) : "")
      return statusPart + " \u00B7 " + rates
    }
    if (upRate >= 10240) return statusPart + " \u00B7 \u2191 " + formatRate(upRate)
    if (!hasTorrents) return statusPart + " \u00B7 " + strings.t("meta.idle")
    return statusPart
  }

  readonly property string computedTooltip: {
    if (commandMissing) return strings.t("tooltip.missing")
    if (vpnExposed) return strings.t("tooltip.exposed")
    if (driveMissing) return strings.t("tooltip.driveMissing").arg(driveLabel)
    if (cutOff && hasTorrents) return strings.t("tooltip.restartNeeded")
    if (vpnDown && hasTorrents) return strings.t(vpnLocked || vpnBlocked ? "tooltip.vpnBlocked" : "tooltip.vpnDown")
    if (!engineRunning) return strings.t("tooltip.engineStopped")
    if (downloadingCount > 0 && !(anyPreparing && downRate <= 0)) return strings.t("tooltip.downloading").arg(formatRate(downRate))
    if (anyPreparing) return strings.t("tooltip.preparing").arg(driveLabel)
    if (upRate >= 10240) return strings.t("tooltip.seeding").arg(formatRate(upRate))
    return strings.t("tooltip.idle")
  }

  readonly property real openPanelIndicatorWidth: !vertical && barLabel !== ""
    ? button.paintedContentWidth
    : 0

  function close() {
    popupOpen = false
  }

  // For text handed to a tooltip whose format the widget can't set.
  function plain(value) {
    return String(value || "").slice(0, 60).replace(/</g, "\u2039").replace(/>/g, "\u203a")
  }

  function formatCompactRate(bytesPerSec) {
    const b = Number(bytesPerSec) || 0
    if (b >= 1048576) return (b / 1048576).toFixed(1) + "M"
    if (b >= 1024) return Math.round(b / 1024) + "K"
    return "0K"
  }

  function formatRate(bytesPerSec) {
    const b = Number(bytesPerSec) || 0
    if (b >= 1048576) return (b / 1048576).toFixed(1) + " MB/s"
    if (b >= 1024) return Math.round(b / 1024) + " KB/s"
    return "0 KB/s"
  }

  function formatEta(seconds) {
    const s = Math.round(Number(seconds) || -1)
    if (s <= 0) return ""
    if (s < 60) return s + "s"
    const mins = Math.floor(s / 60)
    if (mins < 60) return mins + "m"
    const hrs = Math.floor(mins / 60)
    const rem = mins % 60
    return hrs + "h " + rem + "m"
  }

  function prepareProgress(item) {
    const total = Number(item.prepareTotal) || 0
    const done = Number(item.preparedBytes) || 0
    if (total > 0) return Math.max(0, Math.min(1, done / total))
    return Math.max(0, Math.min(1, Number(item.progress) || 0))
  }

  function torrentMeta(item) {
    const st = item.state || ""
    const pct = Math.floor(Math.max(0, Math.min(1, Number(item.progress) || 0)) * 100)
    if (item.pending === true)
      return strings.t(engineStatus === "ready" && driveMounted && !vpnLocked ? "state.waitingVpn" : "state.waitingEngine")
    if (st === "preparing") {
      const ahead = Math.round(Number(item.prepareAhead) || 0)
      if (ahead >= 1) return strings.t("state.preparingQueue").arg(ahead)
      const pPct = Math.floor(prepareProgress(item) * 100)
      const rawEta = item.prepareEta !== undefined ? Number(item.prepareEta) : Number(item.eta)
      const etaText = formatEta(rawEta)
      if (pPct > 0) {
        const base = strings.t("state.preparingPct").arg(pPct)
        return etaText !== "" ? base + " \u00B7 ~" + etaText : base
      }
      return strings.t("state.preparing").arg(driveLabel)
    }
    if (st === "error") return item.error ? String(item.error) : strings.t("state.error")
    if (st === "paused") {
      if (item.error) return strings.t("state.paused") + " \u00B7 " + pct + "% \u00B7 " + String(item.error)
      return strings.t("state.paused") + " \u00B7 " + pct + "%"
    }
    // The same hold the window's rows show: nothing moves without the VPN.
    if (vpnDown && (st === "downloading" || st === "seeding")) {
      const held = strings.t(cutOff ? "state.waitingEngine" : "state.heldVpn")
      return st === "seeding" ? held : held + " \u00B7 " + pct + "%"
    }
    if (st === "seeding") return strings.t("state.seeding") + " \u00B7 \u2191 " + formatRate(item.up)
    const parts = [pct + "%", "\u2193 " + formatRate(item.down)]
    const etaText = formatEta(item.eta)
    if (etaText !== "") parts.push(etaText)
    return parts.join(" \u00B7 ")
  }

  function refresh() {
    if (statusProc.running) return
    commandExited = false
    statusStdout = ""
    statusProc.command = [echoBin, "status", "--json"]
    statusProc.running = true
  }

  function runAction(args) {
    if (actionProc.running) return
    actionError = ""
    actionNotice = ""
    actionStderr.lastText = ""
    actionProc.command = [echoBin].concat(args)
    actionProc.running = true
  }

  // Detached: the window must not be a child that a shell reload takes down.
  function openEcho() {
    Quickshell.execDetached([echoBin, "open"])
  }

  function validHash(hash) {
    return /^([0-9a-f]{40}|[0-9a-f]{64})$/.test(hash)
  }

  function toggleRowAt(index) {
    if (index < 0 || index >= torrents.length) return
    const item = torrents[index]
    if (!item || item.pending === true || !engineThere) return
    const st = item.state || ""
    const resumable = st === "paused" || st === "error" || st === "queued"
    if (vpnDown) return
    if (resumable && (vpnExposed || driveMissing)) return
    const h = String(item.hash || "")
    if (!validHash(h)) return
    runAction([resumable ? "resume" : "pause", h])
  }

  // The drive's return is worth saying for a little while, and ends what was
  // said about unplugging it.
  function setDriveMounted(mounted) {
    if (!mounted) {
      root.driveReturned = false
    } else if (!root.driveMounted) {
      root.driveReturned = true
      root.actionNotice = ""
      returnedTimer.restart()
    }
    root.driveMounted = mounted
  }

  function reset() {
    engineStatus = "stopped"
    engineText = ""
    vpnStatus = "connected"
    driveMounted = true
    driveReturned = false
    actionNotice = ""
    driveRemovable = false
    ejecting = false
    driveName = ""
    vpnLocked = false
    vpnExposed = false
    vpnBlocked = false
    downRate = 0
    upRate = 0
    activeCount = 0
    torrents = []
    cursorIndex = -1
  }

  onPopupOpenChanged: {
    if (popupOpen) {
      cursorIndex = -1
      refresh()
      Qt.callLater(function() { navKeys.forceActiveFocus() })
    } else {
      actionError = ""
      actionNotice = ""
    }
  }

  Component.onCompleted: refresh()

  Process {
    id: statusProc
    stdout: StdioCollector {
      onStreamFinished: root.statusStdout = text
    }
    onRunningChanged: {
      if (running) return
      Qt.callLater(function() {
        if (statusProc.running || root.commandExited) return
        root.commandMissing = true
        root.reset()
      })
    }
    onExited: function(exitCode) {
      root.commandExited = true
      root.commandMissing = false
      if (exitCode !== 0 || !root.statusStdout) {
        root.reset()
        return
      }
      try {
        const parsed = JSON.parse(root.statusStdout)
        const vpn = parsed.vpn || {}
        root.engineStatus = typeof parsed.engine === "string" ? parsed.engine : "stopped"
        root.engineText = typeof parsed.engineText === "string" ? parsed.engineText.slice(0, 200) : ""
        root.vpnStatus = vpn.connected === false ? "disconnected" : "connected"
        // The status says only whether the drive is there; its return is the
        // change, and is worth saying for a little while.
        root.setDriveMounted(parsed.driveMounted !== false)
        root.driveRemovable = parsed.driveRemovable === true
        root.ejecting = parsed.ejecting === true
        root.driveName = typeof parsed.driveName === "string" ? parsed.driveName.slice(0, 60) : ""
        root.vpnLocked = vpn.locked === true
        root.vpnExposed = vpn.exposed === true
        root.vpnBlocked = vpn.blocked === true
        root.downRate = Number(parsed.down) || 0
        root.upRate = Number(parsed.up) || 0
        root.activeCount = Number(parsed.active) || 0
        // A new array rebuilds the list: keep the reader's place in it.
        const scrolled = torrentList.contentY
        root.torrents = Array.isArray(parsed.torrents) ? parsed.torrents.slice(0, 100) : []
        if (root.cursorIndex >= root.torrents.length) root.cursorIndex = root.torrents.length - 1
        torrentList.forceLayout()
        torrentList.contentY = Math.max(0, Math.min(scrolled, torrentList.contentHeight - torrentList.height))
      } catch (e) {
        root.reset()
      }
    }
  }

  Process {
    id: actionProc
    stdout: StdioCollector {
      onStreamFinished: {
        if (actionProc.command[1] === "eject") root.actionNotice = text.trim().split("\n")[0].slice(0, 200)
      }
    }
    stderr: StdioCollector {
      id: actionStderr
      property string lastText: ""
      onStreamFinished: {
        lastText = text
        root.actionError = text.trim().split("\n")[0].slice(0, 200)
      }
    }
    onExited: function(exitCode) {
      if (exitCode === 0) root.actionError = ""
      root.refresh()
    }
  }

  Timer {
    id: returnedTimer
    interval: 20000
    onTriggered: root.driveReturned = false
  }

  Timer {
    id: pollTimer
    interval: (root.popupOpen || root.downloadingCount > 0 || root.anyPreparing) ? 2000 : 15000
    repeat: true
    running: true
    onTriggered: root.refresh()
  }

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: ""
    labelText: root.vertical ? "" : root.barLabel
    tooltipText: root.computedTooltip
    // Always monochrome bar ink — never active/brand color in the top bar
    active: false
    useActiveColor: false
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        root.openEcho()
      } else {
        root.popupOpen = !root.popupOpen
      }
    }

    iconComponent: Component {
      EchoGlyph {
        iconSize: Style.bar.iconSize
        strokeColor: button.foreground
        opacity: root.glyphOpacity
        showAlertSlash: root.vpnExposed || root.driveMissing || (root.vpnDown && root.hasTorrents)
        Behavior on opacity {
          NumberAnimation {
            duration: Style.duration(120)
            easing.type: Easing.OutCubic
          }
        }
      }
    }
  }

  PopupCard {
    id: popup
    anchorItem: root
    bar: root.bar
    owner: root
    open: root.popupOpen
    contentWidth: popup.fittedContentWidth(Style.space(340))
    contentHeight: popup.fittedContentHeight(cardColumn.implicitHeight)

    Item {
      id: navKeys
      width: parent.width
      implicitHeight: cardColumn.implicitHeight
      focus: true
      Keys.onPressed: function(event) {
        const k = event.key
        if (k === Qt.Key_Escape) {
          root.close()
          event.accepted = true
        } else if (k === Qt.Key_Down) {
          if (root.hasTorrents) {
            root.cursorIndex = Math.min(root.torrents.length - 1, root.cursorIndex + 1)
            torrentList.positionViewAtIndex(root.cursorIndex, ListView.Contain)
          }
          event.accepted = true
        } else if (k === Qt.Key_Up) {
          if (root.hasTorrents) {
            root.cursorIndex = Math.max(0, root.cursorIndex <= 0 ? 0 : root.cursorIndex - 1)
            torrentList.positionViewAtIndex(root.cursorIndex, ListView.Contain)
          }
          event.accepted = true
        } else if (k === Qt.Key_Return || k === Qt.Key_Enter || k === Qt.Key_Space) {
          if (root.cursorIndex >= 0) {
            root.toggleRowAt(root.cursorIndex)
            event.accepted = true
          }
        }
      }

      Column {
        id: cardColumn
        width: parent.width
        spacing: Style.space(12)

        // ---------- Hero: Dish Return glyph · Echo + uppercase status ----------
        PanelHero {
          width: parent.width
          title: strings.t("title")
          meta: root.heroMeta
          foreground: root.popupText
          fontFamily: Style.font.family
          iconComponent: Component {
            EchoGlyph {
              iconSize: Style.font.display
              strokeColor: root.popupText
              opacity: root.glyphOpacity
              showAlertSlash: root.vpnExposed || root.driveMissing || (root.vpnDown && root.hasTorrents)
            }
          }
        }

        // Contextual alert banner
        Rectangle {
          id: banner
          readonly property bool alarming: root.vpnExposed || root.vpnDown
          width: parent.width
          visible: alarming || root.driveMissing || root.driveReturned || !root.engineRunning || root.anyPreparing || root.commandMissing
          implicitHeight: bannerText.implicitHeight + Style.space(12)
          radius: root.chipRadius
          color: alarming
            ? Qt.alpha(root.errorColor, 0.14)
            : (root.driveMissing ? Qt.alpha(root.warningColor, 0.14) : root.surfaceFaint)
          border.width: 1
          border.color: alarming
            ? Qt.alpha(root.errorColor, 0.35)
            : (root.driveMissing ? Qt.alpha(root.warningColor, 0.35) : root.borderSubtle)

          Text {
            id: bannerText
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.margins: Style.space(8)
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            text: {
              if (root.vpnExposed) return strings.t("banner.exposed")
              if (root.cutOff) return strings.t("banner.restartNeeded")
              if (root.vpnDown) return strings.t(root.vpnLocked || root.vpnBlocked ? "banner.vpnBlocked" : "banner.vpnOff")
              if (root.driveMissing) return strings.t("banner.driveMissing").arg(root.driveLabel)
              if (root.driveReturned) return strings.t("banner.driveReturned").arg(root.driveLabel)
              if (root.commandMissing) return strings.t("banner.missing")
              if (!root.engineRunning) return root.engineText || strings.t("banner.engineStopped")
              return strings.t("banner.preparing").arg(root.driveLabel)
            }
            color: banner.alarming
              ? root.readable(Commons.Color.urgent, root.mix(Commons.Color.popups.background, Commons.Color.urgent, 0.14))
              : (root.driveMissing
                  ? root.readable(root.warningColor, root.mix(Commons.Color.popups.background, root.warningColor, 0.14))
                  : root.popupText)
            font.family: Style.font.family
            font.pixelSize: Style.font.caption
          }
        }

        Text {
          width: parent.width
          visible: root.actionError !== ""
          textFormat: Text.PlainText
          wrapMode: Text.Wrap
          text: root.actionError
          color: root.errorColor
          font.family: Style.font.family
          font.pixelSize: Style.font.caption
        }

        Text {
          width: parent.width
          visible: root.actionNotice !== "" && !root.driveMounted
          textFormat: Text.PlainText
          wrapMode: Text.Wrap
          text: root.actionNotice
          color: root.popupText
          font.family: Style.font.family
          font.pixelSize: Style.font.caption
        }

        // Torrent list or empty state
        Item {
          width: parent.width
          readonly property real pitch: torrentList.count > 0
            ? (torrentList.contentHeight + torrentList.spacing) / torrentList.count : 0
          readonly property int rows: pitch > 0
            ? Math.min(torrentList.count, Math.max(1, Math.floor((Style.space(260) + torrentList.spacing) / pitch))) : 0
          implicitHeight: root.hasTorrents
            ? Math.round(rows * pitch - torrentList.spacing)
            : emptyCol.implicitHeight + Style.space(24)

          Column {
            id: emptyCol
            anchors.centerIn: parent
            spacing: Style.space(6)
            visible: !root.hasTorrents

            Text {
              anchors.horizontalCenter: parent.horizontalCenter
              textFormat: Text.PlainText
              text: strings.t("empty.title")
              color: root.popupText
              font.family: Style.font.family
              font.pixelSize: Style.font.body
              font.bold: true
            }

            Text {
              anchors.horizontalCenter: parent.horizontalCenter
              textFormat: Text.PlainText
              text: strings.t("empty.subtitle")
              color: root.mutedText
              font.family: Style.font.family
              font.pixelSize: Style.font.caption
            }
          }

          ListView {
            id: torrentList
            anchors.fill: parent
            visible: root.hasTorrents
            clip: true
            spacing: Style.space(6)
            model: root.torrents

            delegate: Rectangle {
              id: rowDelegate
              required property var modelData
              required property int index
              width: torrentList.width
              implicitHeight: rowCol.implicitHeight + Style.space(12)
              radius: root.chipRadius

              readonly property bool hot: rowHover.containsMouse || root.cursorIndex === index
              color: hot ? Style.hoverFillFor(root.popupText, Commons.Color.accent) : "transparent"
              Behavior on color { ColorAnimation { duration: Style.duration(120) } }

              readonly property string rowState: modelData.state || ""
              readonly property bool isPaused: rowState === "paused"
              readonly property bool isPending: modelData.pending === true
              readonly property bool isPreparing: rowState === "preparing"
              readonly property bool isError: rowState === "error"
              readonly property bool resumable: isPaused || isError || rowState === "queued"
              readonly property real rowProgress: isPreparing
                ? root.prepareProgress(modelData)
                : Math.max(0, Math.min(1, Number(modelData.progress) || 0))
              readonly property bool determinatePrepare: isPreparing && rowProgress > 0

              MouseArea {
                id: rowHover
                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.NoButton
                onEntered: root.cursorIndex = rowDelegate.index
              }

              Column {
                id: rowCol
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Style.space(6)
                anchors.rightMargin: Style.space(6)
                spacing: Style.space(4)

                RowLayout {
                  width: parent.width
                  spacing: Style.space(6)

                  Text {
                    Layout.fillWidth: true
                    textFormat: Text.PlainText
                    text: String(rowDelegate.modelData.name || "")
                    elide: Text.ElideRight
                    color: root.popupText
                    font.family: Style.font.family
                    font.pixelSize: Style.font.body
                  }

                  PanelActionButton {
                    visible: !rowDelegate.isPending && root.engineThere && !root.vpnDown && !(rowDelegate.resumable && (root.vpnExposed || root.driveMissing))
                    iconText: rowDelegate.resumable ? "\u{F040A}" : "\u{F03E4}"
                    tooltipText: strings.t(rowDelegate.resumable ? "action.resume" : "action.pause")
                    foreground: root.popupText
                    onClicked: {
                      const h = String(rowDelegate.modelData.hash || "")
                      if (!root.validHash(h)) return
                      root.runAction([rowDelegate.resumable ? "resume" : "pause", h])
                    }
                  }
                }

                // 3px progress bar
                Rectangle {
                  id: progressTrack
                  width: parent.width
                  height: 3
                  radius: root.barRadius
                  clip: true
                  color: root.trackColor

                  Rectangle {
                    height: parent.height
                    radius: root.barRadius
                    visible: !rowDelegate.isPreparing || rowDelegate.determinatePrepare
                    width: parent.width * rowDelegate.rowProgress
                    color: rowDelegate.isError
                      ? root.errorColor
                      : (rowDelegate.isPreparing
                          ? root.warningColor
                          : (rowDelegate.rowState === "downloading" && !root.vpnDown
                              ? Commons.Color.accent
                              : (rowDelegate.rowState === "seeding" && !root.vpnDown ? root.successColor : root.popupText)))
                    opacity: (rowDelegate.isPaused || (root.vpnDown && (rowDelegate.rowState === "downloading" || rowDelegate.rowState === "seeding"))) ? 0.45 : 1.0
                    Behavior on width {
                      NumberAnimation {
                        duration: Style.duration(120)
                        easing.type: Easing.OutCubic
                      }
                    }
                  }

                  Rectangle {
                    id: shimmerBar
                    readonly property bool animateShimmer: rowDelegate.isPreparing && !rowDelegate.determinatePrepare && root.popupOpen && Style.duration(900) > 0
                    visible: rowDelegate.isPreparing && !rowDelegate.determinatePrepare
                    height: parent.height
                    width: parent.width * 0.35
                    radius: root.barRadius
                    color: Commons.Color.accent
                    x: (progressTrack.width - width) / 2
                    onAnimateShimmerChanged: if (!animateShimmer) x = (progressTrack.width - width) / 2
                    SequentialAnimation on x {
                      running: shimmerBar.animateShimmer
                      loops: Animation.Infinite
                      NumberAnimation {
                        from: -shimmerBar.width
                        to: progressTrack.width
                        duration: Style.duration(900)
                        easing.type: Easing.InOutSine
                      }
                    }
                  }
                }

                Text {
                  width: parent.width
                  textFormat: Text.PlainText
                  elide: Text.ElideRight
                  text: root.torrentMeta(rowDelegate.modelData)
                  color: rowDelegate.isError ? root.errorColor : root.mutedText
                  font.family: Style.font.family
                  font.pixelSize: Style.font.caption
                }
              }
            }
          }
        }

        // ---------- Footer actions: bordered sibling buttons ----------
        RowLayout {
          width: parent.width
          spacing: Style.space(6)

          Button {
            Layout.fillWidth: true
            visible: root.engineThere && !root.vpnDown && !root.vpnExposed && !root.driveMissing && (root.anyActiveTransfer || root.anyResumable)
            text: root.anyActiveTransfer ? strings.t("action.pauseAll") : strings.t("action.resumeAll")
            foreground: root.popupText
            fontFamily: Style.font.family
            verticalPadding: Style.space(10)
            bordered: true
            onClicked: root.runAction([root.anyActiveTransfer ? "pause-all" : "resume-all"])
          }

          Button {
            Layout.fillWidth: true
            visible: root.driveRemovable
            enabled: !root.ejecting && !actionProc.running
            text: root.ejecting ? strings.t("action.ejecting") : strings.t("action.eject").arg(root.driveLabel)
            foreground: root.popupText
            fontFamily: Style.font.family
            verticalPadding: Style.space(10)
            bordered: true
            onClicked: root.runAction(["eject"])
          }

          Button {
            Layout.fillWidth: true
            text: strings.t("action.openEcho")
            foreground: root.popupText
            fontFamily: Style.font.family
            verticalPadding: Style.space(10)
            bordered: true
            onClicked: root.openEcho()
          }
        }
      }
    }
  }
}
