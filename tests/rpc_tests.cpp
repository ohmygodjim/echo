// The RPC client and the real backend against a stand-in server.
#include <QCryptographicHash>
#include <QProcess>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>
#include <unistd.h>

#include "fixtures.h"
#include "names.h"
#include "pending.h"
#include "rpc_support.h"
#include "rpcbackend.h"
#include "rpcclient.h"

class RpcTests : public QObject {
    Q_OBJECT

private:
    static RpcReply ask(RpcClient &client, const QString &method = "session_get", int timeoutMs = 3000) {
        RpcReply reply;
        bool done = false;
        client.call(method, {}, timeoutMs, [&](const RpcReply &r) {
            reply = r;
            done = true;
        });
        [&] { QTRY_VERIFY_WITH_TIMEOUT(done, timeoutMs + 3000); }();
        return reply;
    }

    static QString hash() { return QString(40, 'a'); }

    static QJsonObject row(const QString &name, qint64 size) {
        return {{"hash_string", hash()},
                {"name", name},
                {"status", 4},
                {"percent_done", 0.0},
                {"size_when_done", size},
                {"left_until_done", size},
                {"metadata_percent_complete", 1.0},
                {"download_dir", ""},
                {"error", 0},
                {"eta", -1}};
    }

    // A daemon with these torrents, each one file named after it.
    struct Library {
        QList<QJsonObject> torrents;
        QByteArray operator()(const StandIn::Request &r) const {
            if (r.method == "session_get")
                return StandIn::result(r, {{"peer_port", 1}, {"lpd_enabled", false}, {"port_forwarding_enabled", false}});
            if (r.method != "torrent_get")
                return StandIn::result(r, {});
            QJsonArray found;
            for (const QJsonObject &t : torrents) {
                const QJsonArray ids = r.params.value("ids").toArray();
                if (!ids.isEmpty() && !ids.contains(t.value("hash_string")))
                    continue;
                QJsonObject copy = t;
                if (!copy.contains("files"))
                    copy.insert("files", QJsonArray{QJsonObject{{"name", t.value("name")},
                                                                {"length", t.value("size_when_done")}}});
                found << copy;
            }
            return StandIn::result(r, {{"torrents", found}});
        }
    };

    struct Spy {
        QSignalSpy actions;
        explicit Spy(Session &session) : actions(&session.engine, &Engine::actionFinished) {}
        bool ok(int i = 0) const { return actions.value(i).value(1).toBool(); }
        QString message(int i = 0) const { return actions.value(i).value(2).toString(); }
    };

    // A finished, seeding torrent of the given files in folder.
    static QJsonObject done(const QString &folder, const QString &name, const QStringList &files,
                            const QString &id = hash()) {
        QJsonObject t = row(name, 100);
        t.insert("hash_string", id);
        t.insert("download_dir", folder);
        t.insert("status", 6);
        t.insert("left_until_done", 0);
        t.insert("percent_done", 1.0);
        t.insert("have_valid", 100);
        t.insert("downloaded_ever", 100);
        QJsonArray list;
        for (const QString &file : files)
            list << QJsonObject{{"name", file}, {"length", 100}};
        t.insert("files", list);
        return t;
    }

    static bool makeFile(const QString &path) {
        return QDir().mkpath(QFileInfo(path).path()) && write(path, "data");
    }

    // What the probe is made to report about the engine.
    struct Engine_ {
        std::atomic<qint64> pid{QCoreApplication::applicationPid()};
        std::atomic<Probe::Tie> tie{Probe::Tie::Tied};
        std::atomic<bool> read{true};
    };
    static std::shared_ptr<Engine_> watch(RpcOptions &options) {
        auto engine = std::make_shared<Engine_>();
        options.findDaemon = [engine](const QString &) { return engine->pid.load(); };
        options.probeSockets = [engine](qint64, int) { return Probe::Sockets{engine->tie, engine->read}; };
        return engine;
    }

    static std::unique_ptr<Session> connected(const RpcOptions &options) {
        auto session = std::make_unique<Session>(std::make_unique<RpcBackend>(options));
        session->start();
        [&] { QTRY_VERIFY_WITH_TIMEOUT(session->isReady(), 10000); }();
        return session;
    }

private slots:
    void handlesTheSessionIdAndAReset() {
        QTemporaryDir dir;
        StandIn daemon;
        QVERIFY(daemon.listen(dir.filePath("s")));
        RpcClient client;
        client.setSocketPath(dir.filePath("s"));
        QVERIFY(ask(client).ok());
        QCOMPARE(daemon.requests.size(), 1);
        QCOMPARE(daemon.requests.first().sessionId, QByteArray("first"));
        // A restarted daemon has a new id, and refuses the old one.
        daemon.stop();
        QCOMPARE(ask(client).kind, RpcReply::Unreachable);
        daemon.sessionId = "second";
        QVERIFY(daemon.listen(dir.filePath("s")));
        QVERIFY(ask(client).ok());
        QCOMPARE(daemon.requests.last().sessionId, QByteArray("second"));
    }

    void timesOutAndSaysItMayHaveWorked() {
        QTemporaryDir dir;
        StandIn daemon;
        daemon.answer = [](const StandIn::Request &) { return QByteArray(); };
        QVERIFY(daemon.listen(dir.filePath("s")));
        RpcClient client;
        client.setSocketPath(dir.filePath("s"));
        const RpcReply reply = ask(client, "torrent_add", 300);
        QCOMPARE(reply.kind, RpcReply::Timeout);
        QVERIFY(reply.uncertain());
        // Never resent by the client.
        QCOMPARE(daemon.requests.size(), 1);
    }

    void survivesBadAnswers_data() {
        QTest::addColumn<QByteArray>("answer");
        QTest::addColumn<int>("kind");
        const auto row = [](const char *name, const QByteArray &answer, RpcReply::Kind kind) {
            QTest::newRow(name) << answer << int(kind);
        };
        row("not json", StandIn::http("<html>"), RpcReply::Malformed);
        row("not rpc", StandIn::http("{\"result\":{}}"), RpcReply::Malformed);
        row("another id", StandIn::http("{\"jsonrpc\":\"2.0\",\"id\":99,\"result\":{}}"), RpcReply::Malformed);
        row("no result", StandIn::http("{\"jsonrpc\":\"2.0\",\"id\":1}"), RpcReply::Malformed);
        row("server error", StandIn::http("oops", "500 Internal Server Error"), RpcReply::Malformed);
        row("409 without an id", StandIn::http("", "409 Conflict"), RpcReply::Malformed);
        row("409 for ever", StandIn::http("", "409 Conflict", "X-Transmission-Session-Id: no\r\n"),
            RpcReply::Malformed);
        row("huge", "HTTP/1.1 200 OK\r\nContent-Length: 999999999\r\n\r\n" + QByteArray(64 * 1024 * 1024 + 10, ' '),
            RpcReply::Malformed);
        row("cut short", "HTTP/1.1 200 OK\r\nContent-Length: 500\r\n\r\n{\"jso", RpcReply::Broken);
        row("refused", StandIn::http("{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":7,\"message\":\"no\","
                                     "\"data\":{\"error_string\":\"nope\"}}}"), RpcReply::Refused);
    }

    void survivesBadAnswers() {
        QFETCH(QByteArray, answer);
        QFETCH(int, kind);
        QTemporaryDir dir;
        StandIn daemon;
        daemon.sessionId = "";
        daemon.answer = [answer](const StandIn::Request &) { return answer; };
        QVERIFY(daemon.listen(dir.filePath("s")));
        RpcClient client;
        client.setSocketPath(dir.filePath("s"));
        const RpcReply reply = ask(client, "session_get", 1500);
        QCOMPARE(int(reply.kind), kind);
        if (reply.kind == RpcReply::Refused)
            QCOMPARE(reply.message, QString("nope"));
    }

    void isReadyAndStoppedWithNoDaemon() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        options.commandLine = true;
        Session session(std::make_unique<RpcBackend>(options));
        QSignalSpy ready(session.backend(), &Backend::ready);
        session.start();
        QTRY_COMPARE(ready.size(), 1);
        QCOMPARE(session.engine.state(), Engine::Stopped);
        QVERIFY(!session.vpn.locked());
        QVERIFY(!QFileInfo::exists(options.settingsFile()));
        Spy spy(session);
        session.engine.pauseAll();
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QTest::qWait(400);
        QCOMPARE(ready.size(), 1);
    }

    void judgesASilentDaemon() {
        RpcBackend::Signs s;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Stopped);
        s.unitFailed = true;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Error);
        s.starting = true;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Starting);
        s = {};
        s.alive = true;
        s.ageMs = 1000000;
        s.writing = true;
        s.silentMs = 600000;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Preparing);
        s.writing = false;
        s.wasPreparing = true;
        s.idleMs = 1000;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Preparing);
        s.idleMs = 600000;
        s.diskWait = true;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Preparing);
        s.wasPreparing = s.diskWait = false;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Error);
        s.silentMs = 5000;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Starting);
        s.badAnswer = true;
        QCOMPARE(RpcBackend::judge(s, 60000), Engine::Error);
    }

    // The daemon goes quiet while it blank-fills a file.
    void showsPreparingWithAnHonestPercentage() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const QString file = dir.filePath("dl/film.bin");
        // Writes like a blank-fill: one file, growing, held open.
        QProcess writer;
        writer.start("sh", {"-c", "exec 3>\"$1\"; read go; while :; do head -c 20000 /dev/zero >&3; sleep 0.1; done",
                            "sh", file});
        QVERIFY(writer.waitForStarted());

        RpcOptions options = throwawayOptions(dir.path());
        options.commandLine = true;
        options.findDaemon = [pid = writer.processId()](const QString &) { return qint64(pid); };
        QJsonObject torrent = row("film.bin", 10 * 1000 * 1000);
        torrent.insert("download_dir", options.downloadDir);
        StandIn daemon;
        const Library library{{torrent}};
        bool frozen = false;
        daemon.answer = [&](const StandIn::Request &r) { return frozen ? QByteArray() : library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QCOMPARE(session->engine.state(), Engine::Ready);
        QCOMPARE(session->torrents.count(), 1);

        frozen = true;
        writer.write("go\n");
        QTRY_COMPARE_WITH_TIMEOUT(session->engine.state(), Engine::Preparing, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(session->engine.prepareProgress() > 0, 5000);
        QVERIFY(session->engine.prepareProgress() < 1);
        QVERIFY(session->engine.stateText().contains('%'));
        QCOMPARE(session->torrents.row(0).value("state").toString(), QString("preparing"));
        // Longer than the grace: still preparing, never stopped or an error.
        QTest::qWait(2500);
        QCOMPARE(session->engine.state(), Engine::Preparing);

        // Once the process is gone, and only then, it is stopped.
        writer.kill();
        writer.waitForFinished();
        daemon.stop();
        QTRY_COMPARE_WITH_TIMEOUT(session->engine.state(), Engine::Stopped, 5000);
        QCOMPARE(session->torrents.count(), 0);
    }

    // The command line is a process of its own, meeting the freeze cold.
    void theCommandLineAnswersWhilePreparing() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QDir(dir.path()).mkpath("c/engine");
        // A shell by the daemon's name, with its -g, writing like a blank-fill.
        const QString daemonName = dir.filePath("echo-torrent-engine");
        QVERIFY(QFile::link("/bin/bash", daemonName));
        QProcess writer;
        writer.start(daemonName, {"-c", "exec 3>\"$3\"; while :; do head -c 20000 /dev/zero >&3; sleep 0.1; done",
                                  "x", "-g", dir.filePath("c/engine"), dir.filePath("dl/film.bin")});
        QVERIFY(writer.waitForStarted());
        QVERIFY(write(dir.filePath("c/echo-torrent.json"), "{\"downloadDir\": \"" + dir.filePath("dl").toUtf8() + "\"}"));
        QVERIFY(write(dir.filePath("c/engine/settings.json"),
                      "{\"rpc-bind-address\": \"unix:" + dir.filePath("s").toUtf8() + "\"}"));
        StandIn daemon;
        daemon.answer = [](const StandIn::Request &) { return QByteArray(); };
        QVERIFY(daemon.listen(dir.filePath("s")));

        QProcess echoTorrent;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove("ECHO_APP_FAKE");
        env.insert("HOME", dir.path());
        env.insert("ECHO_APP_CONFIG_DIR", dir.filePath("c"));
        echoTorrent.setProcessEnvironment(env);
        QElapsedTimer timer;
        timer.start();
        echoTorrent.start(ECHO_APP_BINARY, {"status"});
        QTRY_COMPARE_WITH_TIMEOUT(echoTorrent.state(), QProcess::NotRunning, 15000);
        writer.kill();
        writer.waitForFinished();
        QCOMPARE(echoTorrent.exitCode(), 0);
        QVERIFY2(timer.elapsed() < 8000, qPrintable(QString::number(timer.elapsed())));
        const QJsonObject status = QJsonDocument::fromJson(echoTorrent.readAllStandardOutput()).object();
        QCOMPARE(status.value("engine").toString(), QString("preparing"));
    }

    void isNeverStoppedWhileTheProcessLives() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QProcess idle;
        idle.start("sleep", {"60"});
        QVERIFY(idle.waitForStarted());
        RpcOptions options = throwawayOptions(dir.path());
        options.commandLine = true;
        options.findDaemon = [pid = idle.processId()](const QString &) { return qint64(pid); };
        StandIn daemon;
        daemon.answer = [](const StandIn::Request &) { return QByteArray(); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QCOMPARE(session->engine.state(), Engine::Starting);
        QTRY_COMPARE_WITH_TIMEOUT(session->engine.state(), Engine::Error, 6000);
        QVERIFY(idle.state() == QProcess::Running);
        idle.kill();
        idle.waitForFinished();
    }

    void rereadsAfterAnAddWithNoAnswer_data() {
        QTest::addColumn<bool>("happened");
        QTest::newRow("it had worked") << true;
        QTest::newRow("it had not") << false;
    }

    void rereadsAfterAnAddWithNoAnswer() {
        QFETCH(bool, happened);
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_add")
                return library(r);
            if (happened)
                library.torrents = {row("x", 100)};
            return QByteArray();
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->engine.state(), Engine::Ready);
        Spy spy(*session);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=x");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QCOMPARE(spy.ok(), happened);
        QCOMPARE(daemon.count("torrent_add"), 1);
        // Asked again, the list is read first and nothing is sent twice.
        if (happened) {
            session->engine.addMagnet("magnet:?xt=urn:btih:" + hash());
            QTRY_COMPARE(spy.actions.size(), 2);
            QVERIFY(!spy.ok(1));
            QCOMPARE(daemon.count("torrent_add"), 1);
        }
    }

    void rereadsAfterARemoveWithNoAnswer() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{row("x", 100)}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_remove")
                return library(r);
            library.torrents.clear();
            return QByteArray();
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.remove(hash(), false);
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_remove"), 1);
        QTRY_COMPARE(session->torrents.count(), 0);
    }

    void showsUntrustedTextPlainly() {
        QCOMPARE(RpcBackend::plain(QString::fromUtf8("a\nb\x1b[31m\xe2\x80\xae" "c")), QString("a b[31mc"));
        QCOMPARE(RpcBackend::plain(QString(5000, 'x')).size(), 500);
    }

    void refusesWhileTheDriveIsAway() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        options.downloadDir = "/run/media/nobody/NOSUCHDRIVE/dl";
        options.downloadMount = "/run/media/nobody/NOSUCHDRIVE";
        watch(options);
        Library library{{row("x", 100)}};
        library.torrents[0].insert("download_dir", options.downloadDir);
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        QVERIFY(!session->engine.driveMounted());
        QCOMPARE(session->engine.driveName(), QString("NOSUCHDRIVE"));
        QVERIFY(session->engine.stateText().contains("NOSUCHDRIVE"));
        QCOMPARE(session->torrents.row(0).value("state").toString(), QString("error"));
        // It was already running when Echo looked: stopped, not left to write.
        QTRY_VERIFY(daemon.count("torrent_stop") > 0);
        Spy spy(*session);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'b'));
        session->torrents.resume(hash());
        session->engine.resumeAll();
        QTRY_COMPARE(spy.actions.size(), 3);
        for (int i = 0; i < 3; ++i) {
            QVERIFY(!spy.ok(i));
            QVERIFY(spy.message(i).contains("NOSUCHDRIVE"));
        }
        QCOMPARE(daemon.count("torrent_add") + daemon.count("torrent_start"), 0);
        QVERIFY(!QFileInfo::exists(options.downloadDir));
    }

    void keepsWhatIsOpenedUntilTheEngineIsThere() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        auto engine = watch(options);
        engine->pid = 0; // nothing running yet
        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QCOMPARE(session.engine.state(), Engine::Stopped);
        Spy spy(session);
        const QString magnet = "magnet:?xt=urn:btih:" + hash() + "&dn=First";
        const QByteArray info = "d6:lengthi1e4:name6:Seconde";
        const QString second = QString::fromLatin1(QCryptographicHash::hash(info, QCryptographicHash::Sha1).toHex());
        QVERIFY(write(dir.filePath("s.torrent"), "d4:info" + info + "e"));
        session.engine.addMagnet(magnet);
        session.engine.addFile(QUrl::fromLocalFile(dir.filePath("s.torrent")));
        session.engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'c'));
        QTRY_COMPARE(session.torrents.count(), 3);
        QCOMPARE(session.torrents.get(hash()).value("pending").toBool(), true);
        QCOMPARE(session.torrents.get(hash()).value("name").toString(), QString("First"));
        QCOMPARE(session.torrents.get(second).value("state").toString(), QString("queued"));
        QCOMPARE(spy.actions.size(), 0);
        session.torrents.pause(second);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        spy.actions.clear();
        // A browser's temporary file may be gone by then.
        QVERIFY(QFile::remove(dir.filePath("s.torrent")));
        session.torrents.remove(QString(40, 'c'), true);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(spy.ok());
        QCOMPARE(session.torrents.count(), 2);

        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_add")
                return library(r);
            const bool file = r.params.contains("metainfo");
            QJsonObject t = row(file ? "Second" : "First", 100);
            t.insert("hash_string", file ? second : hash());
            library.torrents << t;
            return StandIn::result(r, {{"torrent_added", t}});
        };
        engine->pid = QCoreApplication::applicationPid();
        QVERIFY(daemon.listen(options.socketPath));
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 3, 10000);
        QVERIFY(spy.ok(1) && spy.ok(2));
        QTRY_VERIFY(!session.torrents.get(hash()).value("pending").toBool()
                    && !session.torrents.get(second).value("pending").toBool());
        QCOMPARE(session.torrents.count(), 2);
        QTest::qWait(400);
        QCOMPARE(daemon.count("torrent_add"), 2);
    }

    // The daemon froze since the last poll: nothing was sent, nothing is lost.
    void keepsAnAddMetByASilentDaemon() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        Library library;
        StandIn daemon;
        bool frozen = false;
        daemon.answer = [&](const StandIn::Request &r) {
            if (frozen)
                return QByteArray();
            if (r.method == "torrent_add")
                library.torrents = {row("x", 100)};
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->engine.state(), Engine::Ready);
        Spy spy(*session);
        frozen = true;
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=x");
        QTRY_VERIFY_WITH_TIMEOUT(session->torrents.get(hash()).value("pending").toBool(), 5000);
        QCOMPARE(spy.actions.size(), 0);
        frozen = false;
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 30000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_add"), 1);
    }

    // Nothing new goes to a folder guessed at; what runs is left alone.
    void addsNothingWithABrokenConfig() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        options.configBroken = true;
        Library library{{row("x", 100)}};
        library.torrents[0].insert("download_dir", options.downloadDir);
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        QVERIFY(session->engine.stateText().contains("could not read its settings file"));
        Spy spy(*session);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'b'));
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QCOMPARE(daemon.count("torrent_add") + daemon.count("torrent_stop"), 0);
        QVERIFY(!QFileInfo::exists(options.settingsFile()));
    }

    // Refusing would leave the user with a file to edit by hand.
    void setsUnsafeSettingsRightBeforeStartingTheEngine() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QDir(dir.path()).mkpath("c/engine");
        RpcOptions options = throwawayOptions(dir.path());
        options.startCommand = {"touch", dir.filePath("started")};
        for (const QByteArray &settings : {QByteArray("{}"), QByteArray("not json"),
                                           QByteArray("{\"lpd-enabled\":false,\"lpd_enabled\":true}")}) {
            QFile::remove(dir.filePath("started"));
            QVERIFY(write(options.settingsFile(), settings));
            Session session(std::make_unique<RpcBackend>(options));
            session.start();
            QTRY_VERIFY(session.isReady());
            session.engine.startEngine();
            QTRY_VERIFY(QFileInfo::exists(dir.filePath("started")));
            QCOMPARE(unsafeEngineSetting(options), QString());
        }
    }

    void startsNoEngineWhoseUnsafeSettingsCantBeReplaced() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QDir(dir.path()).mkpath("c/engine");
        RpcOptions options = throwawayOptions(dir.path());
        options.startCommand = {"touch", dir.filePath("started")};
        QVERIFY(write(options.settingsFile(), "{}"));
        QVERIFY(QFile::setPermissions(options.engineDir, QFile::ReadOwner | QFile::ExeOwner));
        {
            Session session(std::make_unique<RpcBackend>(options));
            session.start();
            QTRY_VERIFY(session.isReady());
            Spy spy(session);
            session.engine.startEngine();
            QTRY_COMPARE(spy.actions.size(), 1);
            QVERIFY(!spy.ok());
            QVERIFY(!QFileInfo::exists(dir.filePath("started")));
        }
        QFile::setPermissions(options.engineDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    }

    void dropsTheLockWhenItCanNoLongerBeSeen() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QTcpServer peer;
        QVERIFY(peer.listen(QHostAddress::LocalHost));
        RpcOptions options = throwawayOptions(dir.path());
        options.commandLine = true;
        options.findDaemon = [](const QString &) { return qint64(QCoreApplication::applicationPid()); };
        const int port = peer.serverPort();
        StandIn daemon;
        bool frozen = false;
        daemon.answer = [&](const StandIn::Request &r) {
            if (frozen)
                return QByteArray();
            if (r.method == "session_get")
                return StandIn::result(r, {{"peer_port", port}, {"lpd_enabled", false},
                                           {"port_forwarding_enabled", false}});
            return StandIn::result(r, {{"torrents", QJsonArray{}}});
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_VERIFY(session->vpn.locked());
        frozen = true;
        QUdpSocket elsewhere;
        QVERIFY(elsewhere.bind(QHostAddress::AnyIPv4, 0));
        QTRY_VERIFY_WITH_TIMEOUT(!session->vpn.locked(), 5000);
    }

    void seesSharedFilesThroughAnotherPath() {
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/T/a.bin")));
        QVERIFY(QFile::link(dir.filePath("dl"), dir.filePath("alias")));
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "T", {"T/a.bin"}),
                         done(dir.filePath("alias"), "T", {"T/a.bin"}, QString(40, 'b'))}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 2);
        Spy spy(*session);
        session->torrents.remove(hash(), true);
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY2(spy.message().contains("Another torrent"), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_stop") + daemon.count("torrent_remove"), 0);
    }

    // A torrent called what the film library is called.
    void neverRenamesTheLibraryAway() {
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/Movies/a.mkv")));
        RpcOptions options = throwawayOptions(dir.path());
        options.moviesDir = options.downloadDir + "/Movies";
        Library library{{done(options.downloadDir, "Movies", {"Movies/a.mkv"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->movies.move(hash(), "A Film");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY(!spy.ok());
        QCOMPARE(daemon.count("torrent_rename_path") + daemon.count("torrent_set_location"), 0);
    }

    // The film's folder is taken before the daemon is asked, so nothing that
    // turns up in between is written over; a move that fails gives it back.
    void claimsTheFolderBeforeMovingIntoIt() {
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/Film/a.mkv")));
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "Film", {"Film/a.mkv"})}};
        StandIn daemon;
        bool claimed = false;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_set_location")
                return library(r);
            claimed = QFileInfo(options.moviesDir + "/Film").isDir();
            return StandIn::http(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", r.id},
                                                           {"error", QJsonObject{{"message", "no"}}}})
                                     .toJson());
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->movies.move(hash(), "Film");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY(!spy.ok());
        QVERIFY(claimed);
        QVERIFY(!QFileInfo::exists(options.moviesDir + "/Film"));
        QVERIFY(QFileInfo::exists(dir.filePath("dl/Film/a.mkv")));
    }

    // A running torrent is stopped after its move, and the outcome says both
    // what stayed behind and whether that stop worked.
    void saysWhatAMoveLeftBehindAndWhetherItPaused_data() {
        QTest::addColumn<bool>("stops");
        QTest::newRow("paused") << true;
        QTest::newRow("the engine refuses to pause") << false;
    }

    void saysWhatAMoveLeftBehindAndWhetherItPaused() {
        QFETCH(bool, stops);
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/Film/a.mkv")));
        QVERIFY(makeFile(dir.filePath("dl/Film/mine.srt")));
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "Film", {"Film/a.mkv"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_set_location") {
                const QString to = r.params.value("location").toString();
                QDir().mkpath(to + "/Film");
                QFile::rename(dir.filePath("dl/Film/a.mkv"), to + "/Film/a.mkv");
                library.torrents[0].insert("download_dir", to);
                return StandIn::result(r, {});
            }
            if (r.method == "torrent_stop") {
                if (!stops)
                    return StandIn::http(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", r.id},
                                                                   {"error", QJsonObject{{"message", "no"}}}})
                                             .toJson());
                library.torrents[0].insert("status", 0);
                return StandIn::result(r, {});
            }
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        QSignalSpy moved(&session->movies, &Movies::moved);
        session->movies.move(hash(), "Film");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        // The files did move, whatever became of the pause.
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(moved.size(), 1);
        QVERIFY(QFileInfo::exists(options.moviesDir + "/Film/a.mkv"));
        QVERIFY(spy.message().startsWith("Moved to " + options.moviesDir + "/Film"));
        QVERIFY2(spy.message().contains("stayed in " + options.downloadDir + "/Film"), qPrintable(spy.message()));
        QCOMPARE(spy.message().contains("may still be seeding"), !stops);
        QCOMPARE(daemon.count("torrent_start"), 0);
    }

    // The daemon answers success for a rename onto an existing name and moves
    // nothing, so the disk is read again before going on.
    void isNotFooledByARenameThatDidNothing() {
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/Film.2001/a.mkv")));
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "Film.2001", {"Film.2001/a.mkv"})}};
        StandIn daemon;
        QStringList asked;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_rename_path") {
                asked << r.params.value("name").toString();
                library.torrents[0].insert("name", asked.last());
                return StandIn::result(r, {});
            }
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->movies.move(hash(), "Film (2001)");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY(!spy.ok());
        QVERIFY2(spy.message().contains("nothing was moved"), qPrintable(spy.message()));
        QCOMPARE(asked, (QStringList{"Film (2001)", "Film.2001"})); // and the name put back
        QCOMPARE(daemon.count("torrent_set_location"), 0);
        QVERIFY(QFileInfo::exists(dir.filePath("dl/Film.2001/a.mkv")));
        QVERIFY(!QFileInfo::exists(options.moviesDir + "/Film (2001)"));
    }

    // A single film filed into the library goes by the folder made for it, and
    // trashing it takes that folder along only when nothing is left in it.
    void namesAndTidiesAFiledFilm_data() {
        QTest::addColumn<QString>("folder");
        QTest::addColumn<QString>("also"); // something else in the folder
        QTest::addColumn<bool>("link");
        QTest::addColumn<bool>("goes");
        QTest::addColumn<bool>("made"); // Echo's record that it made it
        QTest::newRow("Echo's own name") << "Film (2001) (1080p)" << "" << false << true << true;
        QTest::newRow("a name typed at the move") << "My film night" << "" << false << true << true;
        QTest::newRow("made by somebody else") << "Film (2001)" << "" << false << false << false;
        QTest::newRow("not empty") << "Film (2001) (1080p)" << "notes.txt" << false << false << true;
        QTest::newRow("a link") << "Film (2001) (1080p)" << "" << true << false << true;
    }
    void namesAndTidiesAFiledFilm() {
        QFETCH(QString, folder);
        QFETCH(QString, also);
        QFETCH(bool, link);
        QFETCH(bool, goes);
        QFETCH(bool, made);
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        const QString film = options.moviesDir + "/" + folder, bin = dir.path() + "/bin";
        const QString real = link ? options.moviesDir + "/elsewhere" : film;
        QVERIFY(QDir().mkpath(bin) && QDir().mkpath(options.downloadDir) && makeFile(real + "/old.name.mkv"));
        if (link)
            QVERIFY(QFile::link(real, film));
        if (!also.isEmpty())
            QVERIFY(makeFile(real + "/" + also));
        options.moveToTrash = [bin](const QString &path, QString *to) {
            *to = bin + "/" + QFileInfo(path).fileName();
            return QFile::rename(path, *to);
        };
        if (made)
            QVERIFY(Names::Store(options.configDir).update([&](Names::State &s) { s.made.insert(hash(), folder); }));
        Library library{{done(film, "old.name.mkv", {"old.name.mkv"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            if (r.method == "torrent_stop")
                library.torrents[0].insert("status", 0);
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        QTRY_COMPARE(session->torrents.get(hash()).value("name").toString(), folder);
        Spy spy(*session);
        session->torrents.remove(hash(), true);
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        if (!link)
            QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(QFileInfo::exists(film), !goes);
        QVERIFY(QFileInfo(options.moviesDir).isDir() && QFileInfo(options.downloadDir).isDir());
    }

    // The details are headed as the row is: by the folder a single film went to.
    void headsTheDetailsWithAFiledFilmsName() {
        QTemporaryDir dir;
        const RpcOptions base = throwawayOptions(dir.path());
        Library library{{done(base.moviesDir + "/A Film (2019)", "a.mkv", {"a.mkv"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(base.socketPath));
        RpcOptions options = base;
        watch(options);
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        session->details.setHash(hash());
        QTRY_COMPARE(session->details.info().value("name").toString(), QString("A Film (2019)"));
        QCOMPARE(session->torrents.get(hash()).value("name").toString(), QString("A Film (2019)"));
    }

    // The helper has no window: the open one says what it sent.
    void saysWhatTheHelperAdded() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        QDir().mkpath(options.downloadDir);
        auto engine = watch(options);
        engine->tie = Probe::Tie::Unknown; // so the window holds it
        engine->read = false;
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->engine.state(), Engine::Ready);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=x");
        QTRY_COMPARE(PendingList::read(options.configDir).size(), 1);
        Spy spy(*session);
        // As the helper does: sends it, then takes it off the list.
        library.torrents = {row("x", 100)};
        QVERIFY(PendingList::update(options.configDir, [](QList<PendingList::Entry> &list) { list.clear(); }));
        QTRY_COMPARE(spy.actions.size(), 1);
        QCOMPARE(spy.actions.first().at(0).toString(), QString("add"));
        QVERIFY(spy.ok());
        QCOMPARE(spy.message(), QString("Added x"));
    }

    // A v2-only link has no hash of its own to remove it by until the engine
    // names it, so the removal waits for that.
    void removingWhatIsStillOnItsWayWaits_data() {
        QTest::addColumn<bool>("elsewhere");
        QTest::addColumn<bool>("gone");
        QTest::newRow("being sent here") << false << false;
        QTest::newRow("another process is sending") << true << false;
        QTest::newRow("another process sent it") << true << true;
    }
    void removingWhatIsStillOnItsWayWaits() {
        QFETCH(bool, elsewhere);
        QFETCH(bool, gone);
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        QDir().mkpath(options.downloadDir);
        auto engine = watch(options);
        if (elsewhere) {
            engine->tie = Probe::Tie::Unknown;
            engine->read = false;
        }
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_add") {
                library.torrents = {row("x", 100)};
                return StandIn::result(r, {{"torrent_added", row("x", 100)}});
            }
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto owned = std::make_unique<RpcBackend>(options);
        RpcBackend *backend = owned.get();
        Session session(std::move(owned));
        session.start();
        QTRY_VERIFY(session.isReady());
        QTRY_COMPARE(session.engine.state(), Engine::Ready);
        const QString magnet = "magnet:?xt=urn:btmh:1220" + QString(64, 'b') + "&dn=x";
        std::shared_ptr<void> claim;
        if (elsewhere) {
            session.engine.addMagnet(magnet); // held, since nothing is tied
            claim = PendingList::claim(options.configDir);
            QVERIFY(claim);
        }
        Spy spy(session);
        if (!elsewhere)
            session.engine.addMagnet(magnet);
        backend->remove("pending-1", false);
        for (const QList<QVariant> &action : std::as_const(spy.actions))
            QVERIFY(action.at(0).toString() != "remove");
        // Sent by the other one: which torrent it became can't be told.
        if (gone) {
            QVERIFY(PendingList::update(options.configDir, [](QList<PendingList::Entry> &list) { list.clear(); }));
            claim.reset();
            QTRY_VERIFY_WITH_TIMEOUT(std::any_of(spy.actions.cbegin(), spy.actions.cend(), [](const QList<QVariant> &a) {
                return a.at(0).toString() == "remove" && !a.at(1).toBool();
            }), 8000);
            return;
        }
        claim.reset();
        const auto removed = [&] {
            for (const QList<QVariant> &action : std::as_const(spy.actions))
                if (action.at(0).toString() == "remove")
                    return action.at(1).toBool();
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(removed(), 8000);
        QCOMPARE(daemon.count("torrent_remove"), elsewhere ? 0 : 1);
        QTRY_COMPARE(session.torrents.count(), 0);
        QVERIFY(PendingList::read(options.configDir).isEmpty());
    }

    // The only way a folder gets on that record.
    void writesDownTheFolderItMadeForAFilm() {
        QTemporaryDir dir;
        QVERIFY(makeFile(dir.filePath("dl/a.mkv")));
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "a.mkv", {"a.mkv"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_stop")
                library.torrents[0].insert("status", 0);
            if (r.method == "torrent_start")
                library.torrents[0].insert("status", 6);
            if (r.method == "torrent_set_location") {
                const QString to = r.params.value("location").toString();
                QFile::rename(dir.filePath("dl/a.mkv"), to + "/a.mkv");
                library.torrents[0].insert("download_dir", to);
            }
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        RpcOptions watched = options;
        watch(watched);
        auto session = connected(watched);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->movies.move(hash(), "A Film");
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(Names::Store(options.configDir).read().made.value(hash()), QString("A Film"));
    }

    // The helper sent it a moment ago, and the window hasn't looked since:
    // removing it takes it out of the engine, keeping or trashing as asked.
    void removesWhatTheHelperJustSent_data() {
        QTest::addColumn<bool>("trash");
        QTest::newRow("keeping the files") << false;
        QTest::newRow("to the trash") << true;
    }
    void removesWhatTheHelperJustSent() {
        QFETCH(bool, trash);
        QTemporaryDir dir;
        const QString bin = dir.path() + "/bin";
        RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(QDir().mkpath(bin) && makeFile(options.downloadDir + "/x"));
        options.moveToTrash = [bin](const QString &path, QString *to) {
            *to = bin + "/" + QFileInfo(path).fileName();
            return QFile::rename(path, *to);
        };
        auto engine = watch(options);
        engine->tie = Probe::Tie::Exposed; // so the window itself holds it
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            if (r.method == "torrent_stop")
                library.torrents[0].insert("status", 0);
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->engine.state(), Engine::Ready);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=x");
        QTRY_COMPARE(session->torrents.count(), 1);
        // As the helper does it: the engine has it, the list on disk doesn't.
        library.torrents << done(options.downloadDir, "x", {"x"});
        QVERIFY(PendingList::update(options.configDir, [](QList<PendingList::Entry> &list) { list.clear(); }));
        Spy spy(*session);
        session->torrents.remove(hash(), trash);
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 8000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_remove"), 1);
        QCOMPARE(QFileInfo::exists(options.downloadDir + "/x"), !trash);
        QTRY_COMPARE(session->torrents.count(), 0);
        QCOMPARE(daemon.count("torrent_add"), 0);
    }

    // A list asked for before an add may not have the torrent yet: its row
    // stays meanwhile.
    void keepsTheRowOfWhatWasJustAdded() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_add")
                return StandIn::result(r, {{"torrent_added", row("x", 100)}});
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->engine.state(), Engine::Ready);
        Spy spy(*session);
        QSignalSpy gone(&session->torrents, &QAbstractItemModel::rowsRemoved);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=x");
        QTRY_COMPARE(spy.actions.size(), 1);
        const int asked = daemon.count("torrent_get");
        QTRY_VERIFY(daemon.count("torrent_get") > asked);
        QCOMPARE(session->torrents.count(), 1);
        QCOMPARE(gone.size(), 0);
        // It really isn't there: the row goes after a few looks.
        QTRY_COMPARE_WITH_TIMEOUT(session->torrents.count(), 0, 8000);
    }

    void opensTheFolderWithoutWaitingForTheDrive() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QVERIFY(write(dir.filePath("xdg-open"), "#!/bin/sh\nprintf '%s' \"$1\" > \"" + dir.path().toUtf8() + "/opened\"\n"));
        QFile::setPermissions(dir.filePath("xdg-open"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const RpcOptions options = throwawayOptions(dir.path());
        Library library{{done(options.downloadDir, "x", {"x"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", dir.path().toUtf8() + ":" + path);
        session->torrents.openFolder(hash());
        // The drive is looked at off this thread, so the answer comes later.
        QCOMPARE(spy.actions.size(), 0);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QTRY_VERIFY(QFileInfo(dir.filePath("opened")).size() > 0);
        qputenv("PATH", path);
        QFile opened(dir.filePath("opened"));
        QVERIFY(opened.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(opened.readAll()), options.downloadDir);
    }

    // Closing the window forgets nothing; the command line lists what waits
    // but leaves the sending to the window.
    void whatWaitsSurvivesReopening() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const RpcOptions options = throwawayOptions(dir.path());
        const QByteArray info = "d6:lengthi1e4:name4:Kepte";
        const QString second = QString::fromLatin1(QCryptographicHash::hash(info, QCryptographicHash::Sha1).toHex());
        QVERIFY(write(dir.filePath("s.torrent"), "d4:info" + info + "e"));
        {
            Session session(std::make_unique<RpcBackend>(options));
            session.start();
            // Handed over before it is ready, as a launch with a link does.
            session.open({"magnet:?xt=urn:btih:" + hash() + "&dn=First", dir.filePath("s.torrent")});
            QTRY_COMPARE(session.torrents.count(), 2);
        }
        QVERIFY(QFile::remove(dir.filePath("s.torrent")));
        const QString kept = options.configDir + "/pending.json";
        QCOMPARE(QFileInfo(kept).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFileDevice::Permissions());

        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_add")
                return library(r);
            const bool file = r.params.contains("metainfo");
            QJsonObject t = row(file ? "Kept" : "First", 100);
            t.insert("hash_string", file ? second : hash());
            library.torrents << t;
            // An earlier run had already got the first one in.
            return StandIn::result(r, {{file ? "torrent_added" : "torrent_duplicate", t}});
        };
        QVERIFY(daemon.listen(options.socketPath));
        {
            RpcOptions line = options;
            line.commandLine = true;
            auto session = connected(line);
            QTRY_COMPARE(session->torrents.count(), 2);
            QVERIFY(session->torrents.get(second).value("pending").toBool());
            QTest::qWait(400);
            QCOMPARE(daemon.count("torrent_add"), 0);
        }
        RpcOptions window = options;
        watch(window);
        Session session(std::make_unique<RpcBackend>(window));
        Spy spy(session);
        session.start();
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 2, 10000);
        QVERIFY(spy.ok(0) && spy.ok(1));
        QCOMPARE(daemon.count("torrent_add"), 2);
        QTRY_VERIFY(!QFileInfo::exists(kept));
        QTRY_COMPARE(session.torrents.count(), 2);
    }

    void setsABrokenListOfWaitingAside() {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("c");
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(write(options.configDir + "/pending.json", "not json"));
        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QCOMPARE(session.torrents.count(), 0);
        QVERIFY(QFileInfo::exists(options.configDir + "/pending.json.broken"));
    }

    // Only what Echo would have sent goes to the daemon from that file.
    void sendsNoPathFromTheWaitingList() {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("c");
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(write(options.configDir + "/pending.json",
                      "[{\"name\":\"x\",\"magnet\":\"http://example.org/x.torrent\"},"
                      "{\"name\":\"y\",\"magnet\":\"/etc/passwd\"}]"));
        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QCOMPARE(session.torrents.count(), 0);
    }

    void trashingWhatNeverDownloadedLeavesTheFiles() {
        QTemporaryDir dir;
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(makeFile(options.downloadDir + "/Theirs"));
        QJsonObject t = done(options.downloadDir, "Theirs", {"Theirs"});
        t.insert("downloaded_ever", 0);
        t.insert("have_valid", 0);
        Library library{{t}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.remove(hash(), true);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QVERIFY2(spy.message().contains("no files were touched"), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_remove"), 1);
        QVERIFY(QFileInfo::exists(options.downloadDir + "/Theirs"));
    }

    void trashingFilesThatWereThereBeforeSaysTheyWereKept() {
        QTemporaryDir dir;
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(makeFile(options.downloadDir + "/Theirs"));
        QJsonObject t = done(options.downloadDir, "Theirs", {"Theirs"});
        t.insert("downloaded_ever", 0);
        t.insert("have_valid", 500);
        Library library{{t}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.remove(hash(), true);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QVERIFY2(spy.message().contains("there before Echo, so they were kept"), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_remove"), 1);
        QVERIFY(QFileInfo::exists(options.downloadDir + "/Theirs"));
    }

    // A blank the helper made before the torrent was added again is older than
    // it, like a file of the user's, but is ours: it goes to the trash.
    void trashingABlankMadeEarlierTrashesIt() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        const QString part = options.downloadDir + "/Film.part", bin = dir.path() + "/bin";
        QVERIFY(QDir().mkpath(bin) && makeFile(part));
        QFile file(part);
        QVERIFY(file.open(QIODevice::ReadWrite));
        QVERIFY(file.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime));
        file.close();
        QVERIFY(Prepare::Store(options.configDir).update([&](Prepare::State &s) { s.made.insert(part, hash()); }));
        options.moveToTrash = [bin](const QString &path, QString *to) {
            *to = bin + "/" + QFileInfo(path).fileName();
            return QFile::rename(path, *to);
        };
        QJsonObject t = done(options.downloadDir, "Film", {"Film"});
        t.insert("downloaded_ever", 0);
        t.insert("have_valid", 0);
        t.insert("added_date", QDateTime::currentSecsSinceEpoch());
        Library library{{t}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.remove(hash(), true);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QVERIFY2(spy.message().contains("moved its files to the trash"), qPrintable(spy.message()));
        QVERIFY(QFileInfo::exists(bin + "/Film.part"));
        QVERIFY(!QFileInfo::exists(part) && !QFileInfo::exists(options.downloadDir + "/Film"));
    }

    // A running engine that serves its peer port on every address is called
    // out, given nothing, and stopped on request.
    void warnsAboutAnEngineNotTiedToTheVpn_data() {
        QTest::addColumn<bool>("wildcard");
        QTest::newRow("wildcard socket") << true;
        QTest::newRow("local discovery on") << false;
    }
    void warnsAboutAnEngineNotTiedToTheVpn() {
        QFETCH(bool, wildcard);
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QTcpServer peer;
        QVERIFY(peer.listen(wildcard ? QHostAddress::AnyIPv4 : QHostAddress::LocalHost));
        bool running = true;
        RpcOptions options = throwawayOptions(dir.path());
        options.findDaemon = [&running](const QString &) { return running ? QCoreApplication::applicationPid() : 0; };
        Library library{{row("x", 100)}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            // A daemon that has quit answers nothing more.
            if (!running)
                return QByteArray();
            if (r.method == "session_get")
                return StandIn::result(r, {{"peer_port", peer.serverPort()},
                                           {"lpd_enabled", !wildcard},
                                           {"port_forwarding_enabled", false}});
            if (r.method == "session_close")
                running = false;
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_VERIFY(session->vpn.exposed());
        QVERIFY(!session->vpn.locked());
        QVERIFY(session->vpn.statusText().contains("isn't tied"));
        Spy spy(*session);
        session->torrents.resume(hash());
        session->engine.resumeAll();
        QTRY_COMPARE(spy.actions.size(), 2);
        QVERIFY(!spy.ok(0) && !spy.ok(1));
        const QString added(40, 'b');
        session->engine.addMagnet("magnet:?xt=urn:btih:" + added);
        QTRY_VERIFY(session->torrents.get(added).value("pending").toBool());
        QTest::qWait(400);
        QCOMPARE(daemon.count("torrent_add") + daemon.count("torrent_start"), 0);
        spy.actions.clear();
        session->engine.stopEngine();
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 10000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QCOMPARE(daemon.count("session_close"), 1);
    }

    // Quit asks for a stop without knowing whether anything runs.
    void stoppingAStoppedEngineSucceeds() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const RpcOptions options = throwawayOptions(dir.path());
        auto session = connected(options);
        QCOMPARE(session->engine.state(), Engine::Stopped);
        Spy spy(*session);
        session->engine.stopEngine();
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 10000);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
    }

    // Only the helper is run, and only when asked.
    // Starting anything needs the engine seen to be tied, or, with no socket to
    // see, tied by its own settings. Stopping never needs anything.
    void namesAWaitingMagnetAsWritten() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const RpcOptions options = throwawayOptions(dir.path());
        auto session = connected(options);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=Two+Words%20More+C%2B%2B");
        QTRY_COMPARE(session->torrents.count(), 1);
        QCOMPARE(session->torrents.row(0).value("name").toString(), QString("Two Words More C++"));
    }

    void startsNothingUnlessTheEngineIsVerified_data() {
        QTest::addColumn<int>("tie");
        QTest::addColumn<bool>("read");
        QTest::addColumn<bool>("tiedSettings");
        QTest::addColumn<bool>("discovery");
        QTest::addColumn<bool>("allowed");
        const int tied = int(Probe::Tie::Tied), unknown = int(Probe::Tie::Unknown), exposed = int(Probe::Tie::Exposed);
        QTest::newRow("tied") << tied << true << false << false << true;
        QTest::newRow("vpn off, tied settings") << unknown << true << true << false << true;
        QTest::newRow("vpn off, settings untied") << unknown << true << false << false << false;
        QTest::newRow("probe error") << unknown << false << true << false << false;
        QTest::newRow("exposed") << exposed << true << true << false << false;
        QTest::newRow("local discovery on") << tied << true << true << true << false;
    }
    void startsNothingUnlessTheEngineIsVerified() {
        QFETCH(int, tie);
        QFETCH(bool, read);
        QFETCH(bool, tiedSettings);
        QFETCH(bool, discovery);
        QFETCH(bool, allowed);
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        auto engine = watch(options);
        engine->tie = Probe::Tie(tie);
        engine->read = read;
        QVERIFY(createEngineSettings(options, options.downloadDir));
        if (!tiedSettings)
            QVERIFY(write(options.settingsFile(), "{\"rpc-bind-address\":\"unix:" + options.socketPath.toUtf8() + "\"}"));
        Library library{{row("x", 100)}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "session_get")
                return StandIn::result(r, {{"peer_port", 1}, {"lpd_enabled", discovery},
                                           {"port_forwarding_enabled", false}});
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(engineSocket(options)));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        QCOMPARE(session->vpn.locked(), Probe::Tie(tie) == Probe::Tie::Tied && !discovery);
        QCOMPARE(session->vpn.exposed(), Probe::Tie(tie) == Probe::Tie::Exposed || discovery);
        Spy spy(*session);
        session->torrents.resume(hash());
        session->engine.resumeAll();
        QTRY_COMPARE(spy.actions.size(), 2);
        QCOMPARE(spy.ok(0), allowed);
        QCOMPARE(spy.ok(1), allowed);
        QCOMPARE(daemon.count("torrent_start"), allowed ? 2 : 0);
        spy.actions.clear();
        session->torrents.pause(hash());
        session->engine.pauseAll();
        session->torrents.remove(hash(), false);
        QTRY_COMPARE(spy.actions.size(), 3);
        QVERIFY(spy.ok(0) && spy.ok(1) && spy.ok(2));
        QCOMPARE(daemon.count("torrent_stop"), 2);
        QCOMPARE(daemon.count("torrent_remove"), 1);
    }

    void startsNothingBeforeTheEngineHasBeenProbed() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        StandIn daemon;
        daemon.answer = [](const StandIn::Request &) { return QByteArray(); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QVERIFY(!session->vpn.locked());
        Spy spy(*session);
        session->engine.resumeAll();
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QVERIFY2(spy.message().contains("VPN"), qPrintable(spy.message()));
        session->engine.pauseAll();
        QTRY_COMPARE(daemon.count("torrent_stop"), 1);
        QCOMPARE(daemon.count("torrent_start"), 0);
    }

    // The last poll saw another process.
    void startsNothingOnAnEngineRestartedSinceTheProbe() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        options.pollVisibleMs = options.pollHiddenMs = 60000;
        auto engine = watch(options);
        QVERIFY(createEngineSettings(options, options.downloadDir));
        Library library{{row("x", 100)}};
        StandIn daemon;
        bool restarted = false;
        daemon.answer = [&](const StandIn::Request &r) {
            return restarted && r.method == "session_get" ? QByteArray() : library(r);
        };
        QVERIFY(daemon.listen(engineSocket(options)));
        auto session = connected(options);
        QTRY_VERIFY(session->vpn.locked());
        restarted = true;
        engine->pid = ::getppid();
        Spy spy(*session);
        session->torrents.resume(hash());
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QVERIFY(!session->vpn.locked());
        const QString added(40, 'b');
        session->engine.addMagnet("magnet:?xt=urn:btih:" + added);
        QTRY_VERIFY(session->torrents.get(added).value("pending").toBool());
        QTest::qWait(300);
        QCOMPARE(daemon.count("torrent_add") + daemon.count("torrent_start"), 0);
    }

    // The engine makes what is in staging, links out of it included.
    void removingAStagedTorrentStaysInStaging() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const RpcOptions options = throwawayOptions(dir.path());
        auto patched = options;
        auto engine = watch(patched);
        const QString staging = options.stagingDir();
        QVERIFY(makeFile(dir.filePath("home/notes.txt")));
        QVERIFY(makeFile(dir.filePath("home/sub/deep.txt")));
        QVERIFY(makeFile(staging + "/T/real.bin.part"));
        QVERIFY(QFile::link(dir.filePath("home"), staging + "/T/out"));
        QJsonObject staged = done(staging, "T", {"T/out/notes.txt", "T/out/sub/deep.txt", "T/real.bin"});
        Library library{{staged}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method == "torrent_remove")
                library.torrents.clear();
            return library(r);
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(patched);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.remove(hash(), false);
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
        QVERIFY(!QFileInfo::exists(staging + "/T/real.bin.part"));
        QVERIFY(QFileInfo::exists(dir.filePath("home/notes.txt")));
        QVERIFY(QFileInfo::exists(dir.filePath("home/sub/deep.txt")));
    }

    // The engine's word for a torrent's folder and magnet link.
    void whatTheEngineSaysIsNotTakenAsItComes() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QDir(dir.path()).mkdir("home");
        const RpcOptions options = throwawayOptions(dir.path());
        auto patched = options;
        auto engine = watch(patched);
        QJsonObject torrent = done(dir.filePath("home"), "T", {"T"});
        torrent.insert("magnet_link", "magnet:?xt=urn:btih:" + hash() + "\nrm -rf ~");
        Library library{{torrent}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(patched);
        QTRY_COMPARE(session->torrents.count(), 1);
        Spy spy(*session);
        session->torrents.openFolder(hash());
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QCOMPARE(spy.message(), "The folder is outside Echo's folders: " + dir.filePath("home"));
        QTest::qWait(300);
        QCOMPARE(session->torrents.magnet(hash()), QString());
    }

    // Added before the download folder was changed: still opened.
    void anOlderTorrentsOwnFolderIsOpened() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        QVERIFY(makeFile(dir.filePath("old/T")));
        const RpcOptions options = throwawayOptions(dir.path());
        auto patched = options;
        auto engine = watch(patched);
        Library library{{done(dir.filePath("old"), "T", {"T"})}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        // Nothing is started for it here.
        QVERIFY(write(dir.filePath("xdg-open"), "#!/bin/sh\n"));
        QVERIFY(QFile::setPermissions(dir.filePath("xdg-open"), QFile::ReadOwner | QFile::ExeOwner));
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", QFile::encodeName(dir.path()));
        const auto restore = qScopeGuard([&] { qputenv("PATH", path); });
        auto session = connected(patched);
        QTRY_COMPARE(session->torrents.count(), 1);
        QTRY_VERIFY(!session->torrents.get(hash()).value("magnet").isNull());
        QTest::qWait(300);
        Spy spy(*session);
        session->torrents.openFolder(hash());
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY2(spy.ok(), qPrintable(spy.message()));
    }

    void addsWaitUntilTheEngineIsVerified() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        auto engine = watch(options);
        engine->tie = Probe::Tie::Unknown;
        engine->read = false;
        Library library;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_add")
                return library(r);
            library.torrents << row("Waited", 100);
            return StandIn::result(r, {{"torrent_added", library.torrents.last()}});
        };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        Spy spy(*session);
        session->engine.addMagnet("magnet:?xt=urn:btih:" + hash() + "&dn=Waited");
        QTRY_VERIFY(session->torrents.get(hash()).value("pending").toBool());
        QTest::qWait(500); // several polls: said once, sent never
        QCOMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QVERIFY2(spy.message().contains("VPN"), qPrintable(spy.message()));
        QCOMPARE(daemon.count("torrent_add"), 0);
        engine->tie = Probe::Tie::Tied;
        engine->read = true;
        QTRY_COMPARE(spy.actions.size(), 2);
        QVERIFY(spy.ok(1));
        QCOMPARE(daemon.count("torrent_add"), 1);
    }

    // Blank-filling a file freezes the daemon for minutes. That changes nothing
    // about where its sockets lead, and pausing must still be asked of it.
    void aFrozenEngineKeepsItsVerdict() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        Library library{{row("x", 100)}};
        bool frozen = false;
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return frozen ? QByteArray() : library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_VERIFY(session->vpn.locked());
        bool dropped = false;
        connect(&session->vpn, &Vpn::changed, this, [&] { dropped = dropped || !session->vpn.locked(); });
        frozen = true;
        QTest::qWait(2500);
        QVERIFY(!dropped);
        QVERIFY(session->engine.state() != Engine::Ready);
        session->engine.pauseAll();
        session->torrents.pause(hash());
        QTRY_COMPARE(daemon.count("torrent_stop"), 2);
    }

    // Reading the sockets isn't free, so an idle window doesn't at every poll.
    // Starting something reads them there and then.
    void readsTheSocketsRarelyWhileVerified() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        options.reprobeMs = 60000;
        auto engine = watch(options);
        const auto reads = std::make_shared<std::atomic<int>>(0);
        options.probeSockets = [engine, reads](qint64, int) {
            ++*reads;
            return Probe::Sockets{engine->tie, engine->read};
        };
        Library library{{row("x", 100)}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_VERIFY(session->vpn.locked());
        QTest::qWait(200);
        const int before = *reads;
        QTest::qWait(1000); // some ten polls
        QCOMPARE(reads->load(), before);
        QVERIFY(session->vpn.locked());
        engine->tie = Probe::Tie::Exposed; // since the last reading
        Spy spy(*session);
        session->engine.resumeAll();
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QVERIFY(session->vpn.exposed());
        QCOMPARE(daemon.count("torrent_start"), 0);
    }

    void connectsTheVpnOnlyWhenAsked() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        const QString helper = dir.filePath("vpn-helper");
        QVERIFY(write(helper, "#!/bin/sh\necho \"$@\" >> \"" + dir.path().toUtf8() + "/calls\"\n"));
        QFile::setPermissions(helper, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        RpcOptions options = throwawayOptions(dir.path());
        options.vpnInterface = "no-such-tunnel";
        options.vpnConnectCommand = {helper, "connect", "last"};
        StandIn daemon;
        const Library library;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTest::qWait(400);
        QVERIFY(!session->vpn.connected());
        QVERIFY(!QFileInfo::exists(dir.filePath("calls")));
        Spy spy(*session);
        session->vpn.connectVpn();
        QTRY_COMPARE_WITH_TIMEOUT(spy.actions.size(), 1, 5000);
        QVERIFY(spy.ok());
        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        QCOMPARE(calls.readAll(), QByteArray("connect last\n"));
    }

    void saysSoWithNoVpnCommandAndTrustsNoStateFile() {
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        options.vpnInterface = "no-such-tunnel";
        QVERIFY(write(options.vpnStateFile, R"({"connected": true, "last": {"location": "Nowhere"}})"));
        StandIn daemon;
        const Library library;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QVERIFY(!session->vpn.connected());
        QCOMPARE(session->vpn.location(), QString());
        Spy spy(*session);
        session->vpn.connectVpn();
        QTRY_COMPARE(spy.actions.size(), 1);
        QVERIFY(!spy.ok());
        QVERIFY(spy.actions.first().at(2).toString().contains("vpnConnectCommand"));
    }

    void brokenConfigBackupAndSafeDefaults() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgPath = dir.filePath("echo-torrent.json");
        const auto contents = [&dir](const QString &name) {
            QFile file(dir.filePath(name));
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("(none)");
        };

        // A copy, beside the file, and never over an earlier one.
        QVERIFY(write(cfgPath, "{bad json 1"));
        QCOMPARE(RpcOptions::backupBrokenConfig(dir.path()), QString("echo-torrent.json.broken"));
        QVERIFY(write(cfgPath, "{bad json 2"));
        QCOMPARE(RpcOptions::backupBrokenConfig(dir.path()), QString("echo-torrent.json.broken.1"));
        QCOMPARE(contents("echo-torrent.json.broken"), QByteArray("{bad json 1"));
        QCOMPARE(contents("echo-torrent.json.broken.1"), QByteArray("{bad json 2"));

        // Loading changes nothing, so whoever looks next is told the same.
        QVERIFY(write(cfgPath, "{bad json 3"));
        const QStringList before = QDir(dir.path()).entryList(QDir::Files);
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        for (const bool commandLine : {true, false, false}) {
            const RpcOptions options = RpcOptions::fromEnvironment(commandLine);
            QVERIFY(options.configBroken);
            QVERIFY(options.configBackupName.isEmpty());
            QVERIFY(!options.filmsEnabled);
            QVERIFY(options.filmsOff);
        }
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QCOMPARE(contents("echo-torrent.json"), QByteArray("{bad json 3"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files), before);
    }

    // Only setting Echo up again from the window writes over a damaged file,
    // and a copy of it is kept first.
    void setupKeepsACopyOfADamagedSettingsFile_data() {
        QTest::addColumn<QByteArray>("broken");
        QTest::addColumn<bool>("keepsOtherSettings");
        QTest::newRow("not JSON") << QByteArray("{\"vpnStateFile\": \"/x\",") << false;
        QTest::newRow("one bad value")
            << QByteArray(R"({"vpnStateFile": "/x", "moviesDir": "Films", "mount": 3})") << true;
    }

    void setupKeepsACopyOfADamagedSettingsFile() {
        QFETCH(QByteArray, broken);
        QFETCH(bool, keepsOtherSettings);
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("dl"));
        QVERIFY(QDir(dir.path()).mkdir("c"));
        const QString cfgPath = dir.filePath("c/echo-torrent.json");
        QVERIFY(write(cfgPath, broken));
        RpcOptions options = throwawayOptions(dir.path());
        options.readConfig();
        QVERIFY(options.configBroken);
        options.lockCommand = {"/usr/bin/true"}; // in the root helper's place
        options.findDaemon = [](const QString &) { return qint64(0); };
        auto session = connected(options);
        QVERIFY(session->setup.needsSetup());

        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        session->setup.runSetup("wg0", {}, dir.filePath("dl"), false, {});
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        QVERIFY2(setup.first().at(0).toBool(), qPrintable(setup.first().at(1).toString()));

        QFile copy(cfgPath + ".broken");
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), broken);
        QFile saved(cfgPath);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QJsonObject config = QJsonDocument::fromJson(saved.readAll()).object();
        QCOMPARE(config.value("downloadDir").toString(), dir.filePath("dl"));
        QCOMPARE(config.value("vpnStateFile").toString(), QString(keepsOtherSettings ? "/x" : ""));
        RpcOptions after = options;
        after.readConfig();
        QVERIFY(!after.configBroken);
    }

    // An install of 0.1.3: its lock in place, settings without the films switch.
    // Its options, with a script in the root helper's place.
    static RpcOptions olderInstall(const QTemporaryDir &dir, const QByteArray &helper) {
        QDir(dir.path()).mkdir("dl");
        QDir(dir.path()).mkdir("c");
        write(dir.filePath("c/echo-torrent.json"),
              QJsonDocument(QJsonObject{{"downloadDir", dir.filePath("dl")}, {"moviesDir", dir.filePath("Films")},
                                        {"mount", ""}, {"vpnStateFile", "/x"}})
                  .toJson());
        write(dir.filePath("helper"), "#!/bin/sh\necho \"$*\" >>'" + dir.filePath("asked").toUtf8() + "'\n"
                                          + helper + "\n");
        QFile::setPermissions(dir.filePath("helper"), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        RpcOptions options = throwawayOptions(dir.path());
        options.legacy = true;
        options.readConfig();
        options.lockCommand = {dir.filePath("helper")};
        options.findDaemon = [](const QString &) { return qint64(0); };
        return options;
    }

    static QByteArray contents(const QString &path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    void offersToUpdateAnOlderLockAndDoesNothingByItself() {
        QTemporaryDir dir;
        const RpcOptions options = olderInstall(dir, "exit 0");
        const QByteArray before = contents(dir.filePath("c/echo-torrent.json"));
        auto session = connected(options);
        QVERIFY(session->setup.lockUpdate());
        // Offered only: the window keeps working as it did.
        QVERIFY(!session->setup.needsSetup());
        QVERIFY(session->setup.filmsEnabled());
        QVERIFY(!QFileInfo::exists(dir.filePath("asked")));
        QCOMPARE(contents(dir.filePath("c/echo-torrent.json")), before);

        // Not without the helper, and not on a 1.0 install.
        RpcOptions without = options;
        without.lockCommand = {"pkexec", dir.filePath("nowhere")};
        QVERIFY(!connected(without)->setup.lockUpdate());
        RpcOptions current = options;
        current.legacy = false;
        QVERIFY(!connected(current)->setup.lockUpdate());

        // Found on such an install: the helper, and otherwise its own names.
        RpcOptions found;
        found.legacy = true;
        found.useRootSide("demo", 1000);
        QCOMPARE(found.lockCommand, (QStringList{"pkexec", "/usr/lib/echo-torrent/echo-lock"}));
        QVERIFY(found.unit.isEmpty() && found.approvalsFile.isEmpty());
    }

    void keepsTheOlderInstallWhenTheUpdateFails_data() {
        QTest::addColumn<QByteArray>("helper");
        QTest::addColumn<QString>("said");
        QTest::newRow("the helper says why")
            << QByteArray("echo 'echo-lock: the watcher did not start' >&2; exit 1")
            << "Setup failed: the watcher did not start";
        QTest::newRow("no password") << QByteArray("exit 126")
                                     << "Setup was not finished. No system files were changed";
    }

    void keepsTheOlderInstallWhenTheUpdateFails() {
        QFETCH(QByteArray, helper);
        QFETCH(QString, said);
        QTemporaryDir dir;
        RpcOptions options = olderInstall(dir, helper);
        bool reloaded = false;
        options.reload = [&reloaded, options] {
            reloaded = true;
            return options;
        };
        const QByteArray before = contents(dir.filePath("c/echo-torrent.json"));
        auto session = connected(options);
        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        session->setup.runSetup("wg0", {}, dir.filePath("dl"), true, {});
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        QVERIFY(!setup.first().at(0).toBool());
        QCOMPARE(session->setup.lastError(), said);
        QVERIFY(session->setup.lockUpdate());
        QVERIFY(!session->setup.needsSetup());
        QVERIFY(!reloaded);
        // A helper that failed may have changed something: films are kept on and
        // setup is recorded as unfinished. Without a password nothing was.
        if (said.startsWith("Setup failed")) {
            const QJsonObject config =
                QJsonDocument::fromJson(contents(dir.filePath("c/echo-torrent.json"))).object();
            QCOMPARE(config.value("filmsEnabled"), QJsonValue(true));
            QCOMPARE(config.value("setupUnfinished"), QJsonValue(true));
            QCOMPARE(config.value("vpnStateFile").toString(), QString("/x"));
        } else {
            QCOMPARE(contents(dir.filePath("c/echo-torrent.json")), before);
        }
        QVERIFY(!QFileInfo::exists(options.settingsFile()) || !contents(options.settingsFile()).isEmpty());
    }

    // Cut anywhere in the lock step, what was carried over is on disk already.
    void savesTheSettingsBeforeTheLockStep() {
        QTemporaryDir dir;
        const RpcOptions options = olderInstall(
            dir, "cp '" + dir.filePath("c/echo-torrent.json").toUtf8() + "' '" + dir.filePath("seen").toUtf8()
                     + "'; kill -KILL $$");
        auto session = connected(options);
        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        session->setup.runSetup("wg0", {}, dir.filePath("dl"), true, {});
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        const QJsonObject seen = QJsonDocument::fromJson(contents(dir.filePath("seen"))).object();
        QCOMPARE(seen.value("filmsEnabled"), QJsonValue(true));
        QCOMPARE(seen.value("setupUnfinished"), QJsonValue(true));
        QCOMPARE(seen.value("moviesDir").toString(), dir.filePath("Films"));
    }

    // A helper killed without stderr is not a user cancel: keep the settings on disk.
    void interruptedSetupKeepsConfigWhenHelperStopsSilently() {
        QTemporaryDir dir;
        const RpcOptions options = olderInstall(dir, "kill -KILL $$");
        auto session = connected(options);
        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        session->setup.runSetup("wg0", {}, dir.filePath("dl"), true, {});
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        QVERIFY(!setup.first().at(0).toBool());
        const QString error = setup.first().at(1).toString();
        QVERIFY(!error.isEmpty());
        QVERIFY(!error.contains("No system files were changed"));
        const QJsonObject config =
            QJsonDocument::fromJson(contents(dir.filePath("c/echo-torrent.json"))).object();
        QCOMPARE(config.value("filmsEnabled"), QJsonValue(true));
        QCOMPARE(config.value("setupUnfinished"), QJsonValue(true));
    }

    // Opened again after such a cut: the old engine is gone, the approval there.
    void offersToFinishAnInterruptedSetup() {
        QTemporaryDir dir;
        RpcOptions options = olderInstall(dir, "exit 0");
        options.legacy = false;
        options.approvalsFile = dir.filePath("vpn.json");
        QVERIFY(write(options.approvalsFile, "{}"));
        QVERIFY(write(dir.filePath("c/echo-torrent.json"),
                      QJsonDocument(QJsonObject{{"downloadDir", dir.filePath("dl")},
                                                {"moviesDir", dir.filePath("Films")},
                                                {"filmsEnabled", true},
                                                {"setupUnfinished", true}})
                          .toJson()));
        options.readConfig();
        auto session = connected(options);
        QVERIFY(session->setup.needsSetup());
        QVERIFY(session->setup.filmsEnabled());
        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        session->setup.runSetup("wg0", {}, dir.filePath("dl"), true, dir.filePath("Films"));
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        QVERIFY2(setup.first().at(0).toBool(), qPrintable(setup.first().at(1).toString()));
        QVERIFY(!session->setup.needsSetup());
        QVERIFY(!contents(dir.filePath("c/echo-torrent.json")).contains("setupUnfinished"));
    }

    void carriesTheOlderSettingsIntoTheNewLock() {
        QTemporaryDir dir;
        RpcOptions options = olderInstall(dir, "exit 0");
        options.reload = [options] {
            RpcOptions anew = options;
            anew.legacy = false;
            anew.readConfig();
            return anew;
        };
        auto session = connected(options);
        QSignalSpy setup(&session->setup, &Setup::setupFinished);
        QSignalSpy changed(&session->setup, &Setup::changed);
        // Whatever the window passes, the folders and films are the ones in use.
        session->setup.runSetup("wg0", {}, "/srv/elsewhere", false, {});
        QTRY_COMPARE_WITH_TIMEOUT(setup.size(), 1, 8000);
        QVERIFY2(setup.first().at(0).toBool(), qPrintable(setup.first().at(1).toString()));
        QCOMPARE(contents(dir.filePath("asked")),
                 QString("setup --interface=wg0 --downloads=%1 --films=%2\n")
                     .arg(dir.filePath("dl"), dir.filePath("Films"))
                     .toUtf8());
        QVERIFY(!session->setup.lockUpdate());
        QVERIFY(!changed.isEmpty());

        const QJsonObject config = QJsonDocument::fromJson(contents(dir.filePath("c/echo-torrent.json"))).object();
        QCOMPARE(config.value("downloadDir").toString(), dir.filePath("dl"));
        QCOMPARE(config.value("moviesDir").toString(), dir.filePath("Films"));
        QCOMPARE(config.value("filmsEnabled"), QJsonValue(true)); // absent would now mean off
        QCOMPARE(config.value("mount"), QJsonValue(""));
        QCOMPARE(config.value("vpnStateFile").toString(), QString("/x"));
        QVERIFY(session->setup.filmsEnabled());
    }

    void diskFullErrorMapping() {
        QVERIFY(RpcBackend::isDiskFullError("Write failed: No space left on device"));
        QVERIFY(RpcBackend::isDiskFullError("ENOSPC"));
        QVERIFY(RpcBackend::isDiskFullError("error (errno 28)"));
        QVERIFY(!RpcBackend::isDiskFullError("Tracker timeout"));

        QCOMPARE(RpcBackend::diskFullRowText(),
                 QStringLiteral("Drive is full — free space, then resume"));
        QCOMPARE(RpcBackend::diskFullBannerText("Downloads"),
                 QStringLiteral("Downloads is full, so downloading paused. Free space or pick another folder"));
        QCOMPARE(RpcBackend::diskFullBannerText(""),
                 QStringLiteral("Your download drive is full, so downloading paused. Free space or pick another folder"));

        // Verify end-to-end mapping from Transmission RPC error_string
        QTemporaryDir dir;
        QDir(dir.path()).mkdir("dl");
        RpcOptions options = throwawayOptions(dir.path());
        watch(options);
        QJsonObject fullRow = row("BigFilm", 100);
        fullRow.insert("error", 3);
        fullRow.insert("error_string", "Write failed: No space left on device");
        Library library{{fullRow}};
        StandIn daemon;
        daemon.answer = [&](const StandIn::Request &r) { return library(r); };
        QVERIFY(daemon.listen(options.socketPath));
        auto session = connected(options);
        QTRY_COMPARE(session->torrents.count(), 1);
        QCOMPARE(session->torrents.at(0).value("errorText").toString(),
                 QStringLiteral("Drive is full — free space, then resume"));
    }

    void applyFoldersAllowsShutFoldersWithoutAPick() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("dl"));
        QVERIFY(QDir(dir.path()).mkdir("Films"));
        QVERIFY(QDir(dir.path()).mkdir("c"));
        QVERIFY(QDir(dir.path()).mkdir("old"));
        const QString dl = dir.filePath("dl");
        const QString films = dir.filePath("Films");
        const QString allowed = dir.filePath("folders.json");
        const QString approvals = dir.filePath("approvals.json");
        QVERIFY(write(dir.filePath("c/echo-torrent.json"),
                      QJsonDocument(QJsonObject{{"downloadDir", dl}, {"moviesDir", films}, {"filmsEnabled", true},
                                                {"mount", ""}})
                          .toJson()));
        QVERIFY(write(allowed, QJsonDocument(QJsonObject{{"writable", QJsonArray{dir.filePath("old")}}}).toJson()));
        QVERIFY(write(approvals, "{\"approved\":[]}"));
        const QByteArray allowJson =
            QJsonDocument(QJsonObject{{"writable", QJsonArray{dl, films}}}).toJson(QJsonDocument::Compact);
        const QString helper = dir.filePath("helper");
        QVERIFY(write(helper, "#!/bin/sh\necho \"$*\" >>'" + dir.filePath("asked").toUtf8() + "'\n"
                                  + "printf '%s' '" + allowJson + "' >'" + allowed.toUtf8() + "'\nexit 0\n"));
        QVERIFY(QFile::setPermissions(helper, QFileDevice::ReadOwner | QFileDevice::ExeOwner));

        RpcOptions options = throwawayOptions(dir.path());
        options.legacy = false;
        options.allowedFile = allowed;
        options.approvalsFile = approvals;
        options.lockCommand = {helper};
        options.findDaemon = [](const QString &) { return qint64(0); };
        options.readConfig();
        QVERIFY(options.foldersShut());

        auto session = connected(options);
        QVERIFY(!session->setup.needsSetup());
        QSignalSpy finished(&session->setup, &Setup::foldersFinished);
        session->setup.applyFolders();
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 8000);
        QVERIFY2(finished.first().at(0).toBool(), qPrintable(finished.first().at(1).toString()));
        QCOMPARE(contents(dir.filePath("asked")),
                 QString("folders --downloads=%1 --films=%2\n").arg(dl, films).toUtf8());
        QVERIFY(!options.foldersShut());
    }
};

QTEST_GUILESS_MAIN(RpcTests)
#include "rpc_tests.moc"
