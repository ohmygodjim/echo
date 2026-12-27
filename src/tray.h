#pragma once

#include <QColor>
#include <QIcon>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>
#include <memory>

class QLockFile;

class EchoTray : public QObject {
    Q_OBJECT

public:
    explicit EchoTray(QObject *parent = nullptr);
    ~EchoTray() override = default;

    // Renders Echo's monochrome 24-grid Dish Return glyph into 22x22 and 44x44 pixmaps.
    // Draws a diagonal slash when crossed (VPN off/blocked/mismatch/failed/none/exposed or engine stopped).
    static QIcon renderIcon(bool crossed, const QColor &ink = QColor());

    // Pure parser for `echo-torrent status --json`. Returns true if the JSON represents a valid object.
    bool applyStatusJson(const QJsonObject &json);

    // State getters exposed for tests and tray/menu rendering.
    QString tooltipText() const { return m_tooltipText; }
    QString statusHeaderText() const { return m_statusHeaderText; }
    bool iconCrossed() const { return m_iconCrossed; }
    bool canBulkToggle() const { return m_canBulkToggle; }
    QString bulkActionLabel() const { return m_bulkActionLabel; }
    bool canEject() const { return m_canEject; }
    QString ejectLabel() const { return m_ejectLabel; }
    QString vpnLabel() const { return m_vpnLabel; }
    QString lockState() const { return m_lockState; }
    int pollIntervalMs() const { return m_pollIntervalMs; }
    bool isEngineRunning() const { return m_engineRunning; }
    bool driveRemovable() const { return m_driveRemovable; }
    bool driveMounted() const { return m_driveMounted; }
    int activeCount() const { return m_active; }

    void setCliBin(const QString &bin);
    QString cliBin() const { return m_cliBin; }

    void start();
    void stop();
    void refresh();
    void runAction(const QStringList &args);

    // Per-user single-instance lock helper for `echo-torrent tray`.
    // Honors ECHO_TRAY_LOCK when set. Returns nullptr if another instance holds the lock.
    static QString defaultLockPath();
    static std::unique_ptr<QLockFile> acquireInstanceLock(const QString &lockPath = QString());

    // Standalone entry point for `echo-torrent tray`.
    // Uses QSystemTrayIcon + QMenu when built with Qt6::Widgets (QT_WIDGETS_LIB).
    static int runStandalone(int &argc, char **argv);

signals:
    void stateChanged();

private:
    static QString formatRate(qint64 bytesPerSec);
    void updateDerivedState();
    void handleProcessFinished(int exitCode, QProcess::ExitStatus status);

    QString m_cliBin;
    QTimer m_pollTimer;
    QProcess m_process;

    // Parsed status fields
    QString m_engineState;
    QString m_engineText;
    bool m_engineRunning = false;
    bool m_vpnConfigured = false;
    bool m_vpnConnected = false;
    bool m_vpnLocked = false;
    bool m_vpnExposed = false;
    bool m_vpnBlocked = false;
    bool m_pendingApply = false;
    QString m_lockState = QStringLiteral("none");
    QString m_vpnProvider;
    QString m_vpnInterface;
    bool m_driveMounted = false;
    bool m_driveRemovable = false;
    bool m_ejecting = false;
    QString m_driveName;
    qint64 m_down = 0;
    qint64 m_up = 0;
    int m_active = 0;
    int m_torrents = 0;

    // Derived UI fields
    bool m_iconCrossed = true;
    bool m_canBulkToggle = false;
    QString m_bulkActionLabel;
    bool m_canEject = false;
    QString m_ejectLabel;
    QString m_vpnLabel;
    QString m_statusHeaderText;
    QString m_tooltipText;
    int m_pollIntervalMs = 15000;
};
