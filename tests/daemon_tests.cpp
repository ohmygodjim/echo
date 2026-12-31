// The real backend against a throwaway transmission-daemon of its own: its
// config, socket and files live in a temporary folder, it listens on loopback
// only, and DHT, PEX, LPD, port forwarding and uTP are off. The data comes from
// the little seeder in peer.h.
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include "health.h"

#include <csignal>

#include "fixtures.h"
#include "keeper.h"
#include "names.h"
#include "peer.h"
#include "probe.h"
#include "rpc_support.h"
#include "rpcbackend.h"

class DaemonTests : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    RpcOptions m_options;
    std::unique_ptr<Session> m_session;
    std::unique_ptr<QSignalSpy> m_actions;
    int m_port = 0;
    bool m_noTrash = false;
    MadeTorrent m_film, m_single, m_folder, m_magnet;

    QString path(const QString &relative) const { return m_dir->filePath(relative); }
    QString downloads(const QString &relative) const { return m_options.downloadDir + "/" + relative; }
    QString films(const QString &relative) const { return m_options.moviesDir + "/" + relative; }
    qint64 daemon() const { return Probe::findDaemon(m_options.engineDir); }

    static QByteArray noise(qsizetype size) {
        QByteArray data(size, Qt::Uninitialized);
        for (char &c : data)
            c = char(QRandomGenerator::global()->generate());
        return data;
    }

    static QByteArray contents(const QString &file) {
        QFile f(file);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    QVariant row(const MadeTorrent &t, const char *role) const {
        return m_session->torrents.get(t.hash()).value(role);
    }
    QString state(const MadeTorrent &t) const { return row(t, "state").toString(); }

    // The next action's outcome.
    bool action(const QString &name, QString *message = nullptr) {
        const bool arrived = QTest::qWaitFor([this] { return !m_actions->isEmpty(); }, 15000);
        if (!arrived) {
            qWarning() << "no actionFinished for" << name;
            return false;
        }
        const QList<QVariant> result = m_actions->takeFirst();
        if (result[0].toString() != name)
            qWarning() << "expected" << name << "got" << result;
        if (message)
            *message = result[2].toString();
        else if (!result[1].toBool())
            qWarning() << result;
        return result[0].toString() == name && result[1].toBool();
    }

    void newSession() {
        m_actions.reset();
        m_session.reset();
        m_session = std::make_unique<Session>(std::make_unique<RpcBackend>(m_options));
        m_actions = std::make_unique<QSignalSpy>(&m_session->engine, &Engine::actionFinished);
        m_session->start();
    }

    void download(const MadeTorrent &t) {
        const QString file = path(t.name + ".torrent");
        QVERIFY(write(file, t.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(action("add"));
        Peer seeder(t, m_port);
        QTRY_VERIFY_WITH_TIMEOUT(row(t, "finished").toBool(), 30000);
        QTRY_COMPARE(state(t), QString("seeding"));
    }

    // The daemon hands the first block to a leecher.
    void verifySeeding(const MadeTorrent &t) {
        Peer leecher(t, m_port, true);
        QTRY_VERIFY_WITH_TIMEOUT(!leecher.got.isEmpty(), 30000);
        QCOMPARE(leecher.got, t.content.left(leecher.got.size()));
    }

    // A move leaves a torrent paused; resumed, it seeds from where it went.
    void resumeAndVerifySeeding(const MadeTorrent &t) {
        m_session->torrents.resume(t.hash());
        QVERIFY(action("resume"));
        verifySeeding(t);
    }

    // A film of feature length, small enough to pass in a moment.
    MadeTorrent feature(const QString &torrent, const QString &file) {
        const QString made = path("feature.mp4");
        QProcess ffmpeg;
        ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-f", "lavfi", "-i", "color=c=black:s=1920x800:r=1/10", "-t",
                                "3100", "-pix_fmt", "yuv420p", "-preset", "ultrafast", "-metadata",
                                "title=" + torrent, made});
        if (!ffmpeg.waitForFinished(60000))
            qWarning("ffmpeg didn't finish");
        return MadeTorrent::make(torrent, {{file, contents(made)}});
    }
    QString name(const MadeTorrent &t) {
        RpcClient rpc;
        rpc.setSocketPath(m_options.socketPath);
        QString found;
        QEventLoop loop;
        rpc.call("torrent_get", {{"ids", QJsonArray{t.hash()}}, {"fields", QJsonArray{"name"}}}, 5000,
                 [&](const RpcReply &r) {
                     found = r.result.value("torrents").toArray().at(0).toObject().value("name").toString();
                     loop.quit();
                 });
        loop.exec();
        return found;
    }
    void rounds(Keeper &keeper, const std::function<bool()> &done) {
        QElapsedTimer took;
        took.start();
        while (!done() && took.elapsed() < 30000) {
            keeper.step();
            QTest::qWait(100);
        }
        QVERIFY(done());
    }
    void startDaemon() {
        QFile::remove(m_options.socketPath); // a killed one leaves it
        QTRY_COMPARE(m_session->engine.state(), Engine::Stopped);
        m_session->engine.startEngine();
        QVERIFY(action("startEngine"));
    }

    void stopDaemon(int signal = SIGTERM) {
        const qint64 pid = daemon();
        if (pid <= 0)
            return;
        ::kill(pid_t(pid), signal);
        QTRY_COMPARE_WITH_TIMEOUT(daemon(), qint64(0), 20000);
    }

private slots:
    void initTestCase() {
        if (EngineHealth::binary().isEmpty())
            QSKIP("Echo's engine isn't built");
        qputenv("TRANSMISSION_WEB_HOME", "/nonexistent");
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        // Its own trash, and no way out to the network for the daemon.
        qputenv("HOME", m_dir->path().toUtf8());
        qputenv("XDG_DATA_HOME", path("data").toUtf8());
        for (const char *proxy : {"http_proxy", "https_proxy", "ALL_PROXY"})
            qputenv(proxy, "http://127.0.0.1:9");
        for (const char *folder : {"data", "dl", "Movies", "c"})
            QVERIFY(QDir(m_dir->path()).mkdir(folder));

        QTcpServer free;
        QVERIFY(free.listen(QHostAddress::LocalHost));
        m_port = free.serverPort();
        free.close();

        m_options = throwawayOptions(m_dir->path());
        m_options.peerPort = m_port;
        m_options.actionTimeoutMs = 8000;
        m_options.startCommand = {EngineHealth::binary(), "-g", m_options.engineDir, "--no-portmap"};
        m_options.moveToTrash = [this](const QString &file, QString *to) {
            return !m_noTrash && QFile::moveToTrash(file, to);
        };
        QVERIFY(write(path("c/echo-torrent.json"), QJsonDocument(QJsonObject{{"downloadDir", m_options.downloadDir},
                                                                      {"moviesDir", m_options.moviesDir}}).toJson()));
        // Echo's own first-run settings, plus what a test must have off.
        QVERIFY(createEngineSettings(m_options, m_options.downloadDir));
        QJsonObject settings = QJsonDocument::fromJson(contents(m_options.settingsFile())).object();
        settings.insert("dht-enabled", false);
        settings.insert("pex-enabled", false);
        settings.insert("utp-enabled", false);
        QVERIFY(write(m_options.settingsFile(), QJsonDocument(settings).toJson()));

        QByteArray video = noise(60000);
        if (!QStandardPaths::findExecutable("ffmpeg").isEmpty()) {
            const QString made = path("video.mp4");
            QProcess ffmpeg;
            ffmpeg.start("ffmpeg", {"-v", "error", "-f", "lavfi", "-i", "testsrc=size=1920x800:rate=5:duration=2",
                                    "-pix_fmt", "yuv420p", made});
            QVERIFY(ffmpeg.waitForFinished(30000));
            video = contents(made);
        }
        m_film = MadeTorrent::make("The.Paper.Lighthouse.2019.WEB",
                                   {{"film.mp4", video}, {"extras/notes.txt", noise(3000)}});
        m_single = MadeTorrent::make("Lone.Film.2001.mp4", {{"Lone.Film.2001.mp4", noise(50000)}});
        m_folder = MadeTorrent::make("Some Folder", {{"one.bin", noise(40000)}, {"two.bin", noise(20000)}});
        m_magnet = MadeTorrent::make("magnet.bin", {{"magnet.bin", noise(70000)}});
    }

    void cleanupTestCase() {
        m_actions.reset();
        m_session.reset();
        if (!m_dir)
            return;
        ::kill(pid_t(std::max<qint64>(daemon(), 0)), daemon() > 0 ? SIGCONT : 0);
        stopDaemon();
    }

    void startsTheEngine() {
        newSession();
        QTRY_VERIFY(m_session->isReady());
        QCOMPARE(m_session->engine.state(), Engine::Stopped);
        QCOMPARE(daemon(), qint64(0));
        m_session->engine.startEngine();
        QVERIFY(action("startEngine"));
        QCOMPARE(m_session->engine.state(), Engine::Ready);
        QVERIFY(daemon() > 0);
        QTRY_VERIFY(m_session->vpn.connected());
        QTRY_VERIFY(m_session->vpn.locked());
        QTRY_VERIFY(m_session->engine.freeBytes() > 0);
        QVERIFY(m_session->engine.driveMounted());
        QCOMPARE(QFileInfo(m_options.socketPath).permissions() & (QFile::ReadGroup | QFile::ReadOther),
                 QFileDevice::Permissions());
        m_session->engine.startEngine();
        QString message;
        QVERIFY(action("startEngine", &message));
    }

    void downloadsAFileWithPauseResumeAndLimits() {
        const MadeTorrent big = MadeTorrent::make("big.bin", {{"big.bin", noise(1500000)}});
        const QString file = path("big.torrent");
        QVERIFY(write(file, big.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QString message;
        QVERIFY(action("add", &message));
        QVERIFY2(message.contains("big.bin"), qPrintable(message));
        QTRY_COMPARE(m_session->torrents.count(), 1);

        m_session->details.setHash(big.hash());
        QTRY_VERIFY(!m_session->details.options().isEmpty());
        m_session->details.setOption("downloadLimit", 150);
        QVERIFY(action("option"));
        m_session->details.setOption("downloadLimited", true);
        QVERIFY(action("option"));
        QTRY_COMPARE(m_session->details.options().value("downloadLimited").toBool(), true);

        Peer seeder(big, m_port);
        QTRY_VERIFY_WITH_TIMEOUT(row(big, "progress").toDouble() > 0.02, 20000);
        QCOMPARE(state(big), QString("downloading"));
        QTRY_VERIFY(row(big, "downRate").toLongLong() > 0);
        QTRY_VERIFY(m_session->details.peers()->rowCount() > 0);

        m_session->torrents.pause(big.hash());
        QVERIFY(action("pause"));
        QTRY_COMPARE(state(big), QString("paused"));
        const double paused = row(big, "progress").toDouble();
        QVERIFY(paused < 1);
        QTest::qWait(600);
        QCOMPARE(row(big, "progress").toDouble(), paused);

        m_session->torrents.resume(big.hash());
        QVERIFY(action("resume"));
        QTRY_COMPARE(state(big), QString("downloading"));
        m_session->details.setOption("downloadLimited", false);
        QVERIFY(action("option"));
        QTRY_VERIFY_WITH_TIMEOUT(row(big, "finished").toBool(), 40000);
        QCOMPARE(contents(downloads("big.bin")), big.content);

        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(!action("add", &message) && !message.isEmpty());

        m_session->torrents.verify(big.hash());
        QVERIFY(action("verify"));
        QTRY_COMPARE_WITH_TIMEOUT(state(big), QString("seeding"), 20000);
        QCOMPARE(row(big, "progress").toDouble(), 1.0);

        m_session->engine.pauseAll();
        QVERIFY(action("pauseAll"));
        QTRY_COMPARE(state(big), QString("paused"));
        m_session->engine.resumeAll();
        QVERIFY(action("resumeAll"));
        m_session->engine.setAltSpeed(true);
        QVERIFY(action("altSpeed"));
        QVERIFY(m_session->engine.altSpeed());
        m_session->engine.setAltSpeed(false);
        QVERIFY(action("altSpeed"));

        // Removed, keeping the files.
        m_session->details.setHash({});
        m_session->torrents.remove(big.hash(), false);
        QVERIFY(action("remove"));
        QTRY_COMPARE(m_session->torrents.count(), 0);
        QCOMPARE(contents(downloads("big.bin")), big.content);
    }

    void addsAMagnet() {
        m_session->engine.addMagnet(m_magnet.magnet());
        QVERIFY(action("add"));
        Peer seeder(m_magnet, m_port);
        QTRY_VERIFY_WITH_TIMEOUT(row(m_magnet, "finished").toBool(), 40000);
        QCOMPARE(contents(downloads("magnet.bin")), m_magnet.content);
        QVERIFY(row(m_magnet, "magnet").toString().contains(m_magnet.hash()));
    }

    void choosesFilesAndPriorities() {
        const QString file = path("folder.torrent");
        QVERIFY(write(file, m_folder.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(action("add"));
        QTRY_VERIFY(!state(m_folder).isEmpty());
        m_session->details.setHash(m_folder.hash());
        QTRY_COMPARE(m_session->details.files()->rowCount(), 2);
        QCOMPARE(m_session->details.info().value("name").toString(), QString("Some Folder"));
        QCOMPARE(m_session->details.files()->property("count").toInt(), 2);
        m_session->details.setFileWanted(1, false);
        QVERIFY(action("file"));
        m_session->details.setFilePriority(0, 1);
        QVERIFY(action("file"));
        auto *files = static_cast<RowModel *>(m_session->details.files());
        QTRY_COMPARE(files->row(1).value("wanted").toBool(), false);
        QTRY_COMPARE(files->row(0).value("priority").toInt(), 1);
        QCOMPARE(files->row(0).value("name").toString(), QString("one.bin"));
        m_session->details.setOption("seedRatioMode", "unlimited");
        QVERIFY(action("option"));
        m_session->details.setOption("sequential", true);
        QVERIFY(action("option"));
        QTRY_COMPARE(m_session->details.options().value("seedRatioMode").toString(), QString("unlimited"));
        QTRY_COMPARE(m_session->details.options().value("sequential").toBool(), true);
        m_session->details.setFileWanted(1, true);
        QVERIFY(action("file"));
        Peer seeder(m_folder, m_port);
        QTRY_VERIFY_WITH_TIMEOUT(row(m_folder, "finished").toBool(), 30000);
        m_session->details.setHash({});
    }

    void filesAFolderFilmAndLeavesItPaused() {
        download(m_film);
        // Someone's own file beside the torrent's.
        QVERIFY(write(downloads(m_film.name + "/mine.srt"), "subtitles"));
        const bool video = !QStandardPaths::findExecutable("ffmpeg").isEmpty();
        const QString wanted = video ? "The Paper Lighthouse (2019) (1080p)" : "The Paper Lighthouse (2019)";
        QTRY_COMPARE_WITH_TIMEOUT(m_session->movies.suggest(m_film.hash()).value("folderName").toString(), wanted,
                                  15000);
        QCOMPARE(m_session->movies.suggest(m_film.hash()).value("targetPath").toString(), films(wanted));

        // A folder that differs only in case is in the way.
        const QString other = wanted.toUpper();
        QVERIFY(QDir(m_options.moviesDir).mkdir(other));
        QVERIFY(write(films(other + "/film.mp4"), "theirs"));
        QSignalSpy failed(&m_session->movies, &Movies::moveFailed);
        m_session->movies.move(m_film.hash(), wanted);
        QString message;
        QVERIFY(!action("move", &message));
        QCOMPARE(failed.size(), 1);
        QCOMPARE(contents(films(other + "/film.mp4")), QByteArray("theirs"));
        QCOMPARE(row(m_film, "name").toString(), m_film.name);
        QVERIFY(QFileInfo::exists(downloads(m_film.name + "/film.mp4")));
        QTRY_VERIFY(m_session->movies.suggest(m_film.hash()).value("exists").toBool());
        QVERIFY(QDir(films(other)).removeRecursively());

        // So is one in the downloads, which the rename would have met.
        QVERIFY(QDir(m_options.downloadDir).mkdir(other));
        m_session->movies.move(m_film.hash(), wanted);
        QVERIFY(!action("move", &message));
        QCOMPARE(row(m_film, "name").toString(), m_film.name);
        QVERIFY(QDir(m_options.downloadDir).rmdir(other));

        QSignalSpy moved(&m_session->movies, &Movies::moved);
        m_session->movies.move(m_film.hash(), wanted);
        QVERIFY2(action("move", &message), qPrintable(message));
        QCOMPARE(moved.size(), 1);
        QCOMPARE(moved.first().at(1).toString(), films(wanted));
        QCOMPARE(contents(films(wanted + "/film.mp4")) + contents(films(wanted + "/extras/notes.txt")),
                 m_film.content);
        QCOMPARE(contents(downloads(wanted + "/mine.srt")), QByteArray("subtitles"));
        QVERIFY2(message.contains("stayed"), qPrintable(message));
        QTRY_COMPARE(row(m_film, "name").toString(), wanted);
        QTRY_COMPARE(row(m_film, "folder").toString(), m_options.moviesDir);
        QTRY_COMPARE(state(m_film), QString("paused"));
        // Written out at once: a crash mustn't send it back to the downloads.
        const QString resume = m_options.engineDir + "/resume/" + m_film.hash() + ".resume";
        const QByteArray folder = m_options.moviesDir.toUtf8();
        QVERIFY(contents(resume).contains("11:destination" + QByteArray::number(folder.size()) + ":" + folder));
        resumeAndVerifySeeding(m_film);

        m_session->movies.move(m_film.hash(), wanted);
        QVERIFY(!action("move", &message));
        QVERIFY2(message.contains("already"), qPrintable(message));
    }

    void renamesByLetterCaseAlone() {
        const MadeTorrent t = MadeTorrent::make("Case Film (2005)",
                                                {{"a.mp4", noise(30000)}, {"b.nfo", noise(100)}});
        download(t);
        QString message;
        m_session->movies.move(t.hash(), "case film (2005)");
        QVERIFY2(action("move", &message), qPrintable(message));
        QCOMPARE(QDir(m_options.moviesDir).entryList({"case*"}, QDir::Dirs), QStringList{"case film (2005)"});
        QCOMPARE(contents(films("case film (2005)/a.mp4")) + contents(films("case film (2005)/b.nfo")), t.content);
        QVERIFY(!QFileInfo::exists(downloads(t.name)));
        QTRY_COMPARE(state(t), QString("paused"));
        resumeAndVerifySeeding(t);
    }

    void filesALooseFileInAFolderOfItsOwn() {
        download(m_single);
        // A library on another filesystem would mean a copy, so it's refused.
        const RpcOptions before = m_options;
        m_options.moviesDir = "/proc/echo-torrent-library";
        newSession();
        QTRY_VERIFY(!state(m_single).isEmpty());
        QString refusal;
        m_session->movies.move(m_single.hash(), "Elsewhere");
        QVERIFY(!action("move", &refusal));
        QVERIFY2(refusal.contains("another drive"), qPrintable(refusal));
        m_options = before;
        newSession();
        QTRY_VERIFY(!state(m_single).isEmpty());
        QCOMPARE(m_session->movies.suggest(m_single.hash()).value("folderName").toString(), QString("Lone Film (2001)"));
        QString message;
        m_session->movies.move(m_single.hash(), "Lone Film (2001)");
        QVERIFY2(action("move", &message), qPrintable(message));
        QCOMPARE(contents(films("Lone Film (2001)/" + m_single.name)), m_single.content);
        QVERIFY(!QFileInfo::exists(downloads(m_single.name)));
        QTRY_COMPARE(row(m_single, "folder").toString(), films("Lone Film (2001)"));
        QTRY_COMPARE(state(m_single), QString("paused"));
        resumeAndVerifySeeding(m_single);
    }

    // Two torrents over the same files: trashing one would break the other.
    void keepsFilesAnotherTorrentUses() {
        const MadeTorrent twin = MadeTorrent::make("Some Folder", {{"one.bin", m_folder.content.left(40000)}});
        const QString file = path("twin.torrent");
        QVERIFY(write(file, twin.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(action("add"));
        QTRY_VERIFY(!state(twin).isEmpty());
        m_session->torrents.remove(m_folder.hash(), true);
        QString message;
        QVERIFY(!action("remove", &message));
        QVERIFY2(message.contains("Another torrent"), qPrintable(message));
        QVERIFY(QFileInfo::exists(downloads("Some Folder/one.bin")));
        m_session->torrents.remove(twin.hash(), false);
        QVERIFY(action("remove"));
        QTRY_VERIFY(state(twin).isEmpty());
    }

    void keepsTheFilesWhenThereIsNoTrash() {
        m_noTrash = true;
        m_session->torrents.remove(m_folder.hash(), true);
        QString message;
        QVERIFY(!action("remove", &message));
        m_noTrash = false;
        QVERIFY2(message.contains("trash"), qPrintable(message));
        QCOMPARE(contents(downloads("Some Folder/one.bin")) + contents(downloads("Some Folder/two.bin")),
                 m_folder.content);
        QTRY_COMPARE(state(m_folder), QString("seeding"));
    }

    void removesToTheTrash() {
        m_session->torrents.remove(m_folder.hash(), true);
        QString message;
        QVERIFY2(action("remove", &message), qPrintable(message));
        QTRY_VERIFY(state(m_folder).isEmpty());
        QVERIFY(!QFileInfo::exists(downloads("Some Folder")));
        QCOMPARE(contents(path("data/Trash/files/Some Folder/one.bin"))
                     + contents(path("data/Trash/files/Some Folder/two.bin")),
                 m_folder.content);
    }

    // Renaming finished films: the helper's rounds against this daemon.
    void renamesAFinishedFilm() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper keeper(m_options);
        keeper.step(); // the first look: what is here already stays
        const MadeTorrent film = feature("Keeper.Film.2015.1080p", "movie.mp4");
        download(film);
        const QString made = "Keeper Film (2015) (1080p)";
        rounds(keeper, [&] { return name(film) == made; });
        QCOMPARE(contents(downloads(made + "/movie.mp4")), film.content);
        QVERIFY(!QFileInfo::exists(downloads(film.name)));
        verifySeeding(film);
        QTRY_COMPARE(m_session->movies.renameInfo(film.hash()).value("state").toString(), QString("renamed"));
        QCOMPARE(m_session->movies.note().value("to").toString(), made);
        // Move to Movies takes the name as it is.
        QCOMPARE(m_session->movies.suggest(film.hash()).value("folderName").toString(), made);

        // The window's clicks, answered by the helper.
        QTimer helper;
        bool busy = false;
        connect(&helper, &QTimer::timeout, this, [&] {
            if (!busy) {
                busy = true;
                keeper.step();
                busy = false;
            }
        });
        helper.start(200);
        QString message;
        m_session->movies.undoRename(film.hash());
        QVERIFY2(action("undoRename", &message), qPrintable(message));
        QVERIFY2(message.contains(film.name), qPrintable(message));
        QCOMPARE(contents(downloads(film.name + "/movie.mp4")), film.content);
        QTRY_VERIFY(m_session->movies.note().value("hash").toString() != film.hash());
        QTest::qWait(1000);
        QCOMPARE(name(film), film.name); // never again by itself

        m_session->movies.rename(film.hash(), "My Own Name");
        QVERIFY2(action("rename", &message), qPrintable(message));
        QCOMPARE(contents(downloads("My Own Name/movie.mp4")), film.content);
        helper.stop();
        QTRY_COMPARE(name(film), QString("My Own Name"));
        verifySeeding(film);
        m_session->movies.move(film.hash(), "My Own Name");
        QVERIFY2(action("move", &message), qPrintable(message));
        QCOMPARE(contents(films("My Own Name/movie.mp4")), film.content);
    }

    void finishesARenameCutShort_data() {
        QTest::addColumn<QString>("point");
        QTest::addColumn<bool>("single");
        for (const char *point : {"journaled", "renamed", "stopped"})
            QTest::newRow(point) << QString(point) << false;
        for (const char *point : {"folder", "renamed", "stopped"})
            QTest::newRow(qPrintable(QString("single ") + point)) << QString(point) << true;
    }
    void finishesARenameCutShort() {
        QFETCH(QString, point);
        QFETCH(bool, single);
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper(m_options).step();
        static int count = 0;
        const QString title = QString("Cut %1").arg(++count);
        const QString release = title + " 2016 1080p" + (single ? ".mp4" : "");
        const MadeTorrent film = feature(release, single ? release : "movie.mp4");
        const QString made = title + " (2016) (1080p)";
        const QString inside = single ? made + "/" + release : made + "/movie.mp4";
        download(film);

        RpcOptions cutting = m_options;
        bool cut = false;
        cutting.cutRename = [&](const QString &at) { return at == point && (cut = true); };
        {
            Keeper first(cutting);
            rounds(first, [&] { return cut; });
        }
        QVERIFY(!Names::Store(m_options.configDir).read().journal.hash.isEmpty());
        Keeper second(m_options);
        rounds(second, [&] {
            const Names::State s = Names::Store(m_options.configDir).read();
            return s.journal.hash.isEmpty() && s.torrents.value(film.hash()).state == "renamed";
        });
        QCOMPARE(contents(downloads(inside)), film.content);
        QTRY_COMPARE(state(film), QString("seeding"));
        verifySeeding(film);
    }

    void onlyOffersWhenFfprobeCannotBeShutIn() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        RpcOptions without = m_options;
        without.sandbox = "/usr/bin/false";
        Keeper keeper(without);
        keeper.step();
        const MadeTorrent film = feature("Kept.Outside.2014.1080p", "movie.mp4");
        download(film);
        const Names::Store store(m_options.configDir);
        rounds(keeper, [&] { return store.read().torrents.value(film.hash()).state == "offer"; });
        QCOMPARE(store.read().torrents.value(film.hash()).reason, QString("probe"));
        QCOMPARE(contents(downloads("Kept.Outside.2014.1080p/movie.mp4")), film.content);
    }

    void leavesANameAnotherTorrentHasYetToFill() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper keeper(m_options);
        keeper.step();
        // In the list under that name, with nothing on the disk.
        const MadeTorrent waiting = MadeTorrent::make("Taken Name (2013) (1080p)", {{"other.mp4", noise(100000)}});
        const QString file = path("waiting.torrent");
        QVERIFY(write(file, waiting.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(action("add"));
        const MadeTorrent film = feature("Taken.Name.2013.1080p", "movie.mp4");
        download(film);
        QVERIFY(!QFileInfo::exists(downloads("Taken Name (2013) (1080p)")));
        const Names::Store store(m_options.configDir);
        rounds(keeper, [&] { return store.read().torrents.value(film.hash()).state == "offer"; });
        QCOMPARE(store.read().torrents.value(film.hash()).reason, QString("clash"));
        QCOMPARE(contents(downloads("Taken.Name.2013.1080p/movie.mp4")), film.content);
    }

    void dropsARenameWhoseFolderIsGoneButNotOneUnplugged() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper(m_options).step();
        const MadeTorrent film = feature("Folder.Gone.2012.1080p", "movie.mp4");
        download(film);
        RpcOptions cutting = m_options;
        bool cut = false;
        cutting.cutRename = [&](const QString &at) { return at == "journaled" && (cut = true); };
        {
            Keeper first(cutting);
            rounds(first, [&] { return cut; });
        }
        const Names::Store store(m_options.configDir);
        QVERIFY(!store.read().journal.hash.isEmpty());
        const QString away = path("away");
        QVERIFY(QDir().rename(m_options.downloadDir, away));

        // On a drive that isn't there: waited for.
        RpcOptions unplugged = m_options;
        unplugged.downloadMount = m_options.downloadDir;
        unplugged.mountTable = path("no-mounts");
        QVERIFY(write(unplugged.mountTable, {}));
        Keeper waiting(unplugged);
        for (int i = 0; i < 3; ++i)
            waiting.step();
        QCOMPARE(store.read().journal.hash, film.hash());

        Keeper keeper(m_options);
        rounds(keeper, [&] { return store.read().journal.hash.isEmpty(); });
        // And the next film is renamed as ever, the folder back for the others.
        QVERIFY(QDir().rename(away, m_options.downloadDir));
        const MadeTorrent next = feature("Still.Working.2011.1080p", "movie.mp4");
        download(next);
        rounds(keeper, [&] { return store.read().torrents.value(next.hash()).state == "renamed"; });
    }

    // A crash loses what the daemon hadn't written down; the disk is believed.
    void healsANameTheEngineForgot() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper keeper(m_options);
        keeper.step();
        const MadeTorrent film = feature("Forgotten.Film.2017.1080p", "movie.mp4");
        download(film);
        m_session->torrents.pause(film.hash());
        QVERIFY(action("pause"));
        QTRY_COMPARE(state(film), QString("paused"));
        // Written down as it is now, before the rename.
        stopDaemon();
        startDaemon();
        const QString made = "Forgotten Film (2017) (1080p)";
        rounds(keeper, [&] { return name(film) == made; });
        QCOMPARE(state(film), QString("paused"));
        stopDaemon(SIGKILL);
        startDaemon();
        QTRY_VERIFY_WITH_TIMEOUT(!name(film).isEmpty(), 20000);
        rounds(keeper, [&] { return name(film) == made; });
        // Still stopped; the engine's "no files" stays until it is resumed.
        QVERIFY(state(film) == "paused" || state(film) == "error");
        QCOMPARE(contents(downloads(made + "/movie.mp4")), film.content);
        m_session->torrents.resume(film.hash());
        QVERIFY(action("resume"));
        QTRY_COMPARE_WITH_TIMEOUT(state(film), QString("seeding"), 20000);
        verifySeeding(film);
    }

    void tidiesAFolderItMadeOnceTheFilmIsRemoved() {
        if (QStandardPaths::findExecutable("ffmpeg").isEmpty())
            QSKIP("ffmpeg isn't here");
        Keeper keeper(m_options);
        keeper.step();
        const MadeTorrent film = feature("Thrown.Away.2018.1080p.mp4", "Thrown.Away.2018.1080p.mp4");
        download(film);
        const QString made = "Thrown Away (2018) (1080p)";
        rounds(keeper, [&] { return QFileInfo::exists(downloads(made + "/" + film.name)); });
        // The list shows the folder, so that the change can be seen.
        QTRY_COMPARE(row(film, "name").toString(), made);
        m_session->torrents.remove(film.hash(), true);
        QVERIFY(action("remove"));
        rounds(keeper, [&] { return !QFileInfo::exists(downloads(made)); });

        // And once it has been filed from there.
        const MadeTorrent filed = feature("Filed.Away.2019.1080p.mp4", "Filed.Away.2019.1080p.mp4");
        download(filed);
        const QString folder = "Filed Away (2019) (1080p)";
        rounds(keeper, [&] { return row(filed, "name").toString() == folder; });
        QCOMPARE(m_session->movies.suggest(filed.hash()).value("folderName").toString(), folder);
        m_session->movies.move(filed.hash(), folder);
        QString message;
        QVERIFY2(action("move", &message), qPrintable(message));
        QCOMPARE(contents(films(folder + "/" + filed.name)), filed.content);
        rounds(keeper, [&] { return !QFileInfo::exists(downloads(folder)); });
        QTRY_VERIFY(m_session->movies.renameInfo(filed.hash()).isEmpty());
    }

    void trashingWhatNeverDownloadedLeavesWhatWasThere() {
        const MadeTorrent t = MadeTorrent::make("Mine Already", {{"a.bin", noise(30000)}, {"b.bin", noise(100)}});
        QVERIFY(QDir().mkpath(downloads(t.name)));
        QVERIFY(write(downloads(t.name + "/a.bin"), "my own a"));
        QVERIFY(write(downloads(t.name + "/b.bin"), "my own b"));
        for (const char *name : {"/a.bin", "/b.bin"}) {
            QFile mine(downloads(t.name + name));
            QVERIFY(mine.open(QIODevice::ReadWrite));
            QVERIFY(mine.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime));
        }
        const QString file = path("mine.torrent");
        QVERIFY(write(file, t.file()));
        m_session->engine.addFile(QUrl::fromLocalFile(file));
        QVERIFY(action("add"));
        QTRY_VERIFY(!state(t).isEmpty());
        QTRY_VERIFY(state(t) != "checking");
        QString message;
        m_session->torrents.remove(t.hash(), true);
        QVERIFY2(action("remove", &message), qPrintable(message));
        QVERIFY2(message.contains("no files were touched"), qPrintable(message));
        QTRY_VERIFY(state(t).isEmpty());
        QCOMPARE(contents(downloads(t.name + "/a.bin")) + contents(downloads(t.name + "/b.bin")),
                 QByteArray("my own amy own b"));
        QCOMPARE(QDir(downloads(t.name)).entryList(QDir::Files), (QStringList{"a.bin", "b.bin"}));
    }

    void refusesWithoutItsDrive() {
        const RpcOptions before = m_options;
        m_options.downloadDir = "/mnt/echo-torrent-no-such-drive/dl";
        m_options.downloadMount = "/mnt/echo-torrent-no-such-drive";
        newSession();
        QTRY_VERIFY(m_session->isReady());
        QTRY_VERIFY(!m_session->engine.driveMounted());
        m_session->engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'e'));
        QString message;
        QVERIFY(!action("add", &message));
        QVERIFY(message.contains("echo-torrent-no-such-drive"));
        QVERIFY(!QFileInfo::exists("/mnt/echo-torrent-no-such-drive"));
        m_options = before;
        newSession();
        QTRY_VERIFY(m_session->isReady());
    }

    // Silent but alive and idle: never "stopped".
    void waitsOutASilentDaemon() {
        QTRY_COMPARE(m_session->engine.state(), Engine::Ready);
        const qint64 pid = daemon();
        QVERIFY(::kill(pid_t(pid), SIGSTOP) == 0);
        QTRY_VERIFY_WITH_TIMEOUT(m_session->engine.state() != Engine::Ready, 10000);
        QCOMPARE(m_session->engine.state(), Engine::Starting);
        QVERIFY(m_session->torrents.count() > 0);
        QCOMPARE(row(m_magnet, "downRate").toLongLong(), 0);
        QVERIFY(::kill(pid_t(pid), SIGCONT) == 0);
        QTRY_COMPARE_WITH_TIMEOUT(m_session->engine.state(), Engine::Ready, 20000);
        QCOMPARE(daemon(), pid);
    }

    void theCommandLineUsesTheSameEngine() {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove("ECHO_APP_FAKE");
        env.insert("ECHO_APP_CONFIG_DIR", m_options.configDir);
        const auto echoTorrent = [&env](const QStringList &arguments, QByteArray *out, QByteArray *err) {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(ECHO_APP_BINARY, arguments);
            if (!process.waitForFinished(20000))
                return -1;
            *out = process.readAllStandardOutput();
            *err = process.readAllStandardError();
            return process.exitCode();
        };
        QByteArray out, err;
        QCOMPARE(echoTorrent({"status"}, &out, &err), 0);
        QJsonObject status = QJsonDocument::fromJson(out).object();
        QCOMPARE(status.value("engine").toString(), QString("ready"));
        QCOMPARE(status.value("torrents").toArray().size(), m_session->torrents.count());
        QCOMPARE(echoTorrent({"pause", m_magnet.hash()}, &out, &err), 0);
        QTRY_COMPARE(state(m_magnet), QString("paused"));
        // The real binary expects the real tunnel, which this loopback daemon
        // isn't on: stopping works, starting is refused.
        QCOMPARE(echoTorrent({"resume", m_magnet.hash()}, &out, &err), 1);
        QVERIFY2(err.contains("VPN"), err.constData());
        QCOMPARE(state(m_magnet), QString("paused"));
        QCOMPARE(echoTorrent({"pause-all"}, &out, &err), 0);
        QCOMPARE(echoTorrent({"resume-all"}, &out, &err), 1);
        QCOMPARE(QJsonDocument::fromJson((echoTorrent({"status"}, &out, &err), out))
                     .object().value("vpn").toObject().value("locked").toBool(true), false);
        m_session->torrents.resume(m_magnet.hash());
        QVERIFY(action("resume"));
        QTRY_COMPARE(state(m_magnet), QString("seeding"));

        const qint64 pid = daemon();
        QVERIFY(::kill(pid_t(pid), SIGSTOP) == 0);
        QElapsedTimer timer;
        timer.start();
        const int code = echoTorrent({"status"}, &out, &err);
        const qint64 took = timer.elapsed();
        const int paused = echoTorrent({"pause", m_magnet.hash()}, &out, &err);
        const QByteArray why = err;
        ::kill(pid_t(pid), SIGCONT);
        QCOMPARE(code, 0);
        QVERIFY2(took < 8000, qPrintable(QString::number(took)));
        QCOMPARE(paused, 1);
        QVERIFY(!why.isEmpty());
    }

    void noticesAKilledDaemonAndRecovers() {
        QTRY_COMPARE(m_session->engine.state(), Engine::Ready);
        const int torrents = m_session->torrents.count();
        QVERIFY(torrents > 0);
        // Settled, so the daemon has its state on disk.
        stopDaemon(SIGTERM);
        QTRY_COMPARE_WITH_TIMEOUT(m_session->engine.state(), Engine::Stopped, 15000);
        QCOMPARE(m_session->torrents.count(), 0);
        QVERIFY(!m_session->vpn.locked());
        m_session->engine.pauseAll();
        QString message;
        QVERIFY(!action("pauseAll", &message));
        m_session->engine.startEngine();
        QVERIFY(action("startEngine"));
        QTRY_COMPARE(m_session->torrents.count(), torrents);

        // Killed outright, the socket file stays behind.
        stopDaemon(SIGKILL);
        QTRY_COMPARE_WITH_TIMEOUT(m_session->engine.state(), Engine::Stopped, 15000);
        m_session->engine.startEngine();
        QVERIFY(action("startEngine"));
        QCOMPARE(m_session->engine.state(), Engine::Ready);
        QTRY_VERIFY(m_session->vpn.locked());
    }
};

QTEST_GUILESS_MAIN(DaemonTests)
#include "daemon_tests.moc"
