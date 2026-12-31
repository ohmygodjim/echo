#include <QDBusConnection>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "cli.h"
#include "fixtures.h"
#include "singleinstance.h"

class CliTests : public QObject {
    Q_OBJECT

private:
    struct Result {
        int code = -1;
        QByteArray out, err;
    };
    QTemporaryDir m_home;

    QProcessEnvironment environment(const QString &scenario) const {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("HOME", m_home.path());
        env.insert("ECHO_APP_FAKE", scenario);
        return env;
    }

    Result echoTorrent(const QString &scenario, const QStringList &arguments) const {
        QProcess process;
        process.setProcessEnvironment(environment(scenario));
        process.start(ECHO_APP_BINARY, arguments);
        if (!process.waitForFinished(20000))
            return {};
        return {process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
    }

private slots:
    void parsesCommands() {
        const auto parse = [](const QStringList &a) { return parseCommandLine(a, "/work"); };
        QCOMPARE(parse({}).kind, Command::Gui);
        QCOMPARE(parse({"open"}).kind, Command::Gui);
        QCOMPARE(parse({"status", "--json"}).kind, Command::Status);
        QCOMPARE(parse({"pause", "ABC"}).hash, QString("abc"));
        QCOMPARE(parse({"resume", "abc"}).kind, Command::Resume);
        QCOMPARE(parse({"pause-all"}).kind, Command::PauseAll);
        QCOMPARE(parse({"resume-all"}).kind, Command::ResumeAll);
        QCOMPARE(parse({"engine-check"}).kind, Command::EngineCheck);
        QCOMPARE(parse({"--help"}).kind, Command::Help);
        QCOMPARE(parse({"--version"}).kind, Command::Version);
        for (const QStringList &bad : {QStringList{"pause"}, {"pause", "a", "b"}, {"pause-all", "x"},
                                       {"status", "--xml"}, {"engine-check", "x"}, {"frobnicate"}, {"open", "notes.txt"}})
            QCOMPARE(parse(bad).kind, Command::Invalid);
    }

    void parsesWhatToOpen() {
        const QString magnet = "magnet:?xt=urn:btih:" + QString(40, 'c') + "&dn=A+B&tr=udp://x:1";
        const Command command = parseCommandLine(
            {magnet, "linux.torrent", "/abs/Two Words.TORRENT", "file:///tmp/a%20b.torrent", "../up.torrent"}, "/work");
        QCOMPARE(command.kind, Command::Gui);
        QCOMPARE(command.targets, (QStringList{magnet, "/work/linux.torrent", "/abs/Two Words.TORRENT",
                                               "/tmp/a b.torrent", "/up.torrent"}));
        QCOMPARE(parseCommandLine({"open", magnet}, "/work").targets, QStringList{magnet});
    }

    void statusInEveryScenario_data() {
        QTest::addColumn<QString>("engine");
        QTest::addColumn<bool>("vpn");
        QTest::addColumn<bool>("drive");
        QTest::addColumn<int>("torrents");
        QTest::addColumn<int>("active");
        QTest::newRow("empty") << "ready" << true << true << 0 << 0;
        QTest::newRow("normal") << "ready" << true << true << 8 << 5;
        QTest::newRow("preparing") << "preparing" << true << true << 2 << 2;
        QTest::newRow("vpn-down") << "ready" << false << true << 8 << 1;
        QTest::newRow("drive-missing") << "ready" << true << false << 8 << 0;
        QTest::newRow("engine-stopped") << "stopped" << true << true << 0 << 0;
        QTest::newRow("error") << "error" << true << true << 0 << 0;
        QTest::newRow("exposed") << "ready" << true << true << 8 << 1;
        QTest::newRow("pending") << "stopped" << true << true << 1 << 0;
        QTest::newRow("filling") << "ready" << true << true << 3 << 3;
        QTest::newRow("drive-returns") << "ready" << true << false << 8 << 0;
    }

    void statusInEveryScenario() {
        QFETCH(QString, engine);
        QFETCH(bool, vpn);
        QFETCH(bool, drive);
        QFETCH(int, torrents);
        QFETCH(int, active);
        const Result result = echoTorrent(QTest::currentDataTag(), {"status", "--json"});
        QCOMPARE(result.code, 0);
        QCOMPARE(result.err, QByteArray());
        const QJsonObject status = QJsonDocument::fromJson(result.out).object();
        QCOMPARE(status.value("engine").toString(), engine);
        QCOMPARE(status.value("vpn").toObject().value("connected").toBool(), vpn);
        QCOMPARE(status.value("driveMounted").toBool(), drive);
        // The widget names the drive and warns by these.
        QCOMPARE(status.value("driveName").toString(), QString("Library"));
        QCOMPARE(status.value("vpn").toObject().value("exposed").toBool(),
                 QString(QTest::currentDataTag()) == "exposed");
        QCOMPARE(status.value("torrents").toArray().size(), torrents);
        QCOMPARE(status.value("active").toInt(), active);
        QVERIFY(status.value("down").isDouble() && status.value("up").isDouble());
        for (const QJsonValue &value : status.value("torrents").toArray()) {
            QStringList keys = value.toObject().keys();
            QCOMPARE(keys, (QStringList{"doneBytes", "down", "error", "eta", "hash", "name", "pending", "prepareAhead", "prepareEta",
                                        "prepareRate", "prepareTotal", "preparedBytes", "progress", "sizeBytes",
                                        "state", "up"}));
        }
    }

    // The widget adds these up into one percentage, so done out of size must
    // agree with progress, a torrent being verified included.
    void statusGivesSizes() {
        Fake normal;
        int partly = 0, checking = 0;
        for (const QJsonValue &value : statusJson(*normal.session).value("torrents").toArray()) {
            const QJsonObject t = value.toObject();
            QVERIFY(t.value("sizeBytes").isDouble() && t.value("doneBytes").isDouble());
            const qint64 size = t.value("sizeBytes").toInteger(), done = t.value("doneBytes").toInteger();
            QVERIFY(size > 0 && done >= 0 && done <= size);
            QVERIFY(qAbs(double(done) / size - t.value("progress").toDouble()) < 1e-6);
            partly += done > 0 && done < size;
            checking += t.value("state") == "checking";
            if (t.value("name") == "Arch Linux 2026.12.01 x86_64.iso") {
                QCOMPARE(size, qint64(1300) * 1024 * 1024);
                QCOMPARE(done, qint64(size * 0.42));
            }
        }
        QVERIFY(partly > 0);
        QCOMPARE(checking, 1);

        // Not known yet: zero, not left out.
        Fake pending("pending");
        const QJsonObject waiting = statusJson(*pending.session).value("torrents").toArray().first().toObject();
        QVERIFY(waiting.value("sizeBytes").isDouble() && waiting.value("doneBytes").isDouble());
        QCOMPARE(waiting.value("sizeBytes").toInteger(), 0);
        QCOMPARE(waiting.value("doneBytes").toInteger(), 0);
    }

    // It looks at Echo's real settings, here an empty folder's.
    void theEngineCheckSaysWhyNot() {
        QProcess process;
        QProcessEnvironment env = environment("normal");
        env.insert("ECHO_APP_CONFIG_DIR", m_home.filePath("no-engine"));
        process.setProcessEnvironment(env);
        process.start(ECHO_APP_BINARY, {"engine-check"});
        QVERIFY(process.waitForFinished(20000));
        QCOMPARE(process.exitCode(), 1);
        QVERIFY(process.readAllStandardError().contains("VPN"));
        QVERIFY(!QFileInfo::exists(m_home.filePath("no-engine")));
    }

    void pausesAndResumes() {
        Fake fake;
        const QString hash = fake.hashIn("downloading");
        QCOMPARE(echoTorrent("normal", {"pause", hash}).code, 0);
        QCOMPARE(echoTorrent("normal", {"resume", hash}).code, 0);
        QCOMPARE(echoTorrent("normal", {"pause-all"}).code, 0);
        QCOMPARE(echoTorrent("normal", {"resume-all"}).code, 0);
    }

    void failuresExitOneWithAReason() {
        for (const auto &[scenario, arguments] : {std::pair<QString, QStringList>{"normal", {"pause", "feed"}},
                                                  {"engine-stopped", {"pause-all"}},
                                                  {"drive-missing", {"resume-all"}},
                                                  {"no-such-scenario", {"status"}},
                                                  {"normal", {"frobnicate"}}}) {
            const Result result = echoTorrent(scenario, arguments);
            QCOMPARE(result.code, 1);
            QVERIFY(result.out.isEmpty());
            QVERIFY(!result.err.isEmpty());
        }
    }

    void helpAndVersionNeedNoBackend() {
        QCOMPARE(echoTorrent("no-such-scenario", {"--version"}).out, QByteArray("echo-torrent 1.2.1\n"));
        QVERIFY(echoTorrent("no-such-scenario", {"--help"}).out.contains("echo-torrent status"));
    }

    void onlyOneInstanceOwnsTheName() {
        const QString service = QString("echotorrent.App.Test%1a").arg(QCoreApplication::applicationPid());
        auto other = QDBusConnection::connectToBus(QDBusConnection::SessionBus, "second");
        QVERIFY(other.isConnected());
        SingleInstance first(service);
        QVERIFY(first.claim());
        SingleInstance second(service, other);
        QVERIFY(!second.claim());
    }

    void aSecondLaunchHandsOverItsArguments() {
        const QString service = QString("echotorrent.App.Test%1b").arg(QCoreApplication::applicationPid());
        SingleInstance running(service);
        QVERIFY(running.claim());
        QSignalSpy opened(&running, &SingleInstance::opened);

        QProcess second;
        QProcessEnvironment env = environment("normal");
        env.insert("ECHO_APP_SERVICE", service);
        env.insert("QT_QPA_PLATFORM", "offscreen");
        env.insert("XDG_ACTIVATION_TOKEN", "token-1");
        env.remove("OMARCHY_LOOK_SCREENSHOT");
        second.setProcessEnvironment(env);
        second.setWorkingDirectory(m_home.path());
        const QString magnet = "magnet:?xt=urn:btih:" + QString(40, 'd');
        second.start(ECHO_APP_BINARY, {magnet, "relative.torrent"});
        QTRY_COMPARE_WITH_TIMEOUT(second.state(), QProcess::NotRunning, 20000);

        QCOMPARE(second.exitCode(), 0);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first().at(0).toStringList(),
                 (QStringList{magnet, QDir(m_home.path()).canonicalPath() + "/relative.torrent"}));
        QCOMPARE(opened.first().at(1).toString(), QString("token-1"));
    }
};

QTEST_GUILESS_MAIN(CliTests)
#include "cli_tests.moc"
