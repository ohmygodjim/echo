.pragma library

function clamp01(v) {
    var n = Number(v)
    if (isNaN(n) || n <= 0)
        return 0
    if (n >= 1)
        return 1
    return n
}

function asColor(c) {
    if (c === undefined || c === null)
        return Qt.rgba(0, 0, 0, 0)
    if (typeof c === "string")
        return Qt.color(c)
    if (c.r !== undefined)
        return c
    return Qt.color(String(c))
}

function mix(a, b, t) {
    var ca = asColor(a)
    var cb = asColor(b)
    var k = clamp01(t)
    return Qt.rgba(
        ca.r + (cb.r - ca.r) * k,
        ca.g + (cb.g - ca.g) * k,
        ca.b + (cb.b - ca.b) * k,
        ca.a + (cb.a - ca.a) * k
    )
}

function channelLum(c) {
    return c <= 0.03928 ? c / 12.92 : Math.pow((c + 0.055) / 1.055, 2.4)
}

function relativeLuminance(c) {
    var cc = asColor(c)
    return 0.2126 * channelLum(cc.r) + 0.7152 * channelLum(cc.g) + 0.0722 * channelLum(cc.b)
}

function contrastRatio(c1, c2) {
    var l1 = relativeLuminance(c1)
    var l2 = relativeLuminance(c2)
    var bright = Math.max(l1, l2)
    var dark = Math.min(l1, l2)
    return (bright + 0.05) / (dark + 0.05)
}

function mutedOn(fg, surface, minRatio) {
    var cFg = asColor(fg)
    var cSurf = asColor(surface)
    var target = (minRatio !== undefined && minRatio > 0) ? minRatio : 4.6
    var lo = 0.62
    var hi = 1.0
    var candidate = mix(cSurf, cFg, lo)
    if (contrastRatio(candidate, cSurf) >= target)
        return candidate
    for (var i = 0; i < 12; i++) {
        var mid = (lo + hi) * 0.5
        candidate = mix(cSurf, cFg, mid)
        if (contrastRatio(candidate, cSurf) >= target)
            hi = mid
        else
            lo = mid
    }
    return mix(cSurf, cFg, hi)
}

function semanticOn(tokenColor, fg, surface, minRatio) {
    var cTok = asColor(tokenColor)
    var cFg = asColor(fg)
    var cSurf = asColor(surface)
    var target = (minRatio !== undefined && minRatio > 0) ? minRatio : 4.6
    if (contrastRatio(cTok, cSurf) >= target)
        return cTok
    var lo = 0.0
    var hi = 1.0
    for (var i = 0; i < 12; i++) {
        var mid = (lo + hi) * 0.5
        var candidate = mix(cTok, cFg, mid)
        if (contrastRatio(candidate, cSurf) >= target)
            hi = mid
        else
            lo = mid
    }
    return mix(cTok, cFg, hi)
}

function textOnSolid(bgColor, fg, bg) {
    var cSolid = asColor(bgColor)
    var cFg = asColor(fg)
    var cBg = asColor(bg)
    return contrastRatio(cFg, cSolid) >= contrastRatio(cBg, cSolid) ? cFg : cBg
}

function scrimColor(bg, fg, darkerBg, light) {
    if (light)
        return Qt.alpha(asColor(fg), 0.24)
    var base = darkerBg !== undefined ? asColor(darkerBg) : Qt.darker(asColor(bg), 2.0)
    return Qt.alpha(base, 0.68)
}

function surfaceElevated(bg, fg, light, lighterBg) {
    if (lighterBg !== undefined)
        return asColor(lighterBg)
    return mix(asColor(bg), asColor(fg), light ? 0.05 : 0.07)
}

function hoverFill(bg, fg, light) {
    return mix(asColor(bg), asColor(fg), light ? 0.045 : 0.06)
}

function selectedFill(bg, fg, accent, light, selection) {
    var base = selection !== undefined ? asColor(selection) : asColor(accent)
    return mix(asColor(bg), base, light ? 0.45 : 0.55)
}

function hairline(fg, light) {
    return Qt.alpha(asColor(fg), light ? 0.11 : 0.08)
}
