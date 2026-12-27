#pragma once

#include <QColor>
#include <QDBusVariant>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <optional>

// Built-in dark and light palettes used when no Omarchy theme is present, plus
// XDG Desktop Portal color-scheme detection and live change watching.
namespace BuiltinPalette {

QVariantMap colors(bool light);
QColor background(bool light);
QColor foreground(bool light);
QColor accent(bool light);
QColor accentForeground(bool light);

// Parses ECHO_APP_THEME_MODE ("light" -> true, "dark" -> false, other/empty -> nullopt).
std::optional<bool> envLightOverride();

// Maps an XDG Desktop Portal org.freedesktop.appearance color-scheme uint:
// 1u -> false (dark), 2u -> true (light), 0u or unknown -> nullopt.
std::optional<bool> parsePortalColorScheme(uint value);

// Queries org.freedesktop.portal.Settings.Read("org.freedesktop.appearance", "color-scheme")
// with a short timeout (300ms) so headless/offscreen runs never stall.
std::optional<bool> portalLightMode();

// Precedence: envLightOverride() -> portalLightMode() -> QStyleHints::colorScheme() -> false (dark).
bool detectLightMode();

// Exact WCAG 2.1 relative luminance contrast ratio between two colours (>= 1.0).
double contrastRatio(const QColor &a, const QColor &b);

} // namespace BuiltinPalette

// Watches org.freedesktop.portal.Settings SettingChanged and QStyleHints::colorSchemeChanged
// for live dark/light switching. Safe no-op when the session bus is unavailable.
class PortalThemeWatcher : public QObject {
    Q_OBJECT

public:
    explicit PortalThemeWatcher(QObject *parent = nullptr);

signals:
    void lightModeChanged(bool light);

private slots:
    void onPortalSettingChanged(const QString &ns, const QString &key, const QDBusVariant &value);
};
