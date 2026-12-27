#include "tray.h"
#include "builtinpalette.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QStandardPaths>
#include <QTextStream>

#ifdef QT_WIDGETS_LIB
#include <QAction>
#include <QApplication>
#include <QMenu>
#include <QSystemTrayIcon>
#else
#include <QGuiApplication>
#endif

namespace {

constexpr int kFastPollMs = 2000;
constexpr int kIdlePollMs = 30000;

void paintDishReturnGlyph(QPainter &p, qreal size, bool crossed, const QColor &ink) {
    p.setRenderHint(QPainter::Antialiasing, true);
    const qreal scale = size / 24.0;
    p.scale(scale, scale);

    p.save();
    if (crossed)
        p.setOpacity(0.48);

    QPen pen(ink, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    // Exact 24-grid Dish Return glyph from qml/EchoGlyph.qml
    // Downward shaft
    p.drawLine(QPointF(12.0, 2.5), QPointF(12.0, 12.2));

    // Downward arrowhead
    QPainterPath arrow;
    arrow.moveTo(8.2, 8.7);
    arrow.lineTo(12.0, 12.5);
    arrow.lineTo(15.8, 8.7);
    p.drawPath(arrow);

    // Outer return arc: (3.5, 13.8) -> (20.5, 13.8), r = 11.5, CCW
    const QRectF outerRect(12.0 - 11.5, 6.0540333076 - 11.5, 23.0, 23.0);
    QPainterPath outerArc;
    outerArc.arcMoveTo(outerRect, 222.3434);
    outerArc.arcTo(outerRect, 222.3434, 95.3132);
    p.drawPath(outerArc);

    // Inner return arc: (7.5, 19.6) -> (16.5, 19.6), r = 7.5, CCW
    const QRectF innerRect(12.0 - 7.5, 13.6 - 7.5, 15.0, 15.0);
    QPainterPath innerArc;
    innerArc.arcMoveTo(innerRect, 233.1301);
    innerArc.arcTo(innerRect, 233.1301, 73.7398);
    p.drawPath(innerArc);

    p.restore();

    if (crossed) {
        p.setBrush(Qt::NoBrush);
        QPen slashPen(ink, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(slashPen);
        p.drawLine(QPointF(4.0, 20.0), QPointF(20.0, 4.0));
    }
}

} // namespace

EchoTray::EchoTray(QObject *parent)
    : QObject(parent)
    , m_cliBin(qEnvironmentVariable("ECHO_APP_BIN", QStringLiteral("echo-torrent"))) {
    m_pollTimer.setSingleShot(false);
    connect(&m_pollTimer, &QTimer::timeout, this, &EchoTray::refresh);
    connect(&m_process, &QProcess::finished, this, &EchoTray::handleProcessFinished);
    updateDerivedState();
}

QIcon EchoTray::renderIcon(bool crossed, const QColor &ink) {
    QIcon icon;
    const QColor effectiveInk = ink.isValid() ? ink : QColor(QStringLiteral("#e6e6eb"));
    for (int px : {22, 44}) {
        QPixmap pm(px, px);
        pm.fill(Qt::transparent);
        {
            QPainter painter(&pm);
            paintDishReturnGlyph(painter, px, crossed, effectiveInk);
        }
        if (px == 44)
            pm.setDevicePixelRatio(2.0);
        icon.addPixmap(pm);
    }
    return icon;
}

QString EchoTray::formatRate(qint64 bytesPerSec) {
    if (bytesPerSec < 1024)
        return QStringLiteral("%1 B/s").arg(bytesPerSec);
    if (bytesPerSec < 1024 * 1024)
        return QStringLiteral("%1 KB/s").arg(QString::number(bytesPerSec / 1024.0, 'f', 0));
    return QStringLiteral("%1 MB/s").arg(QString::number(bytesPerSec / (1024.0 * 1024.0), 'f', 1));
}

bool EchoTray::applyStatusJson(const QJsonObject &json) {
    if (json.isEmpty())
        return false;

    m_engineState = json.value(QStringLiteral("engine")).toString();
    m_engineText = json.value(QStringLiteral("engineText")).toString();
    m_engineRunning = !m_engineState.isEmpty()
        && m_engineState != QStringLiteral("stopped")
        && m_engineState != QStringLiteral("error");

    const QJsonObject vpn = json.value(QStringLiteral("vpn")).toObject();
    m_vpnConfigured = vpn.value(QStringLiteral("configured")).toBool(false);
    m_vpnConnected = vpn.value(QStringLiteral("connected")).toBool(false);
    m_vpnLocked = vpn.value(QStringLiteral("locked")).toBool(false);
    m_vpnExposed = vpn.value(QStringLiteral("exposed")).toBool(false);
    m_vpnBlocked = vpn.value(QStringLiteral("blocked")).toBool(false);
    m_pendingApply = vpn.value(QStringLiteral("pendingApply")).toBool(false);
    const QString rawProvider = vpn.value(QStringLiteral("provider")).toString();
    const QString profile = vpn.value(QStringLiteral("profile")).toString();
    const QString kind = vpn.value(QStringLiteral("kind")).toString();
    if (!profile.isEmpty())
        m_vpnProvider = profile;
    else if (rawProvider == QStringLiteral("wg-quick"))
        m_vpnProvider = QStringLiteral("WireGuard");
    else if (rawProvider == QStringLiteral("NetworkManager"))
        m_vpnProvider = (kind == QStringLiteral("wireguard")) ? QStringLiteral("WireGuard")
                      : (kind == QStringLiteral("ovpn"))      ? QStringLiteral("OpenVPN")
                                                              : QStringLiteral("VPN");
    else
        m_vpnProvider = rawProvider;
    m_vpnInterface = vpn.value(QStringLiteral("interface")).toString();

    const QString explicitLockState = vpn.value(QStringLiteral("lockState")).toString();
    if (!explicitLockState.isEmpty()) {
        m_lockState = explicitLockState;
    } else if (m_vpnExposed) {
        m_lockState = QStringLiteral("exposed");
    } else if (m_vpnLocked && m_vpnConnected) {
        m_lockState = QStringLiteral("on");
    } else if (!m_vpnConfigured) {
        m_lockState = QStringLiteral("none");
    } else {
        m_lockState = QStringLiteral("down");
    }

    // Bridge for states where the tunnel is connected & not exposed while engine is up,
    // but lockState is still "down" (awaiting verification).
    if (m_lockState == QStringLiteral("down") && m_vpnConfigured && m_vpnConnected
        && !m_vpnExposed && m_engineRunning) {
        m_lockState = QStringLiteral("unverified");
    }

    m_driveMounted = json.value(QStringLiteral("driveMounted")).toBool(false);
    m_driveRemovable = json.value(QStringLiteral("driveRemovable")).toBool(false);
    m_ejecting = json.value(QStringLiteral("ejecting")).toBool(false);
    m_driveName = json.value(QStringLiteral("driveName")).toString();

    m_down = json.value(QStringLiteral("down")).toInteger(0);
    m_up = json.value(QStringLiteral("up")).toInteger(0);
    m_active = json.value(QStringLiteral("active")).toInt(0);
    const QJsonValue torrentsVal = json.value(QStringLiteral("torrents"));
    m_torrents = torrentsVal.isArray() ? torrentsVal.toArray().size() : torrentsVal.toInt(0);

    updateDerivedState();
    emit stateChanged();
    return true;
}

void EchoTray::updateDerivedState() {
    // Truthful VPN status label
    if (m_vpnExposed || m_lockState == QStringLiteral("exposed")) {
        m_vpnLabel = QStringLiteral("VPN Exposed");
    } else if (m_lockState == QStringLiteral("on")) {
        m_vpnLabel = m_vpnProvider.isEmpty() ? QStringLiteral("VPN On") : m_vpnProvider;
    } else if (m_lockState == QStringLiteral("applying")) {
        m_vpnLabel = QStringLiteral("Applying VPN...");
    } else if (m_lockState == QStringLiteral("unverified")) {
        m_vpnLabel = tr("Checking VPN lock…");
    } else if (m_lockState == QStringLiteral("noTraffic")) {
        m_vpnLabel = QStringLiteral("VPN Connected (No Traffic)");
    } else if (m_lockState == QStringLiteral("mismatch")) {
        m_vpnLabel = QStringLiteral("VPN Interface Mismatch");
    } else if (m_lockState == QStringLiteral("failed")) {
        m_vpnLabel = QStringLiteral("VPN Lock Failed");
    } else if (m_lockState == QStringLiteral("none")) {
        m_vpnLabel = QStringLiteral("No VPN Configured");
    } else {
        m_vpnLabel = QStringLiteral("VPN Off");
    }

    const bool vpnSafe = (m_lockState == QStringLiteral("on")) && !m_vpnExposed && !m_vpnBlocked;
    m_iconCrossed = !m_engineRunning || !vpnSafe;

    const bool driveMissing = m_driveRemovable && !m_driveMounted;
    m_canBulkToggle = m_engineRunning && vpnSafe && !driveMissing && !m_ejecting;
    m_bulkActionLabel = (m_active > 0) ? QStringLiteral("Pause All") : QStringLiteral("Resume All");

    m_canEject = m_driveRemovable && m_driveMounted && !m_ejecting;
    m_ejectLabel = m_driveName.isEmpty()
        ? QStringLiteral("Eject Drive")
        : QStringLiteral("Eject %1").arg(m_driveName);

    if (!m_engineRunning) {
        const QString engineNote = m_engineText.isEmpty() ? QStringLiteral("Engine Stopped") : m_engineText;
        m_statusHeaderText = QStringLiteral("Echo · %1").arg(engineNote);
    } else if (m_lockState == QStringLiteral("unverified")) {
        m_statusHeaderText = tr("Echo — Checking VPN lock…");
    } else if (!vpnSafe) {
        m_statusHeaderText = QStringLiteral("Echo · %1").arg(m_vpnLabel);
    } else if (m_down > 0 || m_up > 0) {
        m_statusHeaderText = QStringLiteral("Echo · %1 · ↓ %2 ↑ %3")
                                 .arg(m_vpnLabel, formatRate(m_down), formatRate(m_up));
    } else {
        m_statusHeaderText = QStringLiteral("Echo · %1").arg(m_vpnLabel);
    }

    QStringList lines;
    lines << m_statusHeaderText;
    if (m_engineRunning) {
        lines << QStringLiteral("VPN: %1").arg(m_vpnLabel);
        if (m_driveRemovable) {
            if (m_ejecting)
                lines << QStringLiteral("Drive: Ejecting...");
            else if (m_driveMounted)
                lines << QStringLiteral("Drive: %1").arg(m_driveName.isEmpty() ? QStringLiteral("Mounted") : m_driveName);
            else
                lines << QStringLiteral("Drive: Not mounted");
        }
        if (m_torrents > 0)
            lines << QStringLiteral("Torrents: %1 active / %2 total").arg(m_active).arg(m_torrents);
    }
    m_tooltipText = lines.join(QLatin1Char('\n'));

    const bool isActive = m_active > 0 || m_down > 0 || m_up > 0 || m_ejecting || m_pendingApply;
    m_pollIntervalMs = isActive ? kFastPollMs : kIdlePollMs;
    if (m_pollTimer.isActive() && m_pollTimer.interval() != m_pollIntervalMs)
        m_pollTimer.setInterval(m_pollIntervalMs);
}

void EchoTray::setCliBin(const QString &bin) {
    m_cliBin = bin.isEmpty() ? QStringLiteral("echo-torrent") : bin;
}

void EchoTray::start() {
    if (!m_pollTimer.isActive()) {
        m_pollTimer.start(m_pollIntervalMs);
        refresh();
    }
}

void EchoTray::stop() {
    m_pollTimer.stop();
}

void EchoTray::refresh() {
    if (m_process.state() != QProcess::NotRunning)
        return;
    m_process.start(m_cliBin, {QStringLiteral("status"), QStringLiteral("--json")});
}

void EchoTray::runAction(const QStringList &args) {
    if (args.isEmpty())
        return;
    QProcess::startDetached(m_cliBin, args);
}

void EchoTray::handleProcessFinished(int exitCode, QProcess::ExitStatus status) {
    if (status != QProcess::NormalExit || exitCode != 0)
        return;
    const QJsonDocument doc = QJsonDocument::fromJson(m_process.readAllStandardOutput());
    if (doc.isObject())
        applyStatusJson(doc.object());
}

QString EchoTray::defaultLockPath() {
    const QString overridePath = qEnvironmentVariable("ECHO_TRAY_LOCK");
    if (!overridePath.isEmpty())
        return overridePath;
    QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if (runtimeDir.isEmpty())
        runtimeDir = QDir::tempPath();
    return QDir(runtimeDir).filePath(QStringLiteral("echo-torrent-tray.lock"));
}

std::unique_ptr<QLockFile> EchoTray::acquireInstanceLock(const QString &lockPath) {
    const QString path = lockPath.isEmpty() ? defaultLockPath() : lockPath;
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0))
        return nullptr;
    return lock;
}

int EchoTray::runStandalone(int &argc, char **argv) {
    auto lock = acquireInstanceLock();
    if (!lock) {
        QTextStream(stderr) << QStringLiteral("Echo tray is already running.") << Qt::endl;
        return 0;
    }

#ifdef QT_WIDGETS_LIB
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("echo-torrent"));
    app.setApplicationDisplayName(QStringLiteral("Echo"));
    app.setQuitOnLastWindowClosed(false);

    const bool isOffscreen = app.platformName() == QLatin1String("offscreen");
    if (isOffscreen || !QSystemTrayIcon::isSystemTrayAvailable()) {
        QTextStream(stderr) << QStringLiteral("No system tray available.") << Qt::endl;
        return 1;
    }

    EchoTray tray;
    QSystemTrayIcon icon;
    QMenu menu;

    QAction *headerAction = menu.addAction(tray.statusHeaderText());
    headerAction->setEnabled(false);
    menu.addSeparator();

    QAction *openAction = menu.addAction(QStringLiteral("Open Echo"));
    QAction *bulkAction = menu.addAction(tray.bulkActionLabel());
    QAction *ejectAction = menu.addAction(tray.ejectLabel());
    menu.addSeparator();
    QAction *quitAction = menu.addAction(QStringLiteral("Quit"));

    bool lightMode = BuiltinPalette::detectLightMode();
    PortalThemeWatcher themeWatcher;

    bool cachedValid = false;
    bool cachedCrossed = false;
    bool cachedLight = false;
    QIcon cachedIcon;

    const auto syncMenu = [&]() {
        const bool crossed = tray.iconCrossed();
        if (!cachedValid || cachedCrossed != crossed || cachedLight != lightMode) {
            const QColor ink = lightMode ? QColor(QStringLiteral("#1c1e26")) : QColor(QStringLiteral("#e6e6eb"));
            cachedIcon = EchoTray::renderIcon(crossed, ink);
            cachedCrossed = crossed;
            cachedLight = lightMode;
            cachedValid = true;
            icon.setIcon(cachedIcon);
        }
        icon.setToolTip(tray.tooltipText());
        headerAction->setText(tray.statusHeaderText());
        bulkAction->setText(tray.bulkActionLabel());
        bulkAction->setVisible(tray.canBulkToggle());
        bulkAction->setEnabled(tray.canBulkToggle());
        ejectAction->setText(tray.ejectLabel());
        ejectAction->setVisible(tray.canEject());
        ejectAction->setEnabled(tray.canEject());
    };

    QObject::connect(&themeWatcher, &PortalThemeWatcher::lightModeChanged, &menu, [&](bool light) {
        lightMode = light;
        syncMenu();
    });
    QObject::connect(&tray, &EchoTray::stateChanged, &menu, syncMenu);
    QObject::connect(openAction, &QAction::triggered, &tray, [&]() { tray.runAction({QStringLiteral("open")}); });
    QObject::connect(bulkAction, &QAction::triggered, &tray, [&]() {
        tray.runAction({tray.activeCount() > 0 ? QStringLiteral("pause-all") : QStringLiteral("resume-all")});
    });
    QObject::connect(ejectAction, &QAction::triggered, &tray, [&]() { tray.runAction({QStringLiteral("eject")}); });
    QObject::connect(quitAction, &QAction::triggered, &app, &QCoreApplication::quit);
    QObject::connect(&icon, &QSystemTrayIcon::activated, &tray, [&](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger)
            tray.runAction({QStringLiteral("open")});
    });

    syncMenu();
    icon.setContextMenu(&menu);
    icon.show();
    tray.start();
    return app.exec();
#else
    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("echo-torrent"));
    EchoTray tray;
    tray.start();
    return app.exec();
#endif
}
