// What every later package must keep true. docs/contract.md says it in words.
#include <QDirIterator>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <unistd.h>

#include "cli.h"
#include "fixtures.h"
#include "fixtures/hostile.h"
#include "lockstate.h"
#include "rpc_support.h"
#include "rootside.h"
#include "rpcbackend.h"
#include "setup.h"

namespace {

// Everything in order: the only kind of evidence that may give "on".
Lock::Evidence proven() {
    Lock::Evidence e;
    e.configured = e.present = e.engineUp = e.engineTied = true;
    e.lockedIndex = e.currentIndex = 7;
    e.route = e.probe = e.table = e.unit = Lock::Check::Passed;
    return e;
}

// Every file under a folder with what it holds.
QMap<QString, QByteArray> tree(const QString &root) {
    QMap<QString, QByteArray> found;
    QDirIterator it(root, QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        QFile file(path);
        found.insert(path, QFileInfo(path).isFile() && file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray());
    }
    return found;
}

// JSON written with single quotes: moc can't read raw strings that hold quotes.
QByteArray json(const char *text) {
    return QByteArray(text).replace('\'', '"');
}

const QStringList kStates{"none", "down", "applying", "on", "noTraffic", "mismatch", "failed", "unverified"};

} // namespace

class ContractTests : public QObject {
    Q_OBJECT

private slots:
    void onNeedsEveryProof() {
        QCOMPARE(Lock::state(proven()), Lock::State::On);
        QCOMPARE(Lock::state(Lock::Evidence{}), Lock::State::None);
        const QList<std::function<void(Lock::Evidence &)>> breaks{
            [](auto &e) { e.configured = false; },     [](auto &e) { e.applying = true; },
            [](auto &e) { e.startFailed = true; },     [](auto &e) { e.present = false; },
            [](auto &e) { e.identityMatches = false; }, [](auto &e) { e.lockedIndex = 0; },
            [](auto &e) { e.currentIndex = 0; },       [](auto &e) { e.currentIndex = 8; },
            [](auto &e) { e.route = Lock::Check::Unknown; }, [](auto &e) { e.route = Lock::Check::Failed; },
            [](auto &e) { e.probe = Lock::Check::Unknown; }, [](auto &e) { e.probe = Lock::Check::Failed; },
            [](auto &e) { e.table = Lock::Check::Unknown; }, [](auto &e) { e.table = Lock::Check::Failed; },
            [](auto &e) { e.unit = Lock::Check::Unknown; }, [](auto &e) { e.unit = Lock::Check::Failed; },
            [](auto &e) { e.engineUp = false; },       [](auto &e) { e.engineTied = false; },
            [](auto &e) { e.exposed = true; }};
        for (int i = 0; i < breaks.size(); ++i) {
            Lock::Evidence e = proven();
            breaks[i](e);
            QVERIFY2(Lock::state(e) != Lock::State::On, qPrintable(QString::number(i)));
        }
    }

    // The second layer counts as much as the first.
    void onNeedsTheNftTable() {
        const auto read = [](const char *table) {
            return RootSide::readTunnelRecord(
                json("{'schema':1,'name':'nordtun','kind':'ovpn','ifindex':7,'v4':'10.0.0.2','state':'locked'")
                + table + "}");
        };
        for (const auto &[said, state] : {std::pair{",\"table\":true", Lock::State::On},
                                          std::pair{",\"table\":false", Lock::State::Failed},
                                          std::pair{",\"table\":\"yes\"", Lock::State::Unverified},
                                          std::pair{"", Lock::State::Unverified}}) {
            const auto record = read(said);
            QVERIFY(record.valid);
            Lock::Evidence e = proven();
            e.table = record.table;
            QCOMPARE(Lock::state(e), state);
        }
    }

    void aStaleTunnelRecordIsNeverOn() {
        const auto record = RootSide::readTunnelRecord(
            json("{'schema':1,'name':'wg0','kind':'wireguard','ifindex':7,'v4':'10.0.0.2','dns':[],'state':'locked'}"));
        QVERIFY(record.valid);
        Lock::Evidence e = proven();
        e.lockedIndex = record.ifindex;
        e.currentIndex = record.ifindex + 1; // the tunnel was made anew
        QCOMPARE(Lock::state(e), Lock::State::Mismatch);
        for (const QByteArray &bad : {QByteArray(), QByteArray("[]"), QByteArray("{}"), json("{'schema':2,'name':'wg0'}"),
                                json("{'schema':1,'name':'a b','kind':'wireguard','ifindex':7,'v4':'10.0.0.2','state':'locked'}"),
                                json("{'schema':1,'name':'wg0','kind':'tap','ifindex':7,'v4':'10.0.0.2','state':'locked'}"),
                                json("{'schema':1,'name':'wg0','kind':'tun','ifindex':0,'v4':'10.0.0.2','state':'locked'}"),
                                json("{'schema':1,'name':'wg0','kind':'tun','v4':'','state':'locked'}"),
                                json("{'schema':1,'name':'wg0','kind':'tun','ifindex':7,'v4':'x','state':'locked'}")})
            QVERIFY2(!RootSide::readTunnelRecord(bad).valid, bad.constData());
    }

    void hostileValuesNeverBecomeArguments() {
        for (const QString &name : hostileInterfaceNames()) {
            QVERIFY2(!RootSide::validInterfaceName(name), qPrintable(name));
            QVERIFY(RootSide::setupArguments(name, "/srv/a", false, {}).isEmpty());
            QVERIFY(RootSide::approveArguments(name).isEmpty());
        }
        for (const QString &folder : hostileFolders()) {
            QVERIFY2(!RootSide::validFolder(folder), qPrintable(folder));
            QVERIFY(RootSide::setupArguments("wg0", folder, false, {}).isEmpty());
            QVERIFY(RootSide::setupArguments("wg0", "/srv/a", true, folder).isEmpty());
            QVERIFY(RootSide::foldersArguments(folder, false, {}).isEmpty());
        }
        // Spaces and other scripts are ordinary folder names, passed whole.
        QCOMPARE(RootSide::setupArguments("wg0", "/home/someone/Möbel und Downloads", true, "/srv/--films"),
                 (QStringList{"setup", "--interface=wg0", "--downloads=/home/someone/Möbel und Downloads",
                              "--films=/srv/--films"}));
        QCOMPARE(RootSide::foldersArguments("/srv/a", false, "ignored"), (QStringList{"folders", "--downloads=/srv/a"}));
    }

    void onlyTunnelsPassTheAdvisoryCheck() {
        QTemporaryDir sys;
        const auto make = [&](const QString &name, const char *file, const char *contents) {
            QDir(sys.path()).mkpath(name);
            QVERIFY(write(sys.filePath(name + "/" + file), contents));
        };
        make("wg0", "uevent", "DEVTYPE=wireguard\nINTERFACE=wg0\n");
        make("tun0", "tun_flags", "0x1001\n");
        make("nordtun", "uevent", "DEVTYPE=ovpn\nINTERFACE=nordtun\n");
        make("tap0", "tun_flags", "0x1002\n");
        make("eth0", "uevent", "INTERFACE=eth0\n");
        for (const char *fine : {"wg0", "tun0", "nordtun", "absent0"})
            QVERIFY2(RootSide::interfaceProblem(fine, sys.path()).isEmpty(), fine);
        for (const char *bad : {"tap0", "eth0", "a b"})
            QVERIFY2(!RootSide::interfaceProblem(bad, sys.path()).isEmpty(), bad);
    }

    // In every scenario: "on" only with all of it behind it, and anything else
    // that runs is blocked.
    void everyScenarioKeepsTheRules() {
        for (const QString &scenario : FakeBackend::scenarios()) {
            Fake fake(scenario);
            const QByteArray at = scenario.toUtf8();
            const QString state = fake->vpn.lockState();
            QVERIFY2(kStates.contains(state), at);
            if (state == "on") {
                QVERIFY2(fake->vpn.connected() && fake->vpn.configured() && !fake->vpn.exposed(), at);
                QVERIFY2(fake->engine.state() == Engine::Ready || fake->engine.state() == Engine::Preparing, at);
                QVERIFY2(!fake->engine.vpnBlocked(), at);
            }
            const QJsonObject vpn = statusJson(*fake.session).value("vpn").toObject();
            const bool running = fake->engine.state() != Engine::Stopped && fake->engine.state() != Engine::Error;
            QCOMPARE(vpn.value("lockState").toString(), state);
            QCOMPARE(vpn.value("blocked").toBool(), running && state != "on");
            QCOMPARE(vpn.value("configured").toBool(), fake->vpn.configured());
            QCOMPARE(vpn.value("provider").toString(), fake->vpn.providerName());
            QCOMPARE(vpn.value("interface").toString(), fake->vpn.interfaceName());
            QCOMPARE(vpn.value("pendingApply").toBool(), fake->vpn.pendingApply());
            for (const QVariant &tunnel : fake->vpn.detected()) {
                QCOMPARE(tunnel.toMap().keys(),
                         (QStringList{"approved", "canConnect", "carriesPublicRoute", "connected", "interface", "kind",
                                      "location", "onDemand", "provider", "unusableReason", "usable"}));
                QCOMPARE(tunnel.toMap().value("usable").toBool(),
                         tunnel.toMap().value("unusableReason").toString().isEmpty());
            }
        }
    }

    void theScenariosShowWhatTheyName() {
        const QList<std::pair<QString, QString>> states{
            {"normal", "on"},          {"vpn-nord", "on"},       {"vpn-pending", "on"},     {"vpn-down", "down"},
            {"vpn-unmanaged", "down"}, {"exposed", "down"},      {"vpn-back", "mismatch"},  {"vpn-mismatch", "mismatch"},
            {"vpn-applying", "applying"}, {"vpn-notraffic", "noTraffic"}, {"vpn-failed", "failed"},
            {"vpn-unfiltered", "failed"},
            {"only-meshnet", "none"},  {"only-tailscale", "none"}, {"first-run-one", "none"}};
        for (const auto &[scenario, state] : states)
            QVERIFY2(Fake(scenario)->vpn.lockState() == state, qPrintable(scenario));
        QCOMPARE(Fake("first-run-one")->vpn.detected().size(), 1);
        QCOMPARE(Fake("first-run-many")->vpn.detected().size(), 4);
        QCOMPARE(Fake("first-run-none")->vpn.detected().size(), 0);
        QVERIFY(Fake("first-run-one")->setup.needsSetup());
        QVERIFY(!Fake("normal")->setup.needsSetup());
        QVERIFY(Fake("vpn-pending")->vpn.pendingApply());
        QVERIFY(Fake("vpn-applying")->vpn.applying());
        QVERIFY(!Fake("vpn-unmanaged")->vpn.canConnect());
        QVERIFY(Fake("folders-pending")->setup.foldersPendingApply());
        Fake ssd("ssd-minimal");
        QVERIFY(!ssd->engine.driveRemovable() && ssd->engine.driveName().isEmpty() && !ssd->setup.filmsEnabled());
    }

    // Where the lock isn't proven, nothing may look as if it were moving.
    void nothingMovesUnlessTheLockHolds() {
        for (const QString &scenario : FakeBackend::scenarios()) {
            Fake fake(scenario);
            if (fake->vpn.lockState() == "on")
                continue;
            QVERIFY2(fake->engine.downRate() == 0 && fake->engine.upRate() == 0, qPrintable(scenario));
            for (int i = 0; i < fake->torrents.count(); ++i) {
                const QVariantMap row = fake->torrents.row(i);
                QVERIFY2(row.value("downRate").toLongLong() == 0 && row.value("upRate").toLongLong() == 0
                             && row.value("peers").toInt() == 0,
                         qPrintable(scenario));
            }
        }
    }

    // A picker that rebuilds its list because it picked from it goes round in
    // circles.
    void pickingDoesNotChangeWhatWasDetected() {
        Fake fake("first-run-one");
        QSignalSpy listed(&fake->vpn, &Vpn::detectedChanged);
        fake->vpn.selectInterface("nordlynx");
        fake->vpn.detect();
        QCOMPARE(listed.size(), 0);
    }

    void cancellingPutsBackWhatWasThere() {
        Fake fake("vpn-cancelled");
        QSignalSpy applied(&fake->vpn, &Vpn::applyFinished);
        fake->vpn.applyLock();
        QCOMPARE(fake->vpn.lockState(), QString("applying"));
        QTRY_COMPARE(applied.size(), 1);
        QVERIFY(!applied.first().at(0).toBool());
        QCOMPARE(fake->vpn.lockState(), QString("on"));
        QCOMPARE(fake->vpn.interfaceName(), QString("surfshark0"));
        QVERIFY(fake->vpn.pendingApply());
    }

    void applyingAndSetupEndOn() {
        Fake pending("vpn-pending");
        pending->vpn.applyLock();
        QTRY_COMPARE(pending->vpn.lockState(), QString("on"));
        QCOMPARE(pending->vpn.interfaceName(), QString("nordlynx"));
        QVERIFY(!pending->vpn.pendingApply());

        Fake fresh("first-run-one");
        QSignalSpy finished(&fresh->setup, &Setup::setupFinished);
        fresh->vpn.selectInterface("nordlynx");
        QVERIFY(fresh->vpn.connected());
        fresh->setup.runSetup("nordlynx", "anything", "/home/demo/Downloads", false, {});
        QVERIFY(fresh->setup.applying());
        QTRY_COMPARE(finished.size(), 1);
        QVERIFY(finished.first().at(0).toBool());
        QVERIFY(!fresh->setup.needsSetup());
        QCOMPARE(fresh->vpn.lockState(), QString("on"));
    }

    // After Move to Movies the details don't wait for the next poll.
    void aMovedFilmShowsInTheDetailsAtOnce() {
        Fake fake;
        QString hash;
        for (int i = 0; i < fake->torrents.count(); ++i)
            if (fake->torrents.row(i).value("name").toString().startsWith("The.Paper"))
                hash = fake->torrents.row(i).value("hash").toString();
        fake->details.setHash(hash);
        QSignalSpy moved(&fake->movies, &Movies::moved);
        const QString wanted = "The Paper Lighthouse (2019)";
        fake->movies.move(hash, wanted);
        QTRY_COMPARE(moved.size(), 1);
        QCOMPARE(fake->details.info().value("name").toString(), wanted);
        QCOMPARE(fake->details.info().value("folder").toString(), moved.first().at(1).toString());
        QVERIFY(fake->torrents.get(hash).value("filed").toBool());
    }

    void theRealBackendAsksForTheDetailsWhenAFilmHasMoved() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        options.pollVisibleMs = options.pollHiddenMs = 600000; // only what the test asks for
        options.silentAfterMs = 600000; // a held poll is not a silent engine
        options.findDaemon = [](const QString &) { return qint64(0); };
        QVERIFY(QDir().mkpath(options.downloadDir));
        const QString hash(40, 'a');
        StandIn daemon;
        // Every poll begins with session_get: left unanswered, it holds that poll
        // there, and with it every later one.
        bool hold = false;
        daemon.answer = [&](const StandIn::Request &r) {
            if (hold && r.method == "session_get")
                return QByteArray();
            return StandIn::result(r, {{"torrents", QJsonArray{QJsonObject{{"hash_string", hash}, {"name", "film"}}}}});
        };
        QVERIFY(daemon.listen(options.socketPath));
        const auto detailRequests = [&] {
            int found = 0;
            for (const StandIn::Request &r : daemon.requests)
                found += r.params.value("fields").toArray().contains("creator");
            return found;
        };
        auto owned = std::make_unique<RpcBackend>(options);
        RpcBackend *backend = owned.get();
        Session session(std::move(owned));
        session.start();
        QTRY_VERIFY(session.isReady());
        session.details.setHash(hash);
        const auto pollNow = [&] { // as a window shown again does
            backend->setVisible(false);
            backend->setVisible(true);
        };
        // The network or the mounts can ask for a poll at any moment, so requests
        // are only counted while one is held.
        const auto holdAPoll = [&] {
            const int polls = daemon.count("session_get");
            hold = true;
            pollNow();
            return QTest::qWaitFor([&] { return daemon.count("session_get") > polls; });
        };
        QVERIFY(holdAPoll());
        const int asked = detailRequests();
        emit backend->movieMoved(hash, true, "/x", {});
        QTRY_COMPARE(detailRequests(), asked + 1); // no poll could have asked

        // From then on each poll asks once, as before.
        const int moved = detailRequests();
        const int polls = daemon.count("session_get");
        hold = false;
        daemon.stop(); // drops the held poll
        QVERIFY(daemon.listen(options.socketPath));
        pollNow();
        QTRY_VERIFY(detailRequests() > moved);
        QVERIFY(holdAPoll());
        const int finished = daemon.count("session_get") - polls - 1; // all but the held one
        QCOMPARE(detailRequests() - moved, finished);
    }

    // Setup is skipped with valid settings and an approved lock, and only then;
    // either way the settings stay as they were.
    void anApprovedLockAndSettingsSkipSetup_data() {
        QTest::addColumn<QByteArray>("config");
        QTest::addColumn<bool>("locked");
        QTest::addColumn<bool>("needsSetup");
        QTest::addColumn<bool>("films");
        const QByteArray plain = json("{'downloadDir':'/srv/demo/Downloads'}");
        const QByteArray films = json("{'downloadDir':'/srv/demo/Downloads','filmsEnabled':true}");
        QTest::newRow("fresh") << QByteArray() << false << true << false;
        QTest::newRow("settings, no lock") << plain << false << true << false;
        QTest::newRow("settings and lock") << plain << true << false << false;
        QTest::newRow("films on") << films << true << false << true;
        QTest::newRow("broken settings") << QByteArray("[") << true << true << false;
    }
    void anApprovedLockAndSettingsSkipSetup() {
        QFETCH(QByteArray, config);
        QFETCH(bool, locked);
        QFETCH(bool, needsSetup);
        QFETCH(bool, films);
        QTemporaryDir dir, root;
        if (!config.isEmpty())
            QVERIFY(write(dir.filePath("echo-torrent.json"), config));
        // An approved lock whose tunnel is away, so nothing of the host's is asked about.
        if (locked)
            QVERIFY(write(root.filePath("tunnel.json"),
                          json("{'schema':1,'name':'echotest0','kind':'wireguard','ifindex':0,'v4':'','state':'locked'}")));
        const auto before = tree(dir.path());
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        RpcOptions options = RpcOptions::fromEnvironment(true);
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QVERIFY(options.tunnelRecord.isEmpty()); // a moved directory has no lock
        options.tunnelRecord = root.filePath("tunnel.json");
        options.recordOwner = ::getuid();
        options.programs = {{}, {}, {}};
        options.findDaemon = [](const QString &) { return qint64(0); };
        options.keeperCommand.clear();

        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QCOMPARE(session.setup.needsSetup(), needsSetup);
        QCOMPARE(session.setup.filmsEnabled(), films);
        if (config.startsWith('{'))
            QCOMPARE(session.setup.downloadDir(), QString("/srv/demo/Downloads"));
        QCOMPARE(session.vpn.configured(), locked);
        QCOMPARE(session.vpn.lockState(), QString(locked ? "down" : "none"));
        QCOMPARE(session.vpn.interfaceName(), QString(locked ? "echotest0" : ""));

        // What isn't built yet refuses, and writes nothing.
        QSignalSpy setup(&session.setup, &Setup::setupFinished);
        session.setup.setDownloadDir("/srv/elsewhere");
        session.setup.runSetup("wg0", {}, "/srv/elsewhere", false, {});
        QCOMPARE(setup.size(), 1);
        QVERIFY(!setup.first().at(0).toBool());
        // A damaged settings file included: it stays where it is.
        QCOMPARE(tree(dir.path()), before);
    }
};

QTEST_GUILESS_MAIN(ContractTests)
#include "contract_tests.moc"
