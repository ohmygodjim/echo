#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <QVariantMap>

// Follows the Omarchy theme live: its whole palette, whether it is light or
// dark, Hyprland's window rounding as radius, whether its animations are on, and
// the shell's text size.
class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QVariantMap colors READ colors NOTIFY changed)
    Q_PROPERTY(bool light READ light NOTIFY changed)
    // The colours are an Omarchy theme's, not Echo's own.
    Q_PROPERTY(bool omarchyTheme READ omarchyTheme NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)
    Q_PROPERTY(int textSize READ textSize NOTIFY changed)
    // Off with Hyprland's own, as `omarchy toggle animations` turns them off.
    Q_PROPERTY(bool animations READ animations NOTIFY changed)
    // Nothing should move: animations are off, or the desktop asks for less motion.
    Q_PROPERTY(bool reducedMotion READ reducedMotion NOTIFY changed)

public:
    // Tests pass a temp directory, a fake hyprctl, their own event socket, and
    // their own shell.toml.
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {},
                   const QString &hyprlandEvents = {}, const QString &shellConfig = {});
    ~Theme() override;

    QColor accent() const { return color("accent"); }
    QColor accentForeground() const;
    QColor background() const { return color("background"); }
    QColor foreground() const { return color("foreground"); }
    QVariantMap colors() const;
    bool light() const { return m_light; }
    bool omarchyTheme() const { return m_omarchyTheme; }
    int radius() const { return m_radius; }
    int textSize() const { return m_textSize; }
    bool animations() const { return m_animations; }
    bool reducedMotion() const;

    // [font] base-size of a shell.toml, or 0 when it sets none.
    static int readTextSize(const QString &path);

    struct Palette {
        QHash<QString, QColor> colors;
        bool light = false;
    };
    static Palette readThemeColors(const QString &path);

signals:
    void changed();

private:
    QColor color(const QString &key) const;
    void reload();
    void refreshHyprland();
    void readHyprland(const QByteArray &answers);

    QString m_directory;
    QHash<QString, QColor> m_colors;
    bool m_light = false;
    bool m_omarchyTheme = false;
    QString m_shellConfig;
    int m_textSize = 12;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    bool m_hasHyprland = false;
    int m_radius = 0;
    bool m_animations = true;
    bool m_hyprlandAgain = false;
    QProcess m_hyprland;
    QTimer m_hyprlandTimeout;
    QLocalSocket m_events;
    QTimer m_reconnect;
};
