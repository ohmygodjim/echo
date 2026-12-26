// The parts of the real backend that need no daemon.
#include <QHostAddress>
#include <QJsonDocument>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QUdpSocket>
#include <QtTest>

#include "enginepolicy.h"
#include "fixtures.h"
#include "movienames.h"
#include "movies.h"
#include "probe.h"
#include "rpcoptions.h"
#include "torrentfile.h"
#include "trash.h"
#include "vpnmonitor.h"

class EngineTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_home;

    static void make(const QString &path) {
        QDir().mkpath(QFileInfo(path).path());
        QVERIFY(write(path, "data"));
    }

private slots:
    void initTestCase() {
        // The trash used here is one of our own, on the same filesystem as the
        // files, so nothing is written outside the temporary folders.
        qputenv("HOME", m_home.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_home.filePath("data").toUtf8());
        QVERIFY(QDir().mkpath(m_home.filePath("data")));
    }

    void namesFilmsAsTheUsersHelperDoes_data() {
        QTest::addColumn<QString>("torrent");
        QTest::addColumn<QString>("title");
        QTest::newRow("dots") << "The.Paper.Lighthouse.2019.2160p.DV.mkv" << "The Paper Lighthouse (2019)";
        QTest::newRow("brackets") << "Arrival (2016) [1080p]" << "Arrival (2016)";
        QTest::newRow("number in title") << "Blade.Runner.2049.2017.UHD" << "Blade Runner 2049 (2017)";
        QTest::newRow("year as title") << "1917.2019.1080p" << "1917 (2019)";
        QTest::newRow("no year") << "Some_Film" << "Some Film";
        QTest::newRow("forbidden") << "Mission: Who? <Me> (2001)" << "Mission - Who Me (2001)";
        // Echo goes further than that helper: a name with no capitals gets them.
        QTest::newRow("escape") << "../../etc (2001)" << "Etc (2001)";
    }

    void namesFilmsAsTheUsersHelperDoes() {
        QFETCH(QString, torrent);
        QFETCH(QString, title);
        QCOMPARE(MovieNames::title(torrent), title);
        QVERIFY(MovieNames::validFolderName(MovieNames::title(torrent)));
    }

    void tagsResolutionAndHdr() {
        QCOMPARE(MovieNames::tags(3840, 1600, "smpte2084", true), QString("(2160p) (DV)"));
        QCOMPARE(MovieNames::tags(3840, 2160, "smpte2084", false), QString("(2160p) (HDR)"));
        QCOMPARE(MovieNames::tags(1920, 800, "arib-std-b67", false), QString("(1080p) (HDR)"));
        QCOMPARE(MovieNames::tags(1920, 1080, "bt709", false), QString("(1080p)"));
        QCOMPARE(MovieNames::tags(1280, 536, "", false), QString("(720p)"));
        QCOMPARE(MovieNames::tags(720, 576, "", false), QString("(576p)"));
        QCOMPARE(MovieNames::tags(0, 0, "", false), QString());
        QCOMPARE(MovieNames::tagsFromProbe(R"({"streams":[{"width":3840,"height":2160,"color_transfer":"smpte2084",
                 "side_data_list":[{"side_data_type":"DOVI configuration record"}]}]})"),
                 QString("(2160p) (DV)"));
        QCOMPARE(MovieNames::tagsFromProbe("nonsense"), QString());
    }

    void rejectsNamesExFatCannotHold() {
        for (const QString &bad : {QString(""), QString("."), QString(".."), QString("a/b"), QString("a\\b"),
                                   QString("a:b"), QString("a?"), QString("a*"), QString("a|"), QString("a\"b"),
                                   QString("<a>"), QString("a\tb"), QString("a."), QString(300, 'x')})
            QVERIFY2(!Movies::validFolderName(bad), qPrintable(bad));
        QVERIFY(Movies::validFolderName("Amélie (2001) (1080p)"));
        QCOMPARE(MovieNames::collision({"Other", "DUNE (2021)"}, "Dune (2021)"), QString("DUNE (2021)"));
    }

    void readsInfoHashes() {
        QCOMPARE(TorrentFile::hashOfMagnet("magnet:?xt=urn:btih:" + QString(40, 'A') + "&dn=x"), QString(40, 'a'));
        QCOMPARE(TorrentFile::hashOfMagnet("magnet:?xt=urn:btih:" + QString(32, 'A')), QString(40, '0'));
        QCOMPARE(TorrentFile::hashOfMagnet("magnet:?xt=urn:btmh:1220abcd"), QString());
        const QByteArray info = "d6:lengthi1e4:name1:ae";
        QCOMPARE(TorrentFile::hashOfMetainfo("d8:announce1:x4:info" + info + "e"),
                 QString::fromLatin1(QCryptographicHash::hash(info, QCryptographicHash::Sha1).toHex()));
        for (const QByteArray &bad : {QByteArray("x"), QByteArray("d"), QByteArray("d4:info"), QByteArray("li1ee"),
                                      QByteArray("d999999999:ae"), QByteArray(100000, 'd')})
            QCOMPARE(TorrentFile::hashOfMetainfo(bad), QString());
    }

    void writesSafeSettingsOnlyOnce() {
        QTemporaryDir dir;
        RpcOptions options;
        options.configDir = dir.filePath("echo-torrent");
        options.engineDir = dir.filePath("echo-torrent/engine");
        options.socketPath = dir.filePath("s");
        QCOMPARE(engineSocket(options), options.socketPath);
        QVERIFY(createEngineSettings(options, "/somewhere/else"));
        QFile file(options.settingsFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonObject settings = QJsonDocument::fromJson(file.readAll()).object();
        QCOMPARE(settings.value("bind-address-ipv4").toString(), QString("10.14.0.2"));
        QCOMPARE(settings.value("bind-address-ipv6").toString(), QString("2001:db8::1"));
        QCOMPARE(settings.value("lpd-enabled"), QJsonValue(false));
        QCOMPARE(settings.value("port-forwarding-enabled"), QJsonValue(false));
        QCOMPARE(settings.value("rpc-socket-mode").toString(), QString("0600"));
        QCOMPARE(settings.value("download-dir").toString(), QString("/somewhere/else"));
        QCOMPARE(engineSocket(options), options.socketPath);
        file.close();
        QVERIFY(write(options.settingsFile(), "{\"rpc-bind-address\":\"0.0.0.0\"}"));
        QVERIFY(createEngineSettings(options, "/other"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("{\"rpc-bind-address\":\"0.0.0.0\"}"));
        // A TCP address is not Echo's engine.
        QCOMPARE(engineSocket(options), QString());
    }

    void followsEchosOwnConfig() {
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        QVERIFY(write(dir.filePath("echo-torrent.json"), R"({"downloadDir": "/media/A Drive/Downloads"})"));
        const RpcOptions options = RpcOptions::fromEnvironment(false);
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QCOMPARE(options.engineDir, dir.filePath("engine"));
        QCOMPARE(options.downloadMount, QString("/media/A Drive"));
        QCOMPARE(options.moviesDir, QString("/media/A Drive/Movies"));
        // A moved directory has no unit: its daemon is started directly.
        QVERIFY(options.unit.isEmpty());
        QCOMPARE(options.startCommand, (QStringList{options.engineBinary, "-g", options.engineDir, "--no-portmap"}));
        QVERIFY(!RpcOptions::fromEnvironment(false).engineDir.contains("transmission"));
    }

    void knowsWhichMountAFolderNeeds() {
        QCOMPARE(Probe::requiredMount("/run/media/u/Label/a/b"), QString("/run/media/u/Label"));
        QCOMPARE(Probe::requiredMount("/media/Media Drive"), QString("/media/Media Drive"));
        QCOMPARE(Probe::requiredMount("/mnt/disk/x"), QString("/mnt/disk"));
        QCOMPARE(Probe::requiredMount("/home/u/Downloads"), QString());
        QVERIFY(Probe::mountPoints().contains("/"));
    }

    void seesWhatTheSocketsAreReallyBoundTo() {
        const qint64 self = QCoreApplication::applicationPid();
        QTcpServer tcp;
        QVERIFY(tcp.listen(QHostAddress::LocalHost));
        const int port = tcp.serverPort();
        const auto seen = [&](int peer, const char *v4 = "127.0.0.1") {
            const Probe::Sockets found = Probe::sockets(self, peer, v4, "::1");
            return found.read ? found.tie : Probe::Tie::Unknown;
        };
        QCOMPARE(seen(port), Probe::Tie::Tied);
        // Loopback leads nowhere, but it isn't the tunnel either.
        QCOMPARE(seen(port, "10.14.0.2"), Probe::Tie::Unknown);
        QCOMPARE(seen(1), Probe::Tie::Unknown);
        QTcpServer six;
        QVERIFY(six.listen(QHostAddress::LocalHostIPv6, port));
        QUdpSocket loopback;
        QVERIFY(loopback.bind(QHostAddress::LocalHost, 0));
        QCOMPARE(seen(port), Probe::Tie::Tied);
    }

    // Outgoing connections, local discovery and port mapping use other ports.
    void judgesEverySocketNotOnlyThePeerPort_data() {
        QTest::addColumn<bool>("onPeerPort");
        QTest::newRow("on the peer port") << true;
        QTest::newRow("on another port") << false;
    }
    void judgesEverySocketNotOnlyThePeerPort() {
        QFETCH(bool, onPeerPort);
        const qint64 self = QCoreApplication::applicationPid();
        QTcpServer tcp;
        QVERIFY(tcp.listen(QHostAddress::LocalHost));
        const int port = tcp.serverPort();
        QUdpSocket wildcard;
        QVERIFY(wildcard.bind(QHostAddress::AnyIPv4, onPeerPort ? port : 0));
        QCOMPARE(Probe::sockets(self, port, "127.0.0.1", "::1").tie, Probe::Tie::Exposed);
        QCOMPARE(Probe::sockets(self, port, "10.14.0.2", "fd7a:5f5f:5f5f::2").tie, Probe::Tie::Exposed);
    }

    void saysWhenItCouldNotLook() {
        // No process has this pid, so nothing can be listed; that is not the
        // same as a process with no sockets.
        for (const qint64 pid : {qint64(0), qint64(999999999)}) {
            const Probe::Sockets found = Probe::sockets(pid, 1, "127.0.0.1", "::1");
            QVERIFY(!found.read);
            QCOMPARE(found.tie, Probe::Tie::Unknown);
        }
    }

    void doesNotTrashThroughALinkedFolder() {
        QTemporaryDir dir;
        make(dir.filePath("Photos/a.jpg"));
        QVERIFY(QFile::link(dir.filePath("Photos"), dir.filePath("T")));
        QVERIFY(!Trash::files(dir.path(), "T", {"T/a.jpg"}).ok);
        QVERIFY(QFileInfo::exists(dir.filePath("Photos/a.jpg")));
    }

    // A linked folder or an empty one that isn't the torrent's is "the rest".
    void keepsAFolderHoldingLinksOrFoldersOfTheUsers() {
        QTemporaryDir dir, outside;
        make(dir.filePath("T/a.bin"));
        make(outside.filePath("precious"));
        QVERIFY(QFile::link(outside.path(), dir.filePath("T/link")));
        QVERIFY(QDir(dir.path()).mkpath("T/mine"));
        const auto result = Trash::files(dir.path(), "T", {"T/a.bin"});
        QVERIFY2(result.ok, qPrintable(result.message));
        QVERIFY(!QFileInfo::exists(dir.filePath("T/a.bin")));
        QVERIFY(QFileInfo(dir.filePath("T/link")).isSymLink());
        QVERIFY(QFileInfo(dir.filePath("T/mine")).isDir());
    }

    void trashesALinkNotWhatItPointsAt() {
        QTemporaryDir dir, outside;
        make(outside.filePath("precious"));
        QVERIFY(QFile::link(outside.filePath("precious"), dir.filePath("f")));
        QVERIFY(Trash::files(dir.path(), "f", {"f"}).ok);
        QVERIFY(QFileInfo::exists(outside.filePath("precious")));
        QVERIFY(!QFileInfo(dir.filePath("f")).isSymLink());
    }

    void distrustsABrokenConfig() {
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        QVERIFY(!RpcOptions::fromEnvironment(false).configBroken);
        for (const char *bad : {"{\"downloadDir\": \"/media/A Drive/x\",}", "[]", "{\"downloadDir\": \"Downloads\"}",
                                "{\"mount\": 3}"}) {
            QVERIFY(write(dir.filePath("echo-torrent.json"), bad));
            QVERIFY2(RpcOptions::fromEnvironment(false).configBroken, bad);
        }
        QVERIFY(write(dir.filePath("echo-torrent.json"), R"({"downloadDir": "/srv/x", "mount": "/srv/"})"));
        const RpcOptions options = RpcOptions::fromEnvironment(false);
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QVERIFY(!options.configBroken);
        QCOMPARE(options.downloadMount, QString("/srv"));
    }

    void runsOnlyAVpnCommandSetInFull() {
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        const auto with = [&dir](const QByteArray &json) {
            write(dir.filePath("echo-torrent.json"), json);
            return RpcOptions::fromEnvironment(false);
        };
        QCOMPARE(with("{}").vpnConnectCommand, QStringList());
        QCOMPARE(with("{}").vpnStateFile, QString());
        const RpcOptions set = with(R"({"vpnConnectCommand": ["/usr/bin/true", "a b", "$HOME;x"], "vpnStateFile": "/x"})");
        QCOMPARE(set.vpnConnectCommand, (QStringList{"/usr/bin/true", "a b", "$HOME;x"}));
        QCOMPARE(set.vpnStateFile, QString("/x"));
        QVERIFY(!set.configBroken);
        for (const char *bad : {R"({"vpnConnectCommand": "/usr/bin/true"})", R"({"vpnConnectCommand": ["true"]})",
                                R"({"vpnConnectCommand": ["./x"]})", R"({"vpnConnectCommand": []})",
                                R"({"vpnConnectCommand": ["/usr/bin/true", 1]})", R"({"vpnStateFile": "state.json"})"}) {
            QCOMPARE(with(bad).vpnConnectCommand, QStringList());
            QCOMPARE(with(bad).vpnStateFile, QString());
        }
        qunsetenv("ECHO_APP_CONFIG_DIR");
    }

    // What the unit and the Start button both ask before the daemon runs.
    void refusesToStartUnlessTiedTunnelledAndMounted() {
        QTemporaryDir dir;
        RpcOptions options;
        options.configDir = dir.filePath("c");
        options.engineDir = dir.filePath("c/engine");
        options.socketPath = dir.filePath("s");
        options.downloadDir = dir.filePath("dl");
        options.vpnInterface = "lo";
        options.bindV4 = "127.0.0.1";
        options.bindV6 = "::1";
        QVERIFY(QDir(dir.path()).mkdir("dl"));
        QVERIFY(engineStartProblem(options).contains("tie"));
        QVERIFY(createEngineSettings(options, options.downloadDir));
        QCOMPARE(engineStartProblem(options), QString());

        RpcOptions changed = options;
        changed.bindV4 = "10.14.0.2"; // settings bound to something else
        QVERIFY(engineStartProblem(changed).contains("tie"));
        // The VPN may well be off: the unit holds the engine to the tunnel.
        changed = options;
        changed.vpnInterface = "no-such-tunnel";
        QCOMPARE(engineStartProblem(changed), QString());
        changed = options;
        // A drive that is away doesn't keep the engine down (held.h).
        changed.downloadMount = "/mnt/echo-torrent-no-such-drive";
        changed.downloadDir = "/mnt/echo-torrent-no-such-drive/Downloads";
        changed.engineDir = options.engineDir;
        QCOMPARE(engineStartProblem(changed), QString());
        changed = options;
        changed.downloadDir = dir.filePath("gone");
        QVERIFY(engineStartProblem(changed).contains("missing"));
        changed = options;
        changed.configBroken = true;
        QVERIFY(engineStartProblem(changed).contains("echo-torrent.json"));
    }

    void findsUnsafeSettings_data() {
        QTest::addColumn<QByteArray>("change"); // members put after, or in place of, the safe ones
        QTest::addColumn<QString>("drop");
        QTest::addColumn<QString>("unsafe");
        const auto row = [](const char *name, const QByteArray &change, const QString &drop, const QString &unsafe) {
            QTest::newRow(name) << change << drop << unsafe;
        };
        row("as written", "", "", "");
        row("the other spelling alone", "\"lpd_enabled\":false", "lpd-enabled", "");
        row("anything else", "\"ratio_limit\":2.0,\"x\":[1,{\"y\":null}],\"s\":\"\\u00e9\\ud83d\\ude00\"", "", "");
        row("lpd both ways", "\"lpd_enabled\":true", "", "lpd_enabled");
        row("lpd both ways, agreeing", "\"lpd_enabled\":false", "", "lpd_enabled");
        row("port forwarding both ways", "\"port_forwarding_enabled\":true", "", "port_forwarding_enabled");
        row("address both ways", "\"bind_address_ipv4\":\"0.0.0.0\"", "", "bind_address_ipv4");
        row("rpc both ways", "\"rpc_bind_address\":\"0.0.0.0\"", "", "rpc_bind_address");
        row("a camel spelling", "\"lpdEnabled\":true", "", "lpdEnabled");
        row("twice alike", "\"lpd-enabled\":true", "", "lpd-enabled");
        row("twice alike, escaped", "\"lpd\\u002denabled\":true", "", "lpd-enabled");
        row("anything twice", "\"umask\":\"022\",\"umask\":\"000\"", "", "umask");
        row("no rpc keys", "", "rpc-bind-address", "rpc-bind-address");
        row("tcp rpc", "\"rpc-bind-address\":\"0.0.0.0\"", "rpc-bind-address", "rpc-bind-address");
        row("local tcp rpc", "\"rpc-bind-address\":\"127.0.0.1\"", "rpc-bind-address", "rpc-bind-address");
        row("relative socket", "\"rpc-bind-address\":\"unix:s\"", "rpc-bind-address", "rpc-bind-address");
        row("socket path too long", "\"rpc-bind-address\":\"unix:/" + QByteArray(107, 'a') + "\"",
            "rpc-bind-address", "rpc-bind-address");
        row("no socket mode", "", "rpc-socket-mode", "rpc-socket-mode");
        row("open socket mode", "\"rpc-socket-mode\":\"0666\"", "rpc-socket-mode", "rpc-socket-mode");
        row("no lpd", "", "lpd-enabled", "lpd-enabled");
        row("no port forwarding", "", "port-forwarding-enabled", "port-forwarding-enabled");
        row("lpd not a bool", "\"lpd-enabled\":0", "lpd-enabled", "lpd-enabled");
        row("no ipv4", "", "bind-address-ipv4", "bind-address-ipv4");
        row("no ipv6", "", "bind-address-ipv6", "bind-address-ipv6");
        row("rpc off", "\"rpc-enabled\":false", "rpc-enabled", "rpc-enabled");
        row("password wanted", "\"rpc-authentication-required\":true", "rpc-authentication-required",
            "rpc-authentication-required");
        row("another rpc path", "\"rpc_url\":\"/x/\"", "", "rpc-url");
        row("a proxy", "\"proxy_url\":\"http://127.0.0.1:8080\"", "", "proxy-url");
        row("no proxy", "\"proxy_url\":null", "", "");
        row("a script", "\"script-torrent-done-enabled\":true", "", "script-torrent-done-enabled");
        row("a watched folder", "\"watch_dir_enabled\":true", "watch-dir-enabled", "watch-dir-enabled");
        row("an announced address", "\"announce_ip_enabled\":true", "", "announce-ip-enabled");
        // What Qt would take and the daemon might not, leaving it on its defaults.
        row("half a surrogate", "\"s\":\"\\ud800\"", "", "settings.json");
        row("a number too large", "\"n\":1e999", "", "settings.json");
        row("bad bytes", QByteArray("\"s\":\"\xff\""), "", "settings.json");
        row("too deep", "\"d\":" + QByteArray(80, '[') + QByteArray(80, ']'), "", "settings.json");
        row("a comment", "\"a\":1 /* */", "", "settings.json");
        row("a trailing comma", "\"a\":1,", "", "settings.json");
    }
    void findsUnsafeSettings() {
        QFETCH(QByteArray, change);
        QFETCH(QString, drop);
        QFETCH(QString, unsafe);
        QJsonObject safe = EnginePolicy::initialSettings("/run/x/rpc.sock", "/dl");
        safe.remove(drop);
        QByteArray json = QJsonDocument(safe).toJson(QJsonDocument::Compact);
        if (!change.isEmpty())
            json.insert(json.size() - 1, "," + change);
        QCOMPARE(EnginePolicy::unsafeSetting(json), unsafe);
        const QByteArray repaired = EnginePolicy::repairedSettings(json, "/run/x/rpc.sock", "/other");
        QCOMPARE(EnginePolicy::unsafeSetting(repaired), QString());
    }

    void repairKeepsWhatIsNotAboutSafetyAndTheOldFile() {
        QTemporaryDir dir;
        RpcOptions options;
        options.configDir = dir.filePath("c");
        options.engineDir = dir.filePath("c/engine");
        options.socketPath = dir.filePath("s");
        QString kept;
        QVERIFY(repairEngineSettings(options, &kept)); // none yet
        QVERIFY(kept.isEmpty() && !QFileInfo::exists(options.settingsFile()));
        QVERIFY(QDir().mkpath(options.engineDir));
        const QByteArray had = "{\"download-dir\":\"/kept\",\"speed-limit-up\":7,\"speed_limit_up\":9,\"lpd_enabled\":true}";
        QVERIFY(write(options.settingsFile(), had));
        QVERIFY(repairEngineSettings(options, &kept));
        QCOMPARE(unsafeEngineSetting(options), QString());
        QFile old(kept), now(options.settingsFile());
        QVERIFY(old.open(QIODevice::ReadOnly) && now.open(QIODevice::ReadOnly));
        QCOMPARE(old.readAll(), had);
        const QJsonObject settings = QJsonDocument::fromJson(now.readAll()).object();
        QCOMPARE(settings.value("download-dir").toString(), QString("/kept"));
        QCOMPARE(settings.value("speed_limit_up").toInt(), 9); // the one the daemon used
        QVERIFY(!settings.contains("speed-limit-up"));
        QCOMPARE(settings.value("lpd-enabled"), QJsonValue(false));
        // Safe settings are left alone.
        QVERIFY(repairEngineSettings(options, &(kept = QString())));
        QVERIFY(kept.isEmpty());
        // One that can't even be read is set aside, not lost.
        QVERIFY(QFile::setPermissions(options.settingsFile(), QFileDevice::Permissions()));
        QVERIFY(repairEngineSettings(options, &kept));
        QCOMPARE(unsafeEngineSetting(options), QString());
        QVERIFY(QFileInfo::exists(kept));
        // Repairs in quick succession each keep their own copy.
        QSet<QString> copies;
        for (int i = 0; i < 50; ++i) {
            QVERIFY(QFile::remove(options.settingsFile()));
            QVERIFY(write(options.settingsFile(), "{}"));
            QVERIFY(repairEngineSettings(options, &kept));
            copies.insert(kept);
        }
        QCOMPARE(copies.size(), 50);
    }

    void seesTheTunnel() {
        const QList<QHostAddress> held{QHostAddress("10.14.0.2")};
        QVERIFY(VpnMonitor::carries(QNetworkInterface::IsUp, held, "10.14.0.2"));
        QVERIFY(!VpnMonitor::carries(QNetworkInterface::CanBroadcast, held, "10.14.0.2")); // link down
        QVERIFY(!VpnMonitor::carries(QNetworkInterface::IsUp, held, "10.14.0.3"));
        QVERIFY(VpnMonitor::interfaceHolds("lo", "127.0.0.1"));
        QVERIFY(!VpnMonitor::interfaceHolds("lo", "10.14.0.2"));
        QVERIFY(!VpnMonitor::interfaceHolds("no-such-tunnel", "127.0.0.1"));
    }

    void trashesAWholeFolder() {
        QTemporaryDir dir;
        make(dir.filePath("T/a.bin"));
        make(dir.filePath("T/sub/b.bin.part"));
        make(dir.filePath("neighbour"));
        const auto result = Trash::files(dir.path(), "T", {"T/a.bin", "T/sub/b.bin", "T/missing"});
        QVERIFY2(result.ok, qPrintable(result.message));
        QVERIFY(!QFileInfo::exists(dir.filePath("T")));
        QVERIFY(QFileInfo::exists(dir.filePath("neighbour")));
        QVERIFY(QFileInfo::exists(m_home.filePath("data/Trash/files/T/sub/b.bin.part")));
        // Only the folder: the check's own file leaves nothing behind.
        QVERIFY(QDir(dir.path()).entryList({".echo-torrent*"}, QDir::Files | QDir::Hidden).isEmpty());
        QVERIFY(QDir(m_home.filePath("data/Trash/files")).entryList({".echo-torrent*"}, QDir::Files | QDir::Hidden).isEmpty());
    }

    void leavesWhatIsNotTheTorrents() {
        QTemporaryDir dir;
        make(dir.filePath("U/a.bin"));
        make(dir.filePath("U/deep/c.bin"));
        make(dir.filePath("U/mine.srt"));
        const auto result = Trash::files(dir.path(), "U", {"U/a.bin", "U/deep/c.bin"});
        QVERIFY2(result.ok, qPrintable(result.message));
        QVERIFY(QFileInfo::exists(dir.filePath("U/mine.srt")));
        QVERIFY(!QFileInfo::exists(dir.filePath("U/a.bin")));
        QVERIFY(!QFileInfo::exists(dir.filePath("U/deep")));
    }

    void keepsEverythingWithoutATrash() {
        QTemporaryDir dir;
        make(dir.filePath("T/a.bin"));
        const auto none = [](const QString &, QString *) { return false; };
        const auto result = Trash::files(dir.path(), "T", {"T/a.bin"}, none);
        QVERIFY(!result.ok);
        QVERIFY(!result.message.isEmpty());
        QVERIFY(QFileInfo::exists(dir.filePath("T/a.bin")));
        QVERIFY(QDir(dir.path()).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    void putsBackWhatWentWhenTheRestCannot() {
        QTemporaryDir dir;
        make(dir.filePath("T/a.bin"));
        make(dir.filePath("T/b.bin"));
        make(dir.filePath("T/mine"));
        int calls = 0;
        const auto second = [&calls](const QString &path, QString *to) {
            // The check, the first file, then a failure.
            return ++calls < 3 && QFile::moveToTrash(path, to);
        };
        const auto result = Trash::files(dir.path(), "T", {"T/a.bin", "T/b.bin"}, second);
        QVERIFY(!result.ok);
        QVERIFY(QFileInfo::exists(dir.filePath("T/a.bin")));
        QVERIFY(QFileInfo::exists(dir.filePath("T/b.bin")));
    }

    void refusesPathsOutsideTheFolder() {
        QTemporaryDir dir, outside;
        make(outside.filePath("precious"));
        QDir(dir.path()).mkdir("T");
        QVERIFY(QFile::link(outside.path(), dir.filePath("T/link")));
        QVERIFY(!Trash::files(dir.path(), "T", {"T/link/precious"}).ok);
        QVERIFY(!Trash::files(dir.path(), "T", {"T/../precious"}).ok);
        QVERIFY(!Trash::files(dir.path(), "..", {"../precious"}).ok);
        QVERIFY(!Trash::files(dir.path(), "T", {outside.filePath("precious")}).ok);
        QVERIFY(QFileInfo::exists(outside.filePath("precious")));
        // Files that have gone missing are not passed off as removed.
        QVERIFY(!Trash::files(dir.path(), "T", {"T/gone"}, {}, true).ok);
    }
};

QTEST_GUILESS_MAIN(EngineTests)
#include "engine_tests.moc"
