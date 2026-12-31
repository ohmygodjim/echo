pragma ComponentBehavior: Bound

import QtQuick
import Quickshell
import Quickshell.Io

Item {
    id: root

    visible: false
    width: 0
    height: 0

    // Adapters can override (defaults to "echo-torrent").
    property string cliCommand: Quickshell.env("ECHO_APP_BIN") || "echo-torrent"
    property string language: {
        const envLang = String(Quickshell.env("LC_ALL") || Quickshell.env("LC_MESSAGES") || Quickshell.env("LANG") || "en")
        const shortLang = envLang.split(/[_.-]/)[0].toLowerCase()
        return shortLang || "en"
    }

    // Controlled by the host bar widget when the popup opens/closes.
    property bool popupOpen: false

    // State from `<cliCommand> status --json`
    property string engineStatus: "stopped"
    property string engineText: ""
    property string vpnStatus: "connected"
    property string vpnLockState: ""
    property bool vpnConfigured: true
    property string vpnProvider: ""
    property string vpnInterface: ""
    property bool vpnPendingApply: false
    property bool vpnLocked: false
    property bool vpnExposed: false
    property bool vpnBlocked: false

    property bool driveMounted: true
    property bool driveReturned: false
    property bool driveRemovable: false
    property string driveName: ""

    property string actionError: ""

    property real downRate: 0
    property real upRate: 0
    property int activeCount: 0
    property var torrents: []

    property bool commandExited: false
    property bool commandMissing: false
    property string statusStdout: ""

    property int cursorIndex: -1

    // Translation maps loaded from widget/core/i18n/
    property var enStrings: ({})
    property var langStrings: ({})

    function tr(key) {
        if (langStrings && langStrings[key] !== undefined) return String(langStrings[key])
        if (enStrings && enStrings[key] !== undefined) return String(enStrings[key])
        return String(key)
    }

    function fmt(key, arg1) {
        return tr(key).replace("%1", String(arg1))
    }

    FileView {
        id: enFile
        path: Qt.resolvedUrl("i18n/en.json")
        printErrors: false
        onLoaded: {
            try { root.enStrings = JSON.parse(text()) } catch (e) { root.enStrings = ({}) }
        }
    }

    FileView {
        id: langFile
        path: root.language && root.language !== "en" ? Qt.resolvedUrl("i18n/" + root.language + ".json") : ""
        printErrors: false
        onLoaded: {
            try { root.langStrings = JSON.parse(text()) } catch (e) { root.langStrings = ({}) }
        }
        onLoadFailed: root.langStrings = ({})
    }

    // Derived flags
    readonly property bool hasTorrents: torrents && torrents.length > 0
    readonly property bool engineRunning: engineStatus === "starting" || engineStatus === "ready" || engineStatus === "preparing"
    readonly property bool engineThere: engineStatus !== "stopped"
    readonly property string effectiveLockState: {
        var state = ""
        if (vpnLockState && vpnLockState.length > 0) state = vpnLockState
        else if (!vpnConfigured) state = "none"
        else if (vpnExposed) state = "exposed"
        else if (vpnBlocked || vpnStatus === "disconnected") state = "down"
        else state = vpnLocked ? "on" : "checking"
        if (state === "down" && vpnConfigured && vpnStatus === "connected" && !vpnExposed && engineRunning)
            return "unverified"
        return state
    }
    readonly property bool vpnOn: effectiveLockState === "on" && !vpnExposed
    readonly property bool vpnDown: effectiveLockState !== "unverified" && (vpnStatus === "disconnected" || vpnBlocked || effectiveLockState === "down" || effectiveLockState === "mismatch" || effectiveLockState === "failed")
    readonly property bool cutOff: vpnBlocked && vpnStatus !== "disconnected"
    readonly property bool vpnUnverified: effectiveLockState === "unverified" || (engineStatus === "ready" && vpnConfigured && !vpnPendingApply && !vpnDown && !vpnOn && !vpnExposed && effectiveLockState !== "applying" && effectiveLockState !== "noTraffic")

    // Adaptive SSD hiding: driveRemovable hides the drive-name prefix; driveMounted stays truthful.
    readonly property bool showDriveUi: driveRemovable
    readonly property bool driveMissing: !driveMounted
    readonly property bool showDriveReturned: showDriveUi && driveReturned
    readonly property string driveLabel: showDriveUi ? (plain(driveName) || tr("drive.generic")) : ""
    readonly property string vpnLabel: {
        const raw = plain(vpnProvider)
        if (raw === "wg-quick") return "WireGuard"
        if (raw === "NetworkManager") return tr("vpn.generic")
        return raw || tr("vpn.generic")
    }
    readonly property string vpnUpper: vpnLabel.toUpperCase()

    readonly property bool actionBusy: actionProc.running

    readonly property bool canShowBulkAction: engineThere
        && vpnConfigured
        && !vpnPendingApply
        && !vpnDown
        && !vpnExposed
        && !driveMissing
        && (anyActiveTransfer || anyResumable)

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

    readonly property bool glyphCrossed: !vpnConfigured || vpnPendingApply || vpnExposed || driveMissing || (vpnDown && hasTorrents)

    readonly property real glyphOpacity: {
        if (glyphCrossed) return 1.0
        if (downloadingCount > 0 || anyPreparing) return 1.0
        if (engineRunning && upRate >= 10240) return 0.95
        return 0.85
    }

    readonly property string barLabel: {
        if (!vpnConfigured || vpnPendingApply || vpnExposed) return tr("label.vpn")
        if (driveMissing) return tr("label.drive")
        if (vpnDown && hasTorrents) return tr("label.vpn")
        if (!engineRunning) return ""
        if (downloadingCount > 0) {
            // The engine's progress is single precision (29 of 100 pieces is
            // 0.28999999), so count it in whole millionths, unfinished below all.
            const millionths = function(p) {
                const f = Math.max(0, Math.min(1, Number(p) || 0))
                return f < 1 ? Math.min(999999, Math.round(f * 1000000)) : 1000000
            }
            let hasSizeBytes = false
            for (let i = 0; i < torrents.length; i++) {
                const t = torrents[i]
                if (t.state === "downloading" && t.sizeBytes !== undefined && t.sizeBytes !== null) {
                    hasSizeBytes = true
                    break
                }
            }
            if (hasSizeBytes) {
                let totalSize = 0
                let totalDone = 0
                for (let i = 0; i < torrents.length; i++) {
                    const t = torrents[i]
                    if (t.state !== "downloading") continue
                    const size = Number(t.sizeBytes) || 0
                    if (size <= 0) continue
                    const rawDone = t.doneBytes !== undefined && t.doneBytes !== null
                        ? (Number(t.doneBytes) || 0)
                        : millionths(t.progress) * size / 1000000
                    const done = Math.max(0, Math.min(size, rawDone))
                    totalSize += size
                    totalDone += done
                }
                if (totalSize > 0) {
                    return Math.floor(totalDone * 100 / totalSize) + "%"
                }
                return ""
            }
            let sum = 0
            for (let i = 0; i < torrents.length; i++) {
                const t = torrents[i]
                if (t.state !== "downloading") continue
                sum += millionths(t.progress)
            }
            return Math.floor(sum / downloadingCount / 10000) + "%"
        }
        return ""
    }

    readonly property string heroMeta: {
        if (!vpnConfigured) return tr("meta.vpnNotSet")
        if (effectiveLockState === "applying") return tr("meta.vpnApplying")
        if (effectiveLockState === "unverified") {
            return plain(vpnProvider).length > 0
                ? vpnUpper + " \u00B7 CHECKING"
                : tr("meta.vpnChecking")
        }
        if (effectiveLockState === "mismatch") return tr("meta.vpnMismatch")
        if (effectiveLockState === "failed") return tr("meta.vpnFailed")
        if (effectiveLockState === "noTraffic") return tr("meta.vpnNoTraffic")
        if (vpnPendingApply) return tr("meta.vpnPending")
        if (vpnExposed) return tr("meta.exposed")
        if (cutOff) return tr("meta.restartNeeded")
        if (vpnDown) return fmt(vpnLocked || vpnBlocked ? "meta.vpnOffBlocked" : "meta.vpnOff", vpnUpper)
        if (driveMissing) return tr("meta.driveMissing")
        if (!engineRunning) return tr("meta.engineStopped")
        if (anyPreparing && downRate <= 0) {
            return activePreparingPct > 0
                ? tr("meta.preparing") + " \u00B7 " + activePreparingPct + "%"
                : tr("meta.preparing")
        }
        const statusPart = vpnOn ? fmt("meta.vpnLocked", vpnUpper) : tr("meta.vpnChecking")
        if (downloadingCount > 0) {
            const rates = "\u2193 " + formatRate(downRate) + (upRate >= 10240 ? "  \u2191 " + formatRate(upRate) : "")
            return statusPart + " \u00B7 " + rates
        }
        if (upRate >= 10240) return statusPart + " \u00B7 \u2191 " + formatRate(upRate)
        if (!hasTorrents) return statusPart + " \u00B7 " + tr("meta.idle").toUpperCase()
        return statusPart
    }

    readonly property string computedTooltip: {
        if (commandMissing) return tr("tooltip.missing")
        if (!vpnConfigured) return tr("tooltip.vpnNotSet")
        if (vpnPendingApply) return tr("tooltip.vpnPending")
        if (vpnExposed) return tr("tooltip.exposed")
        if (driveMissing) return fmt("tooltip.driveMissing", driveLabel)
        if (cutOff && hasTorrents) return tr("tooltip.restartNeeded")
        if (vpnDown && hasTorrents) return fmt(vpnLocked || vpnBlocked ? "tooltip.vpnBlocked" : "tooltip.vpnDown", vpnLabel)
        if (!engineRunning) return tr("tooltip.engineStopped")
        if (downloadingCount > 0 && !(anyPreparing && downRate <= 0)) return fmt("tooltip.downloading", formatRate(downRate))
        if (anyPreparing) return showDriveUi ? fmt("tooltip.preparing", driveLabel) : tr("tooltip.preparingPlain")
        if (upRate >= 10240) return fmt("tooltip.seeding", formatRate(upRate))
        return tr("tooltip.idle")
    }

    readonly property bool bannerAlarming: vpnExposed || vpnDown || !vpnConfigured
    readonly property bool bannerWarning: driveMissing || vpnPendingApply
    readonly property bool bannerVisible: bannerAlarming || bannerWarning || showDriveReturned || !engineRunning || anyPreparing || commandMissing

    readonly property string bannerText: {
        if (!vpnConfigured) return tr("banner.vpnNotSet")
        if (effectiveLockState === "applying") return tr("banner.vpnApplying")
        if (effectiveLockState === "mismatch") return tr("banner.vpnMismatch")
        if (effectiveLockState === "failed") return tr("banner.vpnFailed")
        if (effectiveLockState === "noTraffic") return fmt("banner.vpnNoTraffic", vpnLabel)
        if (vpnPendingApply) return tr("banner.vpnPending")
        if (vpnExposed) return tr("banner.exposed")
        if (cutOff) return tr("banner.restartNeeded")
        if (vpnDown) return fmt(vpnLocked || vpnBlocked ? "banner.vpnBlocked" : "banner.vpnOff", vpnLabel)
        if (driveMissing) return fmt("banner.driveMissing", driveLabel)
        if (showDriveReturned) return fmt("banner.driveReturned", driveLabel)
        if (commandMissing) return fmt("banner.missing", cliCommand)
        if (!engineRunning) return engineText || tr("banner.engineStopped")
        return showDriveUi ? fmt("banner.preparing", driveLabel) : tr("banner.preparingPlain")
    }

    // Colour helpers (WCAG contrast)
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

    function readable(fg, bg, minRatio) {
        const target = (minRatio !== undefined && minRatio > 0) ? minRatio : 4.6
        if (contrast(fg, bg) >= target) return fg
        const lum = 0.2126 * bg.r + 0.7152 * bg.g + 0.0722 * bg.b
        const fallback = lum > 0.5 ? Qt.rgba(0.08, 0.08, 0.09, 1) : Qt.rgba(0.95, 0.95, 0.97, 1)
        for (let share = 0.05; share <= 1.0; share += 0.05) {
            const candidate = mix(fg, fallback, share)
            if (contrast(candidate, bg) >= target) return candidate
        }
        return fallback
    }

    // Sanitise text handed to tooltips/plain labels.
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
            return tr(engineStatus === "ready" && driveMounted && !vpnLocked ? "state.waitingVpn" : "state.waitingEngine")
        if (st === "preparing") {
            const ahead = Math.round(Number(item.prepareAhead) || 0)
            if (ahead >= 1) return fmt("state.preparingQueue", ahead)
            const pPct = Math.floor(prepareProgress(item) * 100)
            const rawEta = item.prepareEta !== undefined ? Number(item.prepareEta) : Number(item.eta)
            const etaText = formatEta(rawEta)
            if (pPct > 0) {
                const base = fmt("state.preparingPct", pPct)
                return etaText !== "" ? base + " \u00B7 ~" + etaText : base
            }
            return showDriveUi ? fmt("state.preparing", driveLabel) : tr("state.preparingPlain")
        }
        if (st === "error") return item.error ? String(item.error) : tr("state.error")
        if (st === "paused") {
            if (item.error) return tr("state.paused") + " \u00B7 " + pct + "% \u00B7 " + String(item.error)
            return tr("state.paused") + " \u00B7 " + pct + "%"
        }
        if (vpnDown && (st === "downloading" || st === "seeding")) {
            const held = tr(cutOff ? "state.waitingEngine" : "state.heldVpn")
            return st === "seeding" ? held : held + " \u00B7 " + pct + "%"
        }
        if (st === "seeding") return tr("state.seeding") + " \u00B7 \u2191 " + formatRate(item.up)
        const parts = [pct + "%", "\u2193 " + formatRate(item.down)]
        const etaText = formatEta(item.eta)
        if (etaText !== "") parts.push(etaText)
        return parts.join(" \u00B7 ")
    }

    function validHash(hash) {
        return /^([0-9a-f]{40}|[0-9a-f]{64})$/.test(String(hash || ""))
    }

    function refresh() {
        if (statusProc.running) return
        commandExited = false
        statusStdout = ""
        statusProc.command = [cliCommand, "status", "--json"]
        statusProc.running = true
    }

    function runAction(args) {
        if (actionProc.running) return
        actionError = ""
        actionProc.command = [cliCommand].concat(args)
        actionProc.running = true
    }

    function pause(hash) {
        if (!validHash(hash)) return
        runAction(["pause", String(hash)])
    }

    function resume(hash) {
        if (!validHash(hash)) return
        runAction(["resume", String(hash)])
    }

    function pauseAll() {
        runAction(["pause-all"])
    }

    function resumeAll() {
        runAction(["resume-all"])
    }

    function open() {
        Quickshell.execDetached([cliCommand, "open"])
    }

    function toggleRowAt(index) {
        if (index < 0 || index >= torrents.length) return
        const item = torrents[index]
        if (!item || item.pending === true || !engineThere) return
        const st = item.state || ""
        const resumable = st === "paused" || st === "error" || st === "queued"
        if (vpnDown || !vpnConfigured || vpnPendingApply) return
        if (resumable && (vpnExposed || driveMissing)) return
        const h = String(item.hash || "")
        if (!validHash(h)) return
        runAction([resumable ? "resume" : "pause", h])
    }

    function setDriveMounted(mounted) {
        if (!mounted) {
            root.driveReturned = false
        } else if (!root.driveMounted && root.driveRemovable) {
            root.driveReturned = true
            returnedTimer.restart()
        }
        root.driveMounted = mounted
    }

    function reset() {
        engineStatus = "stopped"
        engineText = ""
        vpnStatus = "connected"
        vpnLockState = ""
        vpnConfigured = true
        vpnProvider = ""
        vpnInterface = ""
        vpnPendingApply = false
        vpnLocked = false
        vpnExposed = false
        vpnBlocked = false
        driveMounted = true
        driveReturned = false
        driveRemovable = false
        driveName = ""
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
        } else {
            actionError = ""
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

                root.vpnConfigured = vpn.configured !== false
                root.vpnLockState = vpn.lockState ? String(vpn.lockState) : ""
                root.vpnProvider = typeof vpn.provider === "string" ? vpn.provider.slice(0, 40) : ""
                root.vpnInterface = typeof vpn.interface === "string" ? vpn.interface.slice(0, 32) : ""
                root.vpnPendingApply = vpn.pendingApply === true
                root.vpnStatus = vpn.connected === false ? "disconnected" : "connected"
                root.vpnLocked = vpn.locked === true
                root.vpnExposed = vpn.exposed === true
                root.vpnBlocked = vpn.blocked === true

                root.driveRemovable = parsed.driveRemovable === true
                root.setDriveMounted(parsed.driveMounted !== false)
                root.driveName = typeof parsed.driveName === "string" ? parsed.driveName.slice(0, 60) : ""

                root.downRate = Number(parsed.down) || 0
                root.upRate = Number(parsed.up) || 0
                root.activeCount = Number(parsed.active) || 0
                root.torrents = Array.isArray(parsed.torrents) ? parsed.torrents.slice(0, 100) : []
                if (root.cursorIndex >= root.torrents.length) root.cursorIndex = root.torrents.length - 1
            } catch (e) {
                root.reset()
            }
        }
    }

    Process {
        id: actionProc
        stderr: StdioCollector {
            onStreamFinished: {
                const msg = text.trim().split("\n")[0].slice(0, 200)
                if (msg !== "") root.actionError = msg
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
        interval: (root.popupOpen || root.downloadingCount > 0 || root.anyPreparing) ? 2000 : 30000
        repeat: true
        running: true
        onTriggered: root.refresh()
    }
}
