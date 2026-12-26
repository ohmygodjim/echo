.pragma library

function clamp01(v) {
    var n = Number(v)
    if (isNaN(n) || n <= 0)
        return 0
    if (n >= 1)
        return 1
    return n
}

function formatBytes(bytes) {
    var n = Number(bytes)
    if (isNaN(n) || n <= 0)
        return "0 B"
    var units = ["B", "KB", "MB", "GB", "TB", "PB"]
    var i = 0
    while (n >= 1024 && i < units.length - 1) {
        n /= 1024
        i++
    }
    if (i === 0)
        return Math.round(n) + " " + units[i]
    return (n >= 100 ? n.toFixed(0) : n.toFixed(1)) + " " + units[i]
}

function formatRate(bps) {
    var n = Number(bps)
    if (isNaN(n) || n <= 0)
        return "0 KB/s"
    return formatBytes(n) + "/s"
}

function formatEta(seconds) {
    var s = Math.floor(Number(seconds))
    if (isNaN(s) || s < 0)
        return ""
    if (s < 60)
        return s + "s"
    var m = Math.floor(s / 60)
    if (m < 60)
        return m + "m " + (s % 60) + "s"
    var h = Math.floor(m / 60)
    if (h < 48)
        return h + "h " + (m % 60) + "m"
    var d = Math.floor(h / 24)
    return d + "d " + (h % 24) + "h"
}

function pad2(n) {
    return n < 10 ? "0" + n : String(n)
}

function formatDate(val) {
    if (!val)
        return "—"
    var d
    if (val instanceof Date) {
        d = val
    } else if (typeof val === "number") {
        d = new Date(val < 1e12 ? val * 1000 : val)
    } else {
        d = new Date(val)
    }
    if (isNaN(d.getTime()))
        return String(val)
    return d.getFullYear() + "-" + pad2(d.getMonth() + 1) + "-" + pad2(d.getDate())
           + " " + pad2(d.getHours()) + ":" + pad2(d.getMinutes())
}
