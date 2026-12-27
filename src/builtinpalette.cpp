#include "builtinpalette.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusInterface>
#include <QDBusReply>
#include <QGuiApplication>
#include <QStyleHints>
#include <algorithm>
#include <cmath>

namespace {

double relativeLuminance(const QColor &c) {
    auto linear = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    return 0.2126 * linear(c.redF()) + 0.7152 * linear(c.greenF()) + 0.0722 * linear(c.blueF());
}

std::optional<bool> unwrapPortalVariant(const QVariant &raw) {
    QVariant inner = raw;
    for (int depth = 0; depth < 3 && inner.canConvert<QDBusVariant>(); ++depth)
        inner = inner.value<QDBusVariant>().variant();
    bool ok = false;
    const uint code = inner.toUInt(&ok);
    return ok ? BuiltinPalette::parsePortalColorScheme(code) : std::nullopt;
}

QVariantMap makePalette(const char *bg, const char *lighterBg, const char *fg, const char *darkFg, const char *accent,
                        const char *selection, const char *muted, const char *red, const char *green,
                        const char *yellow, const char *orange, const char *blue, const char *magenta,
                        const char *purple, const char *cyan) {
    const QColor cBg(bg);
    const QColor cLighterBg(lighterBg);
    const QColor cFg(fg);
    const QColor cDarkFg(darkFg);
    const QColor cAccent(accent);
    const QColor cSelection(selection);
    const QColor cMuted(muted);
    const QColor cRed(red);
    const QColor cGreen(green);
    const QColor cYellow(yellow);
    const QColor cOrange(orange);
    const QColor cBlue(blue);
    const QColor cMagenta(magenta);
    const QColor cPurple(purple);
    const QColor cCyan(cyan);

    return {
        {"background", cBg},
        {"lighter_background", cLighterBg},
        {"foreground", cFg},
        {"dark_foreground", cDarkFg},
        {"accent", cAccent},
        {"selection_background", cSelection},
        {"selection", cSelection},
        {"muted", cMuted},
        {"red", cRed},
        {"green", cGreen},
        {"yellow", cYellow},
        {"orange", cOrange},
        {"blue", cBlue},
        {"magenta", cMagenta},
        {"purple", cPurple},
        {"cyan", cCyan},
        {"bg", cBg},
        {"fg", cFg},
        {"color0", cBg},
        {"color1", cRed},
        {"color2", cGreen},
        {"color3", cYellow},
        {"color4", cBlue},
        {"color5", cMagenta},
        {"color6", cCyan},
        {"color7", cFg},
        {"color8", cMuted},
    };
}

const QVariantMap &darkPalette() {
    // Calm slate-ink dark palette; semantic hues verified >= 4.6:1 on both #111318 and #1a1d26.
    static const QVariantMap palette = makePalette(
        "#111318", // background
        "#1a1d26", // lighter_background
        "#e9ecf2", // foreground
        "#a6b0c3", // dark_foreground
        "#8a9afa", // accent
        "#2b3245", // selection_background
        "#9aa4b8", // muted
        "#f28597", // red
        "#8fd19e", // green
        "#e6c27a", // yellow
        "#f2a679", // orange
        "#8ab4f8", // blue
        "#c5a3f7", // magenta
        "#b896f2", // purple
        "#7cd3e6"  // cyan
    );
    return palette;
}

const QVariantMap &lightPalette() {
    // Clean cool-paper light palette; semantic hues verified >= 4.6:1 on both #f5f6f9 and #e8ebf1.
    static const QVariantMap palette = makePalette(
        "#f5f6f9", // background
        "#e8ebf1", // lighter_background
        "#1b1f2a", // foreground
        "#4a5368", // dark_foreground
        "#2f50c4", // accent
        "#d5ddf2", // selection_background
        "#525b70", // muted
        "#b3263d", // red
        "#1e6b3a", // green
        "#805800", // yellow
        "#a64608", // orange
        "#1f4fb8", // blue
        "#7a2ca3", // magenta
        "#6429b8", // purple
        "#0c687a"  // cyan
    );
    return palette;
}

} // namespace

namespace BuiltinPalette {

QVariantMap colors(bool light) {
    return light ? lightPalette() : darkPalette();
}

QColor background(bool light) {
    return colors(light).value("background").value<QColor>();
}

QColor foreground(bool light) {
    return colors(light).value("foreground").value<QColor>();
}

QColor accent(bool light) {
    return colors(light).value("accent").value<QColor>();
}

QColor accentForeground(bool light) {
    return light ? QColor("#ffffff") : QColor("#0d1018");
}

std::optional<bool> envLightOverride() {
    const QString mode = qEnvironmentVariable("ECHO_APP_THEME_MODE").trimmed().toLower();
    if (mode == QLatin1String("light"))
        return true;
    if (mode == QLatin1String("dark"))
        return false;
    return std::nullopt;
}

std::optional<bool> parsePortalColorScheme(uint value) {
    if (value == 1u)
        return false; // prefer-dark
    if (value == 2u)
        return true; // prefer-light
    return std::nullopt;
}

std::optional<bool> portalLightMode() {
    const QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return std::nullopt;
    QDBusInterface settings(QStringLiteral("org.freedesktop.portal.Desktop"),
                            QStringLiteral("/org/freedesktop/portal/desktop"),
                            QStringLiteral("org.freedesktop.portal.Settings"), bus);
    if (!settings.isValid())
        return std::nullopt;
    settings.setTimeout(300);
    const QDBusReply<QDBusVariant> reply = settings.call(
        QStringLiteral("Read"), QStringLiteral("org.freedesktop.appearance"), QStringLiteral("color-scheme"));
    if (!reply.isValid())
        return std::nullopt;
    return unwrapPortalVariant(QVariant::fromValue(reply.value()));
}

bool detectLightMode() {
    if (const auto env = envLightOverride())
        return *env;
    if (const auto portal = portalLightMode())
        return *portal;
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance()))
        if (const auto *hints = QGuiApplication::styleHints())
            return hints->colorScheme() == Qt::ColorScheme::Light;
    return false;
}

double contrastRatio(const QColor &a, const QColor &b) {
    const double la = relativeLuminance(a);
    const double lb = relativeLuminance(b);
    const double lighter = std::max(la, lb);
    const double darker = std::min(la, lb);
    return (lighter + 0.05) / (darker + 0.05);
}

} // namespace BuiltinPalette

PortalThemeWatcher::PortalThemeWatcher(QObject *parent) : QObject(parent) {
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        bus.connect(QStringLiteral("org.freedesktop.portal.Desktop"),
                    QStringLiteral("/org/freedesktop/portal/desktop"),
                    QStringLiteral("org.freedesktop.portal.Settings"),
                    QStringLiteral("SettingChanged"), this,
                    SLOT(onPortalSettingChanged(QString,QString,QDBusVariant)));
    }
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        if (auto *hints = QGuiApplication::styleHints()) {
            connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme scheme) {
                if (scheme == Qt::ColorScheme::Light)
                    emit lightModeChanged(true);
                else if (scheme == Qt::ColorScheme::Dark)
                    emit lightModeChanged(false);
            });
        }
    }
}

void PortalThemeWatcher::onPortalSettingChanged(const QString &ns, const QString &key, const QDBusVariant &value) {
    if (ns != QLatin1String("org.freedesktop.appearance") || key != QLatin1String("color-scheme"))
        return;
    if (const auto light = unwrapPortalVariant(QVariant::fromValue(value)))
        emit lightModeChanged(*light);
}
