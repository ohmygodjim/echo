#include <QColor>
#include <QElapsedTimer>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QLockFile>
#include <QPixmap>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "tray.h"

class TrayTests : public QObject {
    Q_OBJECT

    static QJsonObject makeStatus(const QString &engine,
                                  const QString &lockState,
                                  bool configured = true,
                                  bool connected = false,
                                  bool locked = false,
                                  bool exposed = false,
                                  bool blocked = false,
                                  bool driveRemovable = false,
                                  bool driveMounted = true,
                                  bool ejecting = false,
                                  const QString &driveName = QString(),
                                  const QString &provider = QStringLiteral("NordVPN"),
                                  qint64 down = 0,
                                  qint64 up = 0,
                                  int active = 0,
                                  int torrents = 0) {
        QJsonObject vpn{
            {QStringLiteral("configured"), configured},
            {QStringLiteral("connected"), connected},
            {QStringLiteral("locked"), locked},
            {QStringLiteral("exposed"), exposed},
            {QStringLiteral("blocked"), blocked},
            {QStringLiteral("lockState"), lockState},
            {QStringLiteral("provider"), provider},
            {QStringLiteral("interface"), QStringLiteral("nordlynx")},
            {QStringLiteral("pendingApply"), lockState == QStringLiteral("applying")},
        };
        return QJsonObject{
            {QStringLiteral("engine"), engine},
            {QStringLiteral("engineText"), engine == QStringLiteral("running") ? QStringLiteral("Running") : QStringLiteral("Stopped")},
            {QStringLiteral("vpn"), vpn},
            {QStringLiteral("driveMounted"), driveMounted},
            {QStringLiteral("driveRemovable"), driveRemovable},
            {QStringLiteral("ejecting"), ejecting},
            {QStringLiteral("driveName"), driveName},
            {QStringLiteral("down"), down},
            {QStringLiteral("up"), up},
            {QStringLiteral("active"), active},
            {QStringLiteral("torrents"), torrents},
        };
    }

private slots:
    void activeNordVpnOnShowsRatesAndAllowsPause() {
        EchoTray tray;
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("on"),
            true, true, true, false, false,
            false, true, false, QString(), QStringLiteral("NordVPN"),
            2 * 1024 * 1024, 128 * 1024, 2, 5)));

        QVERIFY(!tray.iconCrossed());
        QVERIFY(tray.canBulkToggle());
        QCOMPARE(tray.bulkActionLabel(), QStringLiteral("Pause All"));
        QVERIFY(!tray.canEject()); // SSD-minimal: not removable
        QCOMPARE(tray.vpnLabel(), QStringLiteral("NordVPN"));
        QVERIFY(tray.statusHeaderText().contains(QStringLiteral("2.0 MB/s")));
        QVERIFY(tray.statusHeaderText().contains(QStringLiteral("128 KB/s")));
        QCOMPARE(tray.pollIntervalMs(), 2000);
    }

    void lockStatesOtherThanOnCrossIconAndHideBulkToggle() {
        const QStringList unsafeStates = {
            QStringLiteral("down"),
            QStringLiteral("applying"),
            QStringLiteral("noTraffic"),
            QStringLiteral("mismatch"),
            QStringLiteral("failed"),
            QStringLiteral("none"),
            QStringLiteral("exposed"),
        };
        for (const QString &state : unsafeStates) {
            EchoTray tray;
            QVERIFY(tray.applyStatusJson(makeStatus(
                QStringLiteral("running"), state,
                state != QStringLiteral("none"),
                state == QStringLiteral("noTraffic"),
                state != QStringLiteral("none") && state != QStringLiteral("exposed"),
                state == QStringLiteral("exposed"),
                state != QStringLiteral("none") && state != QStringLiteral("exposed"))));

            QVERIFY2(tray.iconCrossed(), qPrintable("Expected crossed icon for " + state));
            QVERIFY2(!tray.canBulkToggle(), qPrintable("Expected bulk toggle hidden for " + state));
        }
    }

    void removableDriveShowsEjectAndMissingHidesBulkToggle() {
        EchoTray tray;
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("on"),
            true, true, true, false, false,
            true, true, false, QStringLiteral("BackupDrive"), QStringLiteral("ProtonVPN"),
            0, 0, 0, 3)));

        QVERIFY(tray.canEject());
        QCOMPARE(tray.ejectLabel(), QStringLiteral("Eject BackupDrive"));
        QVERIFY(tray.canBulkToggle());
        QCOMPARE(tray.bulkActionLabel(), QStringLiteral("Resume All"));
        QCOMPARE(tray.pollIntervalMs(), 30000);

        // Missing removable drive hides both Eject and bulk toggle.
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("on"),
            true, true, true, false, false,
            true, false, false, QStringLiteral("BackupDrive"))));
        QVERIFY(!tray.canEject());
        QVERIFY(!tray.canBulkToggle());
    }

    void engineStoppedCrossesIconAndDisablesActions() {
        EchoTray tray;
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("stopped"), QStringLiteral("on"),
            true, true, true, false, false)));
        QVERIFY(tray.iconCrossed());
        QVERIFY(!tray.canBulkToggle());
        QVERIFY(!tray.canEject());
        QVERIFY(tray.statusHeaderText().contains(QStringLiteral("Stopped")));
    }

    void unverifiedStateAndFriendlyProviderLabels() {
        EchoTray tray;
        // Explicit unverified state crosses icon, hides bulk toggle, and uses calm checking copy.
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("unverified"),
            true, true, false, false, false,
            false, true, false, QString(), QStringLiteral("wg-quick"))));
        QVERIFY(tray.iconCrossed());
        QVERIFY(!tray.canBulkToggle());
        QCOMPARE(tray.vpnLabel(), QStringLiteral("Checking VPN lock…"));
        QVERIFY(tray.tooltipText().startsWith(QStringLiteral("Echo — Checking VPN lock…")));

        // Safe bridge: lockState == "down" while configured, connected, not exposed, engine running.
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("down"),
            true, true, false, false, false,
            false, true, false, QString(), QStringLiteral("NetworkManager"))));
        QVERIFY(tray.iconCrossed());
        QVERIFY(!tray.canBulkToggle());
        QCOMPARE(tray.vpnLabel(), QStringLiteral("Checking VPN lock…"));

        // Friendly labels when locked on.
        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("on"),
            true, true, true, false, false,
            false, true, false, QString(), QStringLiteral("wg-quick"))));
        QCOMPARE(tray.vpnLabel(), QStringLiteral("WireGuard"));

        QVERIFY(tray.applyStatusJson(makeStatus(
            QStringLiteral("running"), QStringLiteral("on"),
            true, true, true, false, false,
            false, true, false, QString(), QStringLiteral("NetworkManager"))));
        QCOMPARE(tray.vpnLabel(), QStringLiteral("VPN"));
    }

    void renderIconProducesCrispNonNullPixmaps() {
        const QIcon normal = EchoTray::renderIcon(false, QColor(QStringLiteral("#e6e6eb")));
        const QIcon crossed = EchoTray::renderIcon(true, QColor(QStringLiteral("#e6e6eb")));
        QVERIFY(!normal.isNull());
        QVERIFY(!crossed.isNull());
        const QPixmap pm22 = normal.pixmap(22, 22);
        const QPixmap pm44 = crossed.pixmap(44, 44);
        QVERIFY(!pm22.isNull());
        QVERIFY(!pm44.isNull());

        const QIcon darkInk = EchoTray::renderIcon(false, QColor(QStringLiteral("#1c1e26")));
        const QIcon lightInk = EchoTray::renderIcon(false, QColor(QStringLiteral("#e6e6eb")));
        QVERIFY(darkInk.pixmap(22, 22).toImage() != lightInk.pixmap(22, 22).toImage());
    }

    void cliPayloadReadyWithTorrentsArrayParsesCleanly() {
        QJsonObject vpn{
            {QStringLiteral("configured"), true},
            {QStringLiteral("connected"), true},
            {QStringLiteral("locked"), true},
            {QStringLiteral("exposed"), false},
            {QStringLiteral("blocked"), false},
            {QStringLiteral("lockState"), QStringLiteral("on")},
            {QStringLiteral("provider"), QStringLiteral("NetworkManager")},
            {QStringLiteral("profile"), QStringLiteral("Mullvad")},
        };
        QJsonArray torrents{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("one")}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("two")}},
        };
        QJsonObject json{
            {QStringLiteral("engine"), QStringLiteral("ready")},
            {QStringLiteral("engineText"), QStringLiteral("Ready")},
            {QStringLiteral("vpn"), vpn},
            {QStringLiteral("down"), 1024 * 1024},
            {QStringLiteral("up"), 64 * 1024},
            {QStringLiteral("active"), 1},
            {QStringLiteral("torrents"), torrents},
        };

        EchoTray tray;
        QVERIFY(tray.applyStatusJson(json));
        QVERIFY(tray.isEngineRunning());
        QVERIFY(!tray.iconCrossed());
        QVERIFY(tray.canBulkToggle());
        QCOMPARE(tray.bulkActionLabel(), QStringLiteral("Pause All"));
        QVERIFY(tray.tooltipText().contains(QStringLiteral("1.0 MB/s")));
        QVERIFY(tray.tooltipText().contains(QStringLiteral("64 KB/s")));
        QVERIFY(tray.tooltipText().contains(QStringLiteral("1 active / 2 total")));
    }

    void instanceLockRejectsSecondAcquire() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString lockPath = dir.filePath(QStringLiteral("echo-torrent-tray.lock"));

        auto first = EchoTray::acquireInstanceLock(lockPath);
        QVERIFY(first != nullptr);

        auto second = EchoTray::acquireInstanceLock(lockPath);
        QVERIFY(second == nullptr);

        first.reset();
        auto third = EchoTray::acquireInstanceLock(lockPath);
        QVERIFY(third != nullptr);
    }

    void trayExitsImmediatelyWhenNoSystemTrayAvailable() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString lockPath = dir.filePath(QStringLiteral("echo-torrent-tray.lock"));

        QProcess proc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
        env.insert(QStringLiteral("ECHO_TRAY_LOCK"), lockPath);
        proc.setProcessEnvironment(env);

        QElapsedTimer timer;
        timer.start();
        proc.start(QStringLiteral(ECHO_APP_BINARY), {QStringLiteral("tray")});
        QVERIFY2(proc.waitForFinished(3000), "echo-torrent tray hung without a system tray");
        QVERIFY(timer.elapsed() < 2000);
        QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
        QCOMPARE(proc.exitCode(), 1);
        QVERIFY(proc.readAllStandardError().contains("No system tray available."));
    }
};

QTEST_MAIN(TrayTests)
#include "tray_tests.moc"
