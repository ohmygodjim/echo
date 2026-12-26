// The protections that need no daemon of their own: appending safely, the
// shared queue, the mount table, the helper against a stand-in server, what the
// window does differently on a drive without sparse files, and the system files.
#include <tuple>

#include <QJsonObject>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QDir>
#include <QJSEngine>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <pwd.h>
#include <unistd.h>

#include "drive.h"
#include "fixtures.h"
#include "held.h"

#include <sys/stat.h>
#include "keeper.h"
#include "pending.h"
#include "prepare.h"
#include "rpc_support.h"
#include "rpcbackend.h"
#include "updater.h"

namespace {

QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

const QString repo = ECHO_APP_SOURCE_DIR;

// The torrents a stand-in daemon holds, and what was asked of it.
struct Daemon {
    StandIn server;
    QList<QJsonObject> torrents;
    QStringList did; // "stop a…", "start a…", in order

    static QString idOf(const QJsonObject &torrent) { return torrent.value("hash_string").toString(); }

    QJsonObject *find(const QString &hash) {
        for (QJsonObject &t : torrents)
            if (idOf(t) == hash)
                return &t;
        return nullptr;
    }

    bool listen(const QString &socket) {
        server.answer = [this](const StandIn::Request &r) {
            QStringList ids;
            for (const QJsonValue &id : r.params.value("ids").toArray())
                ids << id.toString();
            if (r.method == "session_get")
                return StandIn::result(r, {{"alt_speed_enabled", false}, {"peer_port", 1234},
                                           {"lpd_enabled", false}, {"port_forwarding_enabled", false}});
            if (r.method == "torrent_get") {
                QJsonArray found;
                for (const QJsonObject &t : std::as_const(torrents))
                    if (ids.isEmpty() || ids.contains(idOf(t)))
                        found << t;
                return StandIn::result(r, {{"torrents", found}});
            }
            if (!r.method.startsWith("torrent_"))
                return StandIn::result(r, {{"size_bytes", 1 << 30}});
            const bool all = !r.params.contains("ids");
            for (QJsonObject &t : torrents) {
                if (!all && !ids.contains(idOf(t)))
                    continue;
                did << r.method.mid(8) + " " + idOf(t).left(1);
                if (r.method == "torrent_stop")
                    t.insert("status", 0);
                if (r.method == "torrent_start")
                    t.insert("status", 4);
                if (r.method == "torrent_set_location")
                    t.insert("download_dir", r.params.value("location"));
            }
            if (r.method == "torrent_add") {
                did << "add " + QString(r.params.value("paused").toBool() ? "paused " : "")
                        + r.params.value("download_dir").toString();
                return StandIn::result(r, {{"torrent_added", QJsonObject{{"hash_string", QString(40, 'e')},
                                                                         {"name", "new"}}}});
            }
            return StandIn::result(r, {});
        };
        return server.listen(socket);
    }
};

QJsonObject torrent(QChar letter, const QString &folder, const QString &name, qint64 length, int status = 0) {
    return {{"hash_string", QString(40, letter)},
            {"name", name},
            {"status", status},
            {"download_dir", folder},
            {"percent_done", 0.0},
            {"size_when_done", length},
            {"left_until_done", length},
            {"have_valid", 0},
            {"have_unchecked", 0},
            {"added_date", 0},
            {"error", 0},
            {"eta", -1},
            {"metadata_percent_complete", 1.0},
            {"files", QJsonArray{QJsonObject{{"name", name}, {"length", length}}}},
            {"file_stats", QJsonArray{QJsonObject{{"wanted", true}, {"priority", 0}}}}};
}

// The same with several files, each {name, length, wanted}.
QJsonObject torrentOf(QChar letter, const QString &folder, const QList<std::tuple<QString, qint64, bool>> &list,
                      qint64 piece = 1000) {
    QJsonArray files, stats;
    for (const auto &[name, length, wanted] : list) {
        files << QJsonObject{{"name", name}, {"length", length}};
        stats << QJsonObject{{"wanted", wanted}, {"priority", 0}};
    }
    QJsonObject t = torrent(letter, folder, "several", 1);
    t.insert("files", files);
    t.insert("file_stats", stats);
    t.insert("piece_size", piece);
    return t;
}

// A drive that is a folder, told apart by a mount table of the test's own.
struct Rig {
    QTemporaryDir dir;
    RpcOptions options = throwawayOptions(dir.path());
    Daemon daemon;

    Rig() {
        options.downloadDir = dir.filePath("drive/dl");
        options.downloadMount = dir.filePath("drive");
        options.moviesDir = dir.filePath("drive/Movies");
        options.mountTable = dir.filePath("mountinfo");
        options.fillBatch = 4096;
        options.fillChunk = 1024;
        options.settleMs = 0;
        options.findDaemon = [](const QString &) { return QCoreApplication::applicationPid(); };
        options.probeSockets = [](qint64, int) { return Probe::Sockets{Probe::Tie::Tied, true, true}; };
        options.lacksSparse = [](const QString &) { return true; };
        QDir().mkpath(options.downloadDir);
        createEngineSettings(options, options.downloadDir);
        plug("one");
        // udisks, as far as the helper can tell.
        script("unmount", "echo \"$1\" >> '" + dir.filePath("unmounted") + "'\n"
                          "printf '1 0 0:1 / / rw - btrfs x rw\\n' > '" + options.mountTable + "'\n");
        options.unmountCommand = {dir.filePath("unmount")};
        options.ejectEngineMs = 300;
        options.ejectOthersMs = 300;
        daemon.listen(options.socketPath);
    }
    void script(const QString &name, const QString &body) {
        write(dir.filePath(name), "#!/bin/sh\n" + body.toUtf8());
        QFile::setPermissions(dir.filePath(name), QFile::ReadOwner | QFile::ExeOwner);
    }
    Prepare::Eject eject(Keeper &keeper) {
        Held::askEject(options);
        keeper.step();
        return store().read().eject;
    }
    void plug(const QString &filesystem, int id = 50) {
        write(options.mountTable, QString("%1 1 251:999 / %2 rw - exfat %3 rw\n")
                                      .arg(id).arg(options.downloadMount, filesystem).toUtf8());
    }
    void unplug() { write(options.mountTable, "1 0 0:1 / / rw - btrfs x rw\n"); }
    Prepare::Store store() const { return Prepare::Store(options.configDir); }
    void queue(QChar letter) {
        store().update([&](Prepare::State &s) { s.add(QString(40, letter)); });
    }
    // Rounds until nothing is queued, or enough of them have gone by.
    void rounds(Keeper &keeper, int most = 40) {
        for (int i = 0; i < most; ++i) {
            keeper.step();
            if (store().read().jobs.isEmpty())
                return;
        }
    }
};

} // namespace

class PrepareTests : public QObject {
    Q_OBJECT

private slots:
    // What was opened while the engine was off goes with no window open: once,
    // and under the same rules.
    void theHelperHandsOverWhatWaits() {
        Rig rig;
        rig.options.lacksSparse = [](const QString &) { return false; };
        auto tie = std::make_shared<Probe::Tie>(Probe::Tie::Exposed);
        rig.options.probeSockets = [tie](qint64, int) { return Probe::Sockets{*tie, true, true}; };
        const QString good(40, 'a'), bad(40, 'b');
        const auto magnet = [](const QString &hash) { return "magnet:?xt=urn:btih:" + hash; };
        QVERIFY(PendingList::update(rig.options.configDir, [&](QList<PendingList::Entry> &list) {
            list << PendingList::Entry{bad, "Bad", {{"filename", magnet(bad)}}, {}}
                 << PendingList::Entry{good, "Good", {{"filename", magnet(good)}}, {}};
        }));
        const auto inner = rig.daemon.server.answer;
        rig.daemon.server.answer = [&](const StandIn::Request &r) {
            if (r.method != "torrent_add")
                return inner(r);
            if (r.params.value("filename").toString() == magnet(bad))
                return StandIn::http(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"}, {"id", r.id},
                                                               {"error", QJsonObject{{"message", "corrupt"}}}})
                                         .toJson());
            rig.daemon.torrents << torrent('a', rig.options.downloadDir, "Good", 10);
            return StandIn::result(r, {{"torrent_added", rig.daemon.torrents.last()}});
        };
        const auto left = [&] { return PendingList::read(rig.options.configDir); };
        Keeper keeper(rig.options);
        QVERIFY(keeper.lock());
        // Not tied to the VPN: nothing leaves.
        keeper.step();
        QCOMPARE(rig.daemon.server.count("torrent_add"), 0);
        // The drive away: nothing either.
        *tie = Probe::Tie::Tied;
        rig.unplug();
        keeper.step();
        QCOMPARE(rig.daemon.server.count("torrent_add"), 0);
        rig.plug("one");
        {
            // Somebody else is sending.
            const auto claim = PendingList::claim(rig.options.configDir);
            QVERIFY(claim);
            keeper.step();
            QCOMPARE(rig.daemon.server.count("torrent_add"), 0);
        }
        for (int i = 0; i < 4; ++i)
            keeper.step();
        QCOMPARE(rig.daemon.server.count("torrent_add"), 2);
        QCOMPARE(left().size(), 1);
        QCOMPARE(left().first().hash, bad);
        QVERIFY(left().first().error.contains("corrupt"));
    }

    void onlyEverAppends() {
        QTemporaryDir dir;
        const QByteArray had(5000, 'x');
        QVERIFY(write(dir.filePath("film.mkv.part"), had));
        Prepare::Append append(dir.path(), "film.mkv", 20000);
        QCOMPARE(append.step(4096, 1024), Prepare::Append::More);
        QCOMPARE(QFileInfo(dir.filePath("film.mkv.part")).size(), 9096);
        // Whatever else writes past the end meanwhile stays.
        QFile engine(dir.filePath("film.mkv.part"));
        QVERIFY(engine.open(QIODevice::ReadWrite));
        QVERIFY(engine.seek(15000) && engine.write("data") == 4);
        engine.close();
        while (append.step(4096, 1024) == Prepare::Append::More) {
        }
        const QByteArray now = contents(dir.filePath("film.mkv.part"));
        QCOMPARE(now.size(), 20000);
        QCOMPARE(now.left(5000), had);
        QCOMPARE(now.mid(5000, 10000), QByteArray(10000, '\0'));
        QCOMPARE(now.mid(15000, 4), QByteArray("data"));
        // Longer than it should be: left as it is.
        Prepare::Append shorter(dir.path(), "film.mkv", 100);
        QCOMPARE(shorter.step(4096, 1024), Prepare::Append::Done);
        QCOMPARE(QFileInfo(dir.filePath("film.mkv.part")).size(), 20000);
    }

    void makesTheFoldersAndTheFile() {
        QTemporaryDir dir;
        Prepare::Append append(dir.path(), "Show/Season 1/one.mkv", 3000);
        QCOMPARE(append.step(1 << 20, 1024), Prepare::Append::Done);
        QCOMPARE(contents(dir.filePath("Show/Season 1/one.mkv.part")), QByteArray(3000, '\0'));
    }

    void refusesWhatIsNotItsToTouch() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("dl") && QDir(dir.path()).mkdir("elsewhere"));
        const QString dl = dir.filePath("dl");
        const auto step = [&](const QString &name) {
            Prepare::Append append(dl, name, 3000);
            return append.step(1 << 20, 1024);
        };
        // There under its final name.
        QVERIFY(write(dl + "/done.mkv", "mine"));
        QCOMPARE(step("done.mkv"), Prepare::Append::Exists);
        QVERIFY(!QFileInfo::exists(dl + "/done.mkv.part"));
        // A link, to a file or as a folder on the way.
        QVERIFY(write(dir.filePath("elsewhere/secret"), "mine"));
        QVERIFY(QFile::link(dir.filePath("elsewhere/secret"), dl + "/linked.mkv.part"));
        QCOMPARE(step("linked.mkv"), Prepare::Append::Unsafe);
        QVERIFY(QFile::link(dir.filePath("elsewhere"), dl + "/folder"));
        QCOMPARE(step("folder/file"), Prepare::Append::Unsafe);
        QCOMPARE(contents(dir.filePath("elsewhere/secret")), QByteArray("mine"));
        QVERIFY(!QFileInfo::exists(dir.filePath("elsewhere/file.part")));
        // A second name for someone's file.
        QCOMPARE(::link(qPrintable(dir.filePath("elsewhere/secret")), qPrintable(dl + "/hard.mkv.part")), 0);
        QCOMPARE(step("hard.mkv"), Prepare::Append::Unsafe);
        QCOMPARE(contents(dir.filePath("elsewhere/secret")), QByteArray("mine"));
        // Out of the folder altogether.
        QCOMPARE(step("../escape"), Prepare::Append::Failed);
        QVERIFY(!QFileInfo::exists(dir.filePath("escape.part")));
    }

    void stopsIfTheFileIsSwapped() {
        QTemporaryDir dir;
        Prepare::Append append(dir.path(), "a", 100000);
        QCOMPARE(append.step(4096, 1024), Prepare::Append::More);
        QVERIFY(QFile::rename(dir.filePath("a.part"), dir.filePath("moved")));
        QVERIFY(write(dir.filePath("a.part"), "another"));
        QCOMPARE(append.step(4096, 1024), Prepare::Append::Unsafe);
        QCOMPARE(contents(dir.filePath("a.part")), QByteArray("another"));
    }

    void queuesAcrossProcessesAndWaitsForTheWriter() {
        QTemporaryDir dir;
        const Prepare::Store store(dir.path());
        QVERIFY(store.update([](Prepare::State &s) {
            s.add("aa");
            s.add("bb").error = "space";
            s.drives["/d"] = {"uuid", {"aa", "cc"}};
        }));
        Prepare::State state = Prepare::Store(dir.path()).read();
        QCOMPARE(state.jobs.size(), 2);
        QCOMPARE(state.jobs[1].error, QString("space"));
        QCOMPARE(state.drives.value("/d").resume, (QStringList{"aa", "cc"}));
        QVERIFY(store.update([](Prepare::State &s) { s.add("bb"); }));
        QCOMPARE(store.read().jobs[1].error, QString()); // asked for again

        auto writing = std::make_unique<Prepare::Store::Writing>(store);
        std::atomic<bool> cancelled = false;
        std::unique_ptr<QThread> other(QThread::create([&] {
            store.cancel({"aa"});
            cancelled = true;
        }));
        other->start();
        QTest::qWait(150);
        QVERIFY(!cancelled); // the job is gone, but a batch is still being written
        QVERIFY(!store.read().find("aa"));
        writing.reset();
        QVERIFY(other->wait(5000));
        QVERIFY(cancelled);
        QCOMPARE(store.read().drives.value("/d").resume, QStringList{"cc"});
    }

    void readsTheMountTable() {
        QTemporaryDir dir;
        const QString table = dir.filePath("m");
        QVERIFY(write(table, "1 0 0:1 / / rw shared:1 - btrfs /dev/x rw\n"
                             "40 1 0:40 / /media/A\\040B rw - exfat server:share rw\n"
                             "41 1 0:41 / /media/ro rw - exfat y rw,ro\n"
                             "42 1 250:250 / /media/gone rw - exfat /dev/echo-torrent-gone rw\n"));
        const Drive::Mount there = Drive::at("/media/A B", table);
        QVERIFY(there.present && there.usable);
        QCOMPARE(there.uuid, QString("exfat:server:share"));
        QCOMPARE(there.id, 40);
        QVERIFY(Drive::at("/media/ro", table).present && !Drive::at("/media/ro", table).usable);
        // Its device has been pulled out from under it.
        QVERIFY(!Drive::at("/media/gone", table).usable);
        QVERIFY(!Drive::at("/media/none", table).present);
        QVERIFY(Drive::at("", table).usable);
        QCOMPARE(Drive::mountOf("/media/A B/dl/x", table), QString("/media/A B"));
        QCOMPARE(Drive::mountOf("/home/u", table), QString("/"));
        QVERIFY(Drive::typeLacksSparse("exfat") && Drive::typeLacksSparse("vfat"));
        QVERIFY(!Drive::typeLacksSparse("btrfs") && !Drive::typeLacksSparse("ext4")
                && !Drive::typeLacksSparse("ntfs3"));
    }

    void theHelperFillsThenStarts() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "big.bin", 10000),
                               torrent('b', rig.options.downloadDir, "small.bin", 900),
                               torrent('c', rig.options.downloadDir, "next.bin", 6000)};
        rig.queue('a');
        rig.queue('b');
        rig.queue('c');
        Keeper keeper(rig.options);
        QVERIFY(keeper.lock());
        keeper.step(); // one batch of the first
        QVERIFY(rig.daemon.did.isEmpty());
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/big.bin.part").size(), 4096);
        QVERIFY(!QFileInfo::exists(rig.options.downloadDir + "/next.bin.part"));
        const auto progress = Prepare::readProgress(rig.options.progressFile);
        QCOMPARE(progress.value(QString(40, 'a')).done, 4096);
        QCOMPARE(progress.value(QString(40, 'a')).total, 10000);
        QCOMPARE(progress.value(QString(40, 'a')).ahead, 0);
        QCOMPARE(progress.value(QString(40, 'c')).ahead, 2);
        rig.rounds(keeper);
        QCOMPARE(rig.daemon.did, (QStringList{"start a", "start b", "start c"}));
        QCOMPARE(contents(rig.options.downloadDir + "/big.bin.part"), QByteArray(10000, '\0'));
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/next.bin.part").size(), 6000);
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/small.bin.part").size(), 900);
    }

    // The daemon can skip through several new files before it answers again, so
    // none is too small, and one round writes as many as a batch holds.
    void smallFilesAreFilledABatchAtATime() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        QList<std::tuple<QString, qint64, bool>> many;
        for (int i = 0; i < 6; ++i)
            many << std::make_tuple(QString("m/%1").arg(i), qint64(300), true);
        rig.daemon.torrents = {torrentOf('a', dl, many)};
        rig.queue('a');
        QVERIFY(QDir().mkpath(dl + "/m"));
        QVERIFY(write(dl + "/m/1.part", "kept"));
        Keeper keeper(rig.options);
        QVERIFY(keeper.lock());
        QCOMPARE(keeper.step(), 0); // one batch holds them all
        for (int i = 0; i < 6; ++i)
            QCOMPARE(QFileInfo(dl + QString("/m/%1.part").arg(i)).size(), 300);
        QCOMPARE(contents(dl + "/m/1.part"), "kept" + QByteArray(296, '\0'));
        QCOMPARE(rig.store().read().made.size(), 6);
        rig.rounds(keeper);
        QCOMPARE(rig.daemon.did, QStringList{"start a"});
    }

    void aSkippedFileIsFilledOnlyIfAWantedOneShareItsLastPiece() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        // Pieces of 1000. "tail" ends inside the piece "wanted" starts in;
        // "clear" ends on a piece's edge, and "after" is only written at its start.
        rig.daemon.torrents = {torrentOf('a', dl, {{"clear", 3000, false},
                                                   {"tail", 2500, false},
                                                   {"wanted", 2000, true},
                                                   {"after", 4000, false}})};
        rig.queue('a');
        Keeper keeper(rig.options);
        QVERIFY(keeper.lock());
        rig.rounds(keeper);
        QCOMPARE(rig.daemon.did, QStringList{"start a"});
        QCOMPARE(QFileInfo(dl + "/tail.part").size(), 2500);
        QCOMPARE(QFileInfo(dl + "/wanted.part").size(), 2000);
        QVERIFY(!QFileInfo::exists(dl + "/clear.part"));
        QVERIFY(!QFileInfo::exists(dl + "/after.part"));
    }

    // The installed helper never leaves, so it must cost next to nothing.
    void anIdleHelperSleeps() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "there.bin", 500, 0)};
        Keeper keeper(rig.options);
        keeper.step();
        QCOMPARE(keeper.rest(1000), 15000); // nothing running to lose
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "there.bin", 500, 4)};
        keeper.step();
        QCOMPARE(keeper.rest(1000), 3000); // something to note if the drive goes
        rig.daemon.torrents = {torrent('b', rig.options.downloadDir, "big.bin", 100000)};
        rig.queue('b');
        keeper.step();
        QCOMPARE(keeper.rest(0), 0); // filling: no rest
        QCOMPARE(keeper.rest(1000), 1000);

        Rig still;
        still.options.findDaemon = [](const QString &) { return qint64(0); };
        Keeper idle(still.options);
        idle.step();
        QVERIFY(!idle.needed());
        QVERIFY(idle.rest(1000) >= 2000);
    }

    void onlyOneHelper() {
        Rig rig;
        Keeper one(rig.options), two(rig.options);
        QVERIFY(one.lock());
        QVERIFY(!two.lock());
    }

    void theHelperLeavesAlone() {
        Rig rig;
        QVERIFY(write(rig.options.downloadDir + "/theirs.bin.part", "their own"));
        QFile theirs(rig.options.downloadDir + "/theirs.bin.part");
        QVERIFY(theirs.open(QIODevice::ReadWrite));
        QVERIFY(theirs.setFileTime(QDateTime::currentDateTime().addDays(-1), QFileDevice::FileModificationTime));
        theirs.close();
        QJsonObject old = torrent('a', rig.options.downloadDir, "theirs.bin", 10000);
        old.insert("added_date", QDateTime::currentSecsSinceEpoch());
        QJsonObject skipped = torrent('b', rig.options.downloadDir, "unwanted.bin", 10000);
        skipped.insert("file_stats", QJsonArray{QJsonObject{{"wanted", false}}});
        rig.daemon.torrents = {old, skipped};
        rig.queue('a');
        rig.queue('b');
        Keeper keeper(rig.options);
        rig.rounds(keeper);
        QCOMPARE(contents(rig.options.downloadDir + "/theirs.bin.part"), QByteArray("their own"));
        QVERIFY(!QFileInfo::exists(rig.options.downloadDir + "/unwanted.bin.part"));
    }

    void aMagnetLeavesTheStagingFolderBeforeItIsFilled() {
        Rig rig;
        QDir().mkpath(rig.options.stagingDir());
        QJsonObject magnet = torrent('a', rig.options.stagingDir(), "film.bin", 5000, 4);
        magnet.insert("metadata_percent_complete", 0.0);
        rig.daemon.torrents = {magnet};
        rig.queue('a');
        Keeper keeper(rig.options);
        QCOMPARE(keeper.step(), 250);
        QVERIFY(rig.daemon.did.isEmpty()); // left to fetch its metadata
        rig.daemon.torrents[0].insert("metadata_percent_complete", 1.0);
        rig.rounds(keeper);
        QCOMPARE(rig.daemon.did, (QStringList{"stop a", "set_location a", "verify a", "start a"}));
        QCOMPARE(rig.daemon.torrents[0].value("download_dir").toString(), rig.options.downloadDir);
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/film.bin.part").size(), 5000);
        QVERIFY(QDir(rig.options.stagingDir()).isEmpty());
    }

    void aPausedOrRemovedTorrentIsNotWrittenTo() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "big.bin", 100000)};
        rig.queue('a');
        Keeper keeper(rig.options);
        keeper.step();
        keeper.step();
        const qint64 size = QFileInfo(rig.options.downloadDir + "/big.bin.part").size();
        QVERIFY(size > 0 && size < 100000);
        rig.store().cancel({QString(40, 'a')});
        keeper.step();
        keeper.step();
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/big.bin.part").size(), size);
        QVERIFY(rig.daemon.did.isEmpty());
    }

    void aFullDriveStopsItThereAndKeepsIt() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "big.bin", qint64(1) << 55)};
        rig.queue('a');
        Keeper keeper(rig.options);
        rig.rounds(keeper, 4);
        QCOMPARE(rig.store().read().jobs.value(0).error, QString("space"));
        QVERIFY(rig.daemon.did.isEmpty());
    }

    void stopsWhatRanOnAGoneDriveAndBringsItBack() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        QJsonObject film = torrent('f', dl, "film.mkv", 500, 6);
        film.insert("left_until_done", 0);
        QJsonObject iso = torrent('i', dl, "linux.iso", 500, 6);
        iso.insert("left_until_done", 0);
        rig.daemon.torrents = {torrent('a', dl, "running.bin", 500, 4), torrent('p', dl, "paused.bin", 500, 0),
                               film, iso};
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(rig.daemon.did.isEmpty());

        rig.unplug();
        keeper.step();
        QCOMPARE(rig.daemon.did, (QStringList{"stop a", "stop f", "stop i"}));
        QStringList resume = rig.store().read().drives.value(rig.options.downloadMount).resume;
        resume.sort();
        QCOMPARE(resume, (QStringList{QString(40, 'a'), QString(40, 'i')}));

        // Another drive in its place is not the one that left.
        rig.plug("two", 51);
        keeper.step();
        QCOMPARE(rig.daemon.did.size(), 3);
        rig.unplug();
        keeper.step();

        rig.daemon.did.clear();
        rig.plug("one", 52);
        rig.rounds(keeper);
        rig.daemon.did.sort();
        QCOMPARE(rig.daemon.did, (QStringList{"start a", "start i", "verify a", "verify i"}));
        QVERIFY(rig.store().read().drives.isEmpty());
    }

    // An engine started while the drive is away: what was running there is
    // paused before the daemon sees it, and the helper brings back just that.
    void anEngineStartedWithoutTheDriveHoldsItsTorrents() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        const QString engine = rig.options.engineDir;
        QDir().mkpath(engine + "/torrents");
        QDir().mkpath(engine + "/resume");
        const auto bencoded = [](const QString &text) {
            return QByteArray::number(text.toUtf8().size()) + ':' + text.toUtf8();
        };
        const auto resume = [&](QChar letter) { return engine + "/resume/" + QString(40, letter) + ".resume"; };
        const auto add = [&](QChar letter, const QString &folder, const QByteArray &paused) {
            QVERIFY(write(engine + "/torrents/" + QString(40, letter) + ".torrent", "de"));
            QVERIFY(write(resume(letter), "d11:destination" + bencoded(folder) + paused + "4:name1:xe"));
        };
        add('a', dl, "6:pausedi0e");
        add('b', dl, "6:pausedi1e");            // paused by you
        add('c', rig.dir.filePath("home"), "6:pausedi0e"); // not on the drive
        add('d', dl, "");
        QVERIFY(write(engine + "/torrents/" + QString(40, 'e') + ".magnet", "magnet:")); // no resume file yet

        rig.plug("one");
        QVERIFY(Held::hold(rig.options)); // there: nothing is touched
        QVERIFY(!QFileInfo::exists(Held::listFile(engine)));
        QVERIFY(!QFileInfo::exists(resume('e')));
        QVERIFY(contents(resume('a')).contains("6:pausedi0e"));

        rig.unplug();
        QVERIFY(Held::hold(rig.options));
        for (const char letter : {'a', 'b', 'd', 'e'})
            QVERIFY2(contents(resume(letter)).contains("6:pausedi1e"), std::string(1, letter).c_str());
        QVERIFY(contents(resume('c')).contains("6:pausedi0e"));
        QVERIFY(contents(resume('a')).endsWith("4:name1:xe")); // the rest is as it was
        const auto listed = [&] {
            QStringList hashes;
            const QJsonObject all = QJsonDocument::fromJson(contents(Held::listFile(engine))).object();
            for (const QJsonValue &hash : all.value(rig.options.downloadMount).toArray())
                hashes << hash.toString().left(1);
            hashes.sort();
            return hashes;
        };
        QCOMPARE(listed(), (QStringList{"a", "d", "e"}));
        QVERIFY(Held::hold(rig.options)); // started again: the list stays
        QCOMPARE(listed(), (QStringList{"a", "d", "e"}));

        rig.daemon.torrents = {torrent('a', dl, "a.bin", 500), torrent('b', dl, "b.bin", 500),
                               torrent('d', dl, "d.bin", 500), torrent('e', dl, "e.bin", 500)};
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(rig.daemon.did.isEmpty()); // nothing checked or started without the drive
        QVERIFY(!QFileInfo::exists(Held::listFile(engine)));
        QCOMPARE(rig.store().read().drives.value(rig.options.downloadMount).resume.size(), 3);

        rig.plug("one", 52);
        rig.rounds(keeper);
        rig.daemon.did.sort();
        QCOMPARE(rig.daemon.did,
                 (QStringList{"start a", "start d", "start e", "verify a", "verify d", "verify e"}));
    }

    // The list is in the engine's folder, where anything can be planted.
    void aPipeForTheHeldListIsNotWaitedOn() {
        Rig rig;
        const QString list = Held::listFile(rig.options.engineDir);
        QCOMPARE(::mkfifo(QFile::encodeName(list).constData(), 0600), 0);
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500)};
        Keeper keeper(rig.options);
        keeper.step(); // returns at all
        QVERIFY(QFile::remove(list));
        QVERIFY(write(rig.dir.filePath("elsewhere"), "{}"));
        QVERIFY(QFile::link(rig.dir.filePath("elsewhere"), list));
        keeper.step();
        QCOMPARE(contents(rig.dir.filePath("elsewhere")), QByteArray("{}"));
    }

    // In the engine's unit a drive that is away looks like a mount of its empty
    // folder onto itself.
    void aFolderBoundOntoItselfIsNoDrive() {
        QTemporaryDir dir;
        const QString table = dir.filePath("mountinfo");
        const QByteArray media = "30 1 0:40 /stand/media /media rw - tmpfs x rw\n";
        QVERIFY(write(table, media + "31 30 0:40 /stand/media/A\\040B /media/A\\040B rw - tmpfs x rw\n"));
        QVERIFY(!Drive::at("/media/A B", table).present);
        // A drive there, and the same bound onto itself over it.
        QVERIFY(write(table, media + "32 30 8:1 / /media/A\\040B rw - exfat /dev/sda1 rw\n"));
        QVERIFY(Drive::at("/media/A B", table).present);
        QVERIFY(write(table, media + "32 30 8:1 / /media/A\\040B rw - exfat y rw\n"
                                     "33 32 8:1 / /media/A\\040B rw - exfat y rw\n"));
        QVERIFY(Drive::at("/media/A B", table).usable);
    }

    // Another filesystem in the drive's place is not the drive.
    void anotherDriveInItsPlaceIsNotTheDrive() {
        Rig rig;
        const QString engine = rig.options.engineDir;
        QDir().mkpath(engine + "/torrents");
        QDir().mkpath(engine + "/resume");
        const QByteArray folder = rig.options.downloadDir.toUtf8();
        QVERIFY(write(engine + "/torrents/" + QString(40, 'a') + ".torrent", "de"));
        QVERIFY(write(engine + "/resume/" + QString(40, 'a') + ".resume",
                      "d11:destination" + QByteArray::number(folder.size()) + ':' + folder + "6:pausedi0ee"));
        rig.store().update([&](Prepare::State &s) { s.known.insert(rig.options.downloadMount, "exfat:one"); });
        rig.plug("two", 51);
        QVERIFY(Held::hold(rig.options));
        QVERIFY(QFileInfo::exists(Held::listFile(engine)));
    }

    // Eject: what runs or waits there is stopped, the drive is unmounted, and
    // exactly that comes back, however the next mount is numbered.
    void ejectsTheDriveAndBringsBackWhatRan() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        QJsonObject film = torrent('f', dl, "film.mkv", 500, 6);
        film.insert("left_until_done", 0);
        rig.daemon.torrents = {torrent('a', dl, "running.bin", 500, 4), torrent('p', dl, "paused.bin", 500, 0),
                               torrent('q', dl, "queued.bin", 10000), film};
        Keeper keeper(rig.options);
        rig.queue('q');
        keeper.step(); // filling
        const Prepare::Eject answer = rig.eject(keeper);
        QCOMPARE(answer.phase, QString("done"));
        QCOMPARE(answer.drive, QString("drive"));
        QCOMPARE(contents(rig.dir.filePath("unmounted")), QByteArray("one\n"));
        QVERIFY(!rig.store().read().ejecting());
        QVERIFY(rig.store().read().jobs.isEmpty());
        QStringList resume = rig.store().read().drives.value(rig.options.downloadMount).resume;
        resume.sort();
        QCOMPARE(resume, (QStringList{QString(40, 'a'), QString(40, 'f'), QString(40, 'q')}));

        rig.daemon.did.clear();
        keeper.step();
        QVERIFY(rig.daemon.did.isEmpty());
        rig.plug("one", 50); // the kernel reuses the number
        rig.rounds(keeper);
        rig.daemon.did.sort();
        QCOMPARE(rig.daemon.did,
                 (QStringList{"start a", "start f", "start q", "verify a", "verify f", "verify q"}));
    }

    // Ejected, then mounted again while the engine was stopped: nothing holds on.
    void anEjectDoesNotOutliveARemountWithTheEngineStopped() {
        Rig rig;
        qint64 pid = QCoreApplication::applicationPid();
        rig.options.findDaemon = [&](const QString &) { return pid; };
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        Keeper keeper(rig.options);
        keeper.step();
        QCOMPARE(rig.eject(keeper).phase, QString("done"));
        pid = 0;
        keeper.step();
        rig.plug("one", 50);
        pid = QCoreApplication::applicationPid();
        rig.daemon.did.clear();
        rig.rounds(keeper);
        QVERIFY2(rig.daemon.did.contains("start a"), qPrintable(rig.daemon.did.join(", ")));
    }

    // A resume during an eject is refused in words, not taken and undone.
    void refusesToResumeWhileEjecting() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0)};
        Fake unused;
        Q_UNUSED(unused);
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy actions(&session.engine, &Engine::actionFinished);
        session.start();
        QTRY_COMPARE(session.torrents.count(), 1);
        Held::askEject(rig.options);
        session.torrents.resume(QString(40, 'a'));
        QTRY_COMPARE(actions.size(), 1);
        QVERIFY(!actions.last().at(1).toBool());
        QCOMPARE(actions.last().at(2).toString(), QString("Echo is ejecting drive"));
        QVERIFY(rig.daemon.did.isEmpty());
        QVERIFY(rig.store().read().jobs.isEmpty());
    }

    // Mounted again before the answer is given: "safe to unplug" would be a
    // memory, so it isn't said, by the window or by `echo-torrent eject`.
    void neverCallsAMountedDriveSafe() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0)};
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy actions(&session.engine, &Engine::actionFinished);
        session.start();
        QTRY_COMPARE(session.torrents.count(), 1);
        // With no engine to ask, a round runs no event loop of its own, in
        // which the window could give its answer before the drive is back.
        RpcOptions alone = rig.options;
        alone.findDaemon = [](const QString &) { return qint64(0); };
        Keeper keeper(alone);
        keeper.step();
        session.engine.eject();
        keeper.step();
        QCOMPARE(rig.store().read().eject.phase, QString("done"));
        rig.plug("one", 52);
        QTRY_COMPARE(actions.size(), 1);
        QVERIFY(!actions.last().at(1).toBool());
        QCOMPARE(actions.last().at(2).toString(), QString("drive is mounted again, so don't unplug it"));
    }

    // With the films on a second drive, only the one the button names goes.
    void ejectsOnlyTheDriveItNames() {
        Rig rig;
        rig.options.moviesMount = rig.dir.filePath("films");
        rig.options.moviesDir = rig.options.moviesMount + "/Movies";
        QDir().mkpath(rig.options.moviesDir);
        write(rig.options.mountTable,
              QString("50 1 251:999 / %1 rw - exfat one rw\n51 1 251:998 / %2 rw - exfat two rw\n")
                  .arg(rig.options.downloadMount, rig.options.moviesMount).toUtf8());
        Keeper keeper(rig.options);
        keeper.step();
        const Prepare::Eject answer = rig.eject(keeper);
        QCOMPARE(answer.phase, QString("done"));
        QCOMPARE(answer.drive, QString("drive"));
        QCOMPARE(contents(rig.dir.filePath("unmounted")), QByteArray("one\n"));
    }

    // Another partition of the same disk is still mounted: it is named, left
    // alone, and the disk isn't called safe to unplug.
    void namesAnotherPartitionOfTheSameDisk_data() {
        QTest::addColumn<QString>("other");
        QTest::addColumn<QString>("phase");
        QTest::newRow("the same disk") << "sda/sda2" << "others";
        QTest::newRow("under encryption, on the same disk") << "dm-0" << "others";
        QTest::newRow("another disk") << "sdb/sdb1" << "done";
    }
    void namesAnotherPartitionOfTheSameDisk() {
        QFETCH(QString, other);
        QFETCH(QString, phase);
        Rig rig;
        const QString devices = rig.dir.filePath("devices");
        for (const char *folder : {"sda/sda1", "sda/sda2", "sda/sda3", "sdb/sdb1", "dm-0/slaves"})
            QVERIFY(QDir().mkpath(devices + "/" + folder));
        for (const char *part : {"sda/sda1", "sda/sda2", "sda/sda3", "sdb/sdb1"})
            QVERIFY(write(devices + "/" + part + "/partition", "1"));
        QVERIFY(QFile::link(devices + "/sda/sda3", devices + "/dm-0/slaves/sda3"));
        rig.options.sysDevices = rig.dir.filePath("block");
        QVERIFY(QDir().mkpath(rig.options.sysDevices));
        QVERIFY(QFile::link(devices + "/sda/sda1", rig.options.sysDevices + "/251:999"));
        QVERIFY(QFile::link(devices + "/" + other, rig.options.sysDevices + "/251:998"));
        const QString rest = "51 1 251:998 / /run/media/me/My\\040Photos rw - ext4 two rw\n";
        write(rig.options.mountTable,
              (QString("50 1 251:999 / %1 rw - exfat one rw\n").arg(rig.options.downloadMount) + rest).toUtf8());
        // udisks takes away only what it was asked for.
        write(rig.dir.filePath("left"), ("1 0 0:1 / / rw - btrfs x rw\n" + rest).toUtf8());
        QFile::remove(rig.dir.filePath("unmount"));
        rig.script("unmount", "echo \"$1\" >> '" + rig.dir.filePath("unmounted") + "'\ncp '"
                                  + rig.dir.filePath("left") + "' '" + rig.options.mountTable + "'\n");
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        Keeper keeper(rig.options);
        keeper.step();
        const Prepare::Eject answer = rig.eject(keeper);
        QCOMPARE(answer.phase, phase);
        QCOMPARE(answer.detail, phase == "others" ? QString("My Photos") : QString());
        QCOMPARE(contents(rig.dir.filePath("unmounted")), QByteArray("one\n"));
        // Gone either way, so what ran waits for it.
        QCOMPARE(rig.store().read().drives.value(rig.options.downloadMount).resume, QStringList{QString(40, 'a')});
    }

    // Another program is named, the drive stays, and what ran goes on.
    void namesAnotherProgramAndLeavesTheDrive() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        QProcess other;
        other.setWorkingDirectory(rig.options.downloadDir);
        other.start("sleep", {"30"});
        QVERIFY(other.waitForStarted());
        Keeper keeper(rig.options);
        keeper.step();
        const Prepare::Eject answer = rig.eject(keeper);
        QCOMPARE(answer.phase, QString("busy"));
        QCOMPARE(answer.detail, QString("sleep"));
        QVERIFY(!QFileInfo::exists(rig.dir.filePath("unmounted")));
        rig.rounds(keeper);
        QVERIFY2(rig.daemon.did.contains("start a"), qPrintable(rig.daemon.did.join(", ")));
        other.kill();
        other.waitForFinished();
    }

    // An engine that keeps a stopped torrent's file open is restarted, and the
    // drive is only unmounted once nothing is open.
    void restartsAnEngineThatKeepsAFileOpen() {
        Rig rig;
        const QString part = rig.options.downloadDir + "/a.bin.part";
        QVERIFY(write(part, "x"));
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        QProcess engine;
        engine.start("sh", {"-c", "exec 3>>\"$0\"; exec sleep 30", part});
        QVERIFY(engine.waitForStarted());
        const QString pidFile = rig.dir.filePath("pid");
        QVERIFY(write(pidFile, QByteArray::number(engine.processId())));
        rig.options.findDaemon = [pidFile](const QString &) { return contents(pidFile).trimmed().toLongLong(); };
        // The new one has nothing open (it is this test, which answers as before).
        rig.script("restart", "kill " + QString::number(engine.processId()) + "\n"
                              "echo " + QString::number(QCoreApplication::applicationPid()) + " > '" + pidFile + "'\n");
        rig.options.restartCommand = {rig.dir.filePath("restart")};
        QTest::qWait(200);
        Keeper keeper(rig.options);
        keeper.step();
        QCOMPARE(rig.eject(keeper).phase, QString("done"));
        QTRY_COMPARE(engine.state(), QProcess::NotRunning);
        QVERIFY(QFileInfo::exists(rig.dir.filePath("unmounted")));
    }

    // A web seed's late answers are written even once its torrent is stopped,
    // so the engine is restarted though it holds nothing when looked at.
    void restartsTheEngineWhenAWebSeedMayStillAnswer() {
        Rig rig;
        QJsonObject seeded = torrent('a', rig.options.downloadDir, "a.bin", 500, 4);
        seeded.insert("webseeds", QJsonArray{"http://example.invalid/a.bin"});
        rig.daemon.torrents = {seeded};
        rig.script("restart", "test -e '" + rig.dir.filePath("unmounted") + "' || touch '"
                                  + rig.dir.filePath("restarted") + "'\n");
        rig.options.restartCommand = {rig.dir.filePath("restart")};
        Keeper keeper(rig.options);
        keeper.step();
        QCOMPARE(rig.eject(keeper).phase, QString("done"));
        QVERIFY(QFileInfo::exists(rig.dir.filePath("restarted")));
    }

    // A finished film isn't resumed, and mustn't go on saying its data is gone.
    void checksAFinishedFilmThatLostItsFilesAgain() {
        Rig rig;
        QVERIFY(write(rig.options.downloadDir + "/film.mkv", QByteArray(500, 'f')));
        QJsonObject film = torrent('f', rig.options.downloadDir, "film.mkv", 500, 0);
        film.insert("left_until_done", 0);
        film.insert("error", 3);
        QJsonObject gone = torrent('g', rig.options.downloadDir, "gone.mkv", 500, 0);
        gone.insert("error", 3);
        rig.daemon.torrents = {film, gone};
        rig.unplug();
        Keeper keeper(rig.options);
        keeper.step();
        rig.plug("one", 52);
        keeper.step();
        keeper.step();
        QCOMPARE(rig.daemon.did, QStringList{"verify f"});
    }

    void addsForTheHelperToStart() {
        Rig rig;
        Fake unused; // the singletons' rules are the session's
        Q_UNUSED(unused);
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy actions(&session.engine, &Engine::actionFinished);
        session.start();
        QTRY_VERIFY(session.isReady());
        session.engine.addMagnet("magnet:?xt=urn:btih:" + QString(40, 'e'));
        QTRY_COMPARE(actions.size(), 1);
        QCOMPARE(rig.daemon.did, QStringList{"add " + rig.options.stagingDir()});
        QVERIFY(rig.store().read().find(QString(40, 'e')));

        rig.daemon.did.clear();
        const QString file = rig.dir.filePath("t.torrent");
        QVERIFY(write(file, "d4:infod6:lengthi1e4:name1:aee"));
        session.engine.addFile(QUrl::fromLocalFile(file));
        QTRY_COMPARE(actions.size(), 2);
        QCOMPARE(rig.daemon.did, QStringList{"add paused " + rig.options.downloadDir});
        QCOMPARE(rig.store().read().jobs.size(), 2);
    }

    void theWindowLeavesFillingToTheHelper() {
        Rig rig;
        const QString dl = rig.options.downloadDir;
        rig.daemon.torrents = {torrent('a', dl, "queued.bin", 10000), torrent('b', dl, "paused.bin", 10000)};
        rig.queue('a');
        Prepare::writeProgress(rig.options.progressFile, {{QString(40, 'a'), {2000, 10000, 500, 16, 0}}});
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy actions(&session.engine, &Engine::actionFinished);
        session.start();
        QTRY_COMPARE(session.torrents.count(), 2);
        const QString a(40, 'a'), b(40, 'b');
        QTRY_COMPARE(session.torrents.get(a).value("state").toString(), QString("preparing"));
        QCOMPARE(session.torrents.get(a).value("preparedBytes").toLongLong(), 2000);
        QCOMPARE(session.torrents.get(a).value("prepareTotal").toLongLong(), 10000);
        QCOMPARE(session.torrents.get(a).value("prepareEta").toLongLong(), 16);
        QCOMPARE(session.torrents.get(a).value("prepareAhead").toInt(), 0);

        session.engine.resumeAll();
        QTRY_COMPARE(actions.size(), 1);
        QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", "))); // not behind its back
        QVERIFY(rig.store().read().find(b));

        session.torrents.resume(a);
        QTRY_COMPARE(actions.size(), 2);
        QVERIFY(rig.daemon.did.isEmpty());

        session.torrents.verify(a);
        QTRY_COMPARE(actions.size(), 3);
        QVERIFY(!actions.last().at(1).toBool());

        session.torrents.pause(a);
        QTRY_COMPARE(actions.size(), 4);
        QVERIFY(!rig.store().read().find(a));
        QCOMPARE(rig.daemon.did, QStringList{"stop a"});

        rig.store().update([&](Prepare::State &s) { s.add(b).error = "space"; });
        QTRY_COMPARE(session.torrents.get(b).value("state").toString(), QString("error"));
        QVERIFY(session.torrents.get(b).value("errorText").toString().contains("room"));

        session.torrents.remove(b, false);
        QTRY_COMPARE(actions.size(), 5);
        QVERIFY(!rig.store().read().find(b));
    }

    void saysWhenTheDriveIsBack() {
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "running.bin", 500, 4)};
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy back(&session.engine, &Engine::driveReturned);
        session.start();
        QTRY_COMPARE(session.torrents.count(), 1);
        QTRY_VERIFY(session.engine.driveMounted());
        rig.unplug();
        QTRY_VERIFY(!session.engine.driveMounted());
        QTRY_VERIFY(rig.daemon.did.contains("stop a"));
        QCOMPARE(rig.store().read().drives.value(rig.options.downloadMount).resume, QStringList{QString(40, 'a')});
        rig.plug("one", 60);
        QTRY_COMPARE(back.size(), 1);
    }

    void saysWhenTheEngineCanReachNobody() {
        Rig rig;
        auto served = std::make_shared<std::atomic<bool>>(true);
        rig.options.probeSockets = [served](qint64, int) {
            return Probe::Sockets{served->load() ? Probe::Tie::Tied : Probe::Tie::Unknown, true, served->load()};
        };
        Session session(std::make_unique<RpcBackend>(rig.options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QTRY_VERIFY(!session.engine.vpnBlocked());
        served->store(false);
        QTRY_VERIFY(session.engine.vpnBlocked());
        served->store(true);
        QTRY_VERIFY(!session.engine.vpnBlocked());
        // The tunnel made anew: a socket may look right and reach nothing.
        QVERIFY(write(rig.dir.filePath("vpn-ifindex"), "4242"));
        QTRY_VERIFY(session.engine.vpnBlocked());
        QVERIFY(session.vpn.statusText().contains("restarted"));
    }

    void theUnitsCheckPreparesItsFolder() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(createEngineSettings(options, dir.path()));
        QVERIFY(QDir(dir.path()).mkdir("run"));
        QVERIFY(prepareRuntime(options, dir.filePath("run")));
        QCOMPARE(engineSocket(options), dir.filePath("run/rpc.sock"));
        QVERIFY(engineSettingsTied(options));
        QVERIFY(!vpnRecreated(options));
        QVERIFY(write(dir.filePath("run/vpn-ifindex"), "4242"));
        QVERIFY(vpnRecreated(options));
    }

    void theEngineIsHeldToTheTunnel() {
        const QByteArray unit = contents(repo + "/share/system/echo-torrent-engine.service.in");
        QVERIFY(unit.contains("\nRestrictNetworkInterfaces=surfshark0\n"));
        QVERIFY(unit.contains("\nExecStart=@BINARY@ confine @ENGINE@ "));
        QVERIFY(unit.contains("\nTimeoutStopSec=60\n"));
        QVERIFY(unit.contains("\nRuntimeDirectory=echo-torrent-engine\n"));
        // Without it the daemon is killed the first time it asks for free space.
        QVERIFY(unit.contains("\nSystemCallFilter=quotactl\n"));
        for (const char *line : {"ProtectHome=tmpfs", "ProtectSystem=strict", "TemporaryFileSystem=/run:ro",
                                 "PrivatePIDs=yes", "NoNewPrivileges=yes", "CapabilityBoundingSet=",
                                 "PrivateDevices=yes", "PrivateTmp=yes", "# @SANDBOX@"})
            QVERIFY2(unit.contains("\n" + QByteArray(line) + "\n"), line);
        QVERIFY(unit.contains("\nSystemCallErrorNumber=EPERM\n"));
        // Bound to the watcher of its second lock, and to nothing else.
        QVERIFY(unit.contains("\nBindsTo=echo-torrent-engine-lock.service\n"));
        QCOMPARE(unit.count("\nBindsTo="), 1);
        QVERIFY(!unit.contains("\nRequires="));
    }

    void thePolkitRuleIsNarrow() {
        QByteArray rule = contents(repo + "/share/system/49-echo-torrent-engine.rules.in");
        rule.replace("@USER@", "somebody");
        QJSEngine engine;
        engine.evaluate("var rules = []; var polkit = {Result: {YES: 'yes'}, addRule: function(r) { rules.push(r) }};"
                        "function ask(user, id, unit, verb) { var a = {id: id, lookup: function(k) {"
                        " return k === 'unit' ? unit : verb }}; return rules[0](a, {user: user}) || 'no' }");
        QVERIFY(!engine.evaluate(QString::fromUtf8(rule)).isError());
        const auto ask = [&](const QString &user, const QString &unit, const QString &verb,
                             const QString &id = "org.freedesktop.systemd1.manage-units") {
            return engine.globalObject().property("ask").call({user, id, unit, verb}).toString();
        };
        const QString unit = "echo-torrent-engine.service";
        for (const char *verb : {"start", "stop", "restart"})
            QCOMPARE(ask("somebody", unit, verb), QString("yes"));
        QCOMPARE(ask("somebody", unit, "reload"), QString("no"));
        QCOMPARE(ask("another", unit, "start"), QString("no"));
        QCOMPARE(ask("somebody", "sshd.service", "start"), QString("no"));
        QCOMPARE(ask("somebody", unit, "start", "org.freedesktop.systemd1.manage-unit-files"), QString("no"));
    }

    void theDispatcherRestartsOnlyForTheTunnelComingUp() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("systemctl"), "#!/bin/sh\necho \"$@\" >>\"$(dirname \"$0\")/asked\"\n"));
        QVERIFY(QFile::setPermissions(dir.filePath("systemctl"), QFile::ReadOwner | QFile::ExeOwner));
        QVERIFY(write(dir.filePath("nmcli"), "#!/bin/sh\nexit 1\n"));
        QVERIFY(QFile::setPermissions(dir.filePath("nmcli"), QFile::ReadOwner | QFile::ExeOwner));
        const auto run = [&](const QStringList &arguments) {
            QProcess script;
            QProcessEnvironment env;
            env.insert("PATH", dir.path() + ":/usr/bin");
            script.setProcessEnvironment(env);
            script.start(repo + "/share/system/90-echo-torrent-engine", arguments);
            QVERIFY(script.waitForFinished(5000));
            QCOMPARE(script.exitCode(), 0);
        };
        run({"wlan0", "up"});
        run({"surfshark0", "down"});
        run({"surfshark0; reboot", "up"});
        QVERIFY(!QFileInfo::exists(dir.filePath("asked")));
        run({"surfshark0", "up"});
        QCOMPARE(contents(dir.filePath("asked")), QByteArray("--no-block try-restart echo-torrent-engine.service\n"));
    }

    void theDispatcherTakesTheTunnelsResolvers() {
        QTemporaryDir dir;
        const QString conf = dir.filePath("resolv.conf");
        // The script as installed, but for the file it writes.
        QByteArray script = contents(repo + "/share/system/90-echo-torrent-engine");
        QVERIFY(script.contains("\nconf=/etc/echo-torrent/resolv.conf\n"));
        script.replace("\nconf=/etc/echo-torrent/resolv.conf\n", "\nconf=" + conf.toUtf8() + "\n");
        QVERIFY(write(dir.filePath("dispatcher"), script));
        QVERIFY(write(dir.filePath("systemctl"), "#!/bin/sh\nexit 0\n"));
        QVERIFY(write(dir.filePath("nmcli"), "#!/bin/sh\ncat \"$(dirname \"$0\")/dns\"\n"));
        for (const char *name : {"systemctl", "nmcli"})
            QVERIFY(QFile::setPermissions(dir.filePath(name), QFile::ReadOwner | QFile::ExeOwner));
        const QByteArray shipped = contents(repo + "/share/system/resolv.conf");
        QVERIFY(write(conf, shipped));
        const auto up = [&](const QByteArray &dns) {
            write(dir.filePath("dns"), dns);
            QProcess process;
            QProcessEnvironment env;
            env.insert("PATH", dir.path() + ":/usr/bin");
            process.setProcessEnvironment(env);
            process.start("/bin/sh", {dir.filePath("dispatcher"), "surfshark0", "up"});
            QVERIFY(process.waitForFinished(5000));
            QCOMPARE(process.exitCode(), 0);
        };
        // Nothing usable: private, loopback, shared, multicast, malformed, IPv6.
        for (const char *bad : {"", "10.14.0.1", "127.0.0.53 | 192.168.1.1 | 172.20.0.1", "100.64.0.2 | 169.254.1.1",
                                "224.0.0.1 | 255.255.255.255 | 0.0.0.0", "1.2.3 | 1.2.3.4.5 | 256.1.1.1 | 01.2.3.4",
                                "2606\\:4700\\:\\:1111", "8.8.8.8;reboot", "$(reboot) *"}) {
            up(bad);
            QCOMPARE(contents(conf), shipped);
        }
        QVERIFY(!QFileInfo::exists(conf + ".previous"));
        const QByteArray head = "# From surfshark0, by 90-echo-torrent-engine.\n";
        const QByteArray tail = "options edns0 timeout:3 attempts:2\n";
        up("9.9.9.9 | 192.168.1.1 | 149.112.112.112\n");
        const QByteArray learned = head + "nameserver 9.9.9.9\nnameserver 149.112.112.112\n"
                                          "nameserver 162.252.172.57\n" + tail;
        QCOMPARE(contents(conf), learned);
        QCOMPARE(contents(conf + ".previous"), shipped);
        QVERIFY(QFileInfo(conf).permissions() & QFile::ReadOther);
        up("9.9.9.9 | 149.112.112.112\n"); // again: nothing changes
        QCOMPARE(contents(conf), learned);
        QCOMPARE(contents(conf + ".previous"), shipped);
        QCOMPARE(QDir(dir.path()).entryList({"resolv.conf*"}, QDir::Files).size(), 2);

        // Running the installer again keeps them, and they don't make the files
        // Echo installed look old: that is told from what Echo carries.
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", dir.filePath("root"));
        env.insert("HOME", "/home/somebody");
        const auto install = [&] {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(repo + "/bin/install-system", {"--yes", "--binary", ECHO_APP_BINARY});
            QVERIFY(process.waitForFinished(20000));
            QVERIFY2(process.exitCode() == 0, process.readAllStandardError());
        };
        install();
        const QString installed = dir.filePath("root/etc/echo-torrent/resolv.conf");
        QCOMPARE(contents(installed), shipped);
        QVERIFY(write(installed, learned));
        install();
        QCOMPARE(contents(installed), learned);
        QCOMPARE(contents(dir.filePath("root/etc/echo-torrent/system-revision")).trimmed(),
                 Update::systemRevision(repo).toLatin1());
    }

    void installingTakesTheServersOfATunnelThatIsUp() {
        QTemporaryDir dir;
        const QString home = QFileInfo(dir.path()).canonicalFilePath() + "/home";
        QVERIFY(QDir().mkpath(home) && QDir().mkpath(dir.filePath("bin")));
        for (const auto &[name, script] : {std::pair{"nmcli", "#!/bin/sh\necho '9.9.9.9 | 192.168.1.1'\n"},
                                           std::pair{"systemctl", "#!/bin/sh\n[ $1 = is-active ] && exit 3\nexit 0\n"}}) {
            QVERIFY(write(dir.filePath("bin/") + name, script));
            QVERIFY(QFile::setPermissions(dir.filePath("bin/") + name, QFile::ReadOwner | QFile::ExeOwner));
        }
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", dir.filePath("root"));
        env.insert("HOME", home);
        env.insert("ECHO_INSTALL_TRIAL", "1");
        env.insert("PATH", dir.filePath("bin") + ":" + env.value("PATH"));
        QProcess process;
        process.setProcessEnvironment(env);
        process.start(repo + "/bin/install-system", {"--yes", "--binary", "/usr/bin/true"});
        QVERIFY(process.waitForFinished(20000));
        QCOMPARE(process.exitCode(), 0);
        const QByteArray conf = contents(dir.filePath("root/etc/echo-torrent/resolv.conf"));
        QVERIFY2(conf.startsWith("# From surfshark0, by 90-echo-torrent-engine.\nnameserver 9.9.9.9\n"), conf.constData());
        QVERIFY(!conf.contains("192.168"));
        QVERIFY(!QFileInfo::exists(dir.filePath("root/etc/echo-torrent/resolv.conf.previous")));
    }

    // "Finish update" runs the installer as `cmake --install` lays it out beside
    // the app, where only the installer itself is executable.
    void theInstallerWorksAsInstalledBesideTheApp() {
        QTemporaryDir dir;
        const QString home = QFileInfo(dir.path()).canonicalFilePath() + "/home";
        const QString installed = dir.filePath("lib/echo-torrent/system");
        QVERIFY(QDir().mkpath(home) && QDir().mkpath(dir.filePath("bin")));
        QVERIFY(QDir().mkpath(installed + "/bin") && QDir().mkpath(installed + "/share/system"));
        QVERIFY(QFile::copy(repo + "/bin/install-system", installed + "/bin/install-system"));
        for (const QString &name : QDir(repo + "/share/system").entryList(QDir::Files)) {
            const QString copy = installed + "/share/system/" + name;
            QVERIFY(QFile::copy(repo + "/share/system/" + name, copy));
            QVERIFY(QFile::setPermissions(copy, QFile::ReadOwner | QFile::WriteOwner));
        }
        for (const auto &[name, script] : {std::pair{"nmcli", "#!/bin/sh\necho 9.9.9.9\n"},
                                           std::pair{"systemctl", "#!/bin/sh\n[ $1 = is-active ] && exit 3\nexit 0\n"}}) {
            QVERIFY(write(dir.filePath("bin/") + name, script));
            QVERIFY(QFile::setPermissions(dir.filePath("bin/") + name, QFile::ReadOwner | QFile::ExeOwner));
        }
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", dir.filePath("root"));
        env.insert("HOME", home);
        env.insert("ECHO_INSTALL_TRIAL", "1");
        env.insert("PATH", dir.filePath("bin") + ":" + env.value("PATH"));
        QProcess process;
        process.setProcessEnvironment(env);
        const auto run = [&] {
            process.start(installed + "/bin/install-system", {"--yes", "--binary", "/usr/bin/true"});
            QVERIFY(process.waitForFinished(20000));
        };
        run();
        QByteArray said = process.readAllStandardError();
        QVERIFY2(process.exitCode() == 0, said.constData());
        QVERIFY(contents(dir.filePath("root/etc/echo-torrent/resolv.conf")).contains("nameserver 9.9.9.9\n"));
        // Stopped halfway, it still cleans up after itself without stumbling.
        QVERIFY(QFile::remove(installed + "/share/system/resolv.conf"));
        run();
        said = process.readAllStandardError();
        QVERIFY(process.exitCode() != 0);
        QVERIFY2(!said.contains("not found"), said.constData());
    }

    void installsAndUninstallsIntoAFolder() {
        QTemporaryDir dir;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", dir.filePath("root"));
        env.insert("HOME", "/home/somebody");
        const auto run = [&](const QString &script, const QStringList &arguments) {
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(repo + "/bin/" + script, arguments);
            QVERIFY(process.waitForFinished(20000));
            QVERIFY2(process.exitCode() == 0, process.readAllStandardError().constData());
        };
        const QString unit = dir.filePath("root/etc/systemd/system/echo-torrent-engine.service");
        run("install-system", {"--dry-run", "--binary", "/usr/bin/true"});
        QVERIFY(!QFileInfo::exists(dir.filePath("root")));
        run("install-system", {"--yes", "--binary", "/usr/bin/true"});
        const QByteArray first = contents(unit);
        run("install-system", {"--yes", "--binary", "/usr/bin/true"});
        QCOMPARE(contents(unit), first);
        QVERIFY(first.contains("ExecStartPre=/usr/bin/true engine-check\n"));
        // The second lock: loaded before the engine and required by it.
        QVERIFY(first.contains("ExecStartPre=+/usr/lib/echo-torrent/engine-lock load\n"));
        QVERIFY(first.contains("ExecStopPost=-+/usr/lib/echo-torrent/engine-lock drop\n"));
        QVERIFY(first.contains("BindsTo=echo-torrent-engine-lock.service\n"));
        const QString lock = dir.filePath("root/usr/lib/echo-torrent/engine-lock");
        QVERIFY(QFileInfo(lock).isExecutable());
        QVERIFY(QFileInfo::exists(dir.filePath("root/etc/systemd/system/echo-torrent-engine-lock.service")));
        QVERIFY(first.contains("-g /home/somebody/.config/echo-torrent/engine "));
        for (const char *name : {"@HOME@", "@USER@", "@BINARY@", "@RESOLVCONF@"})
            QVERIFY(!first.contains(name));
        QVERIFY(QFileInfo(dir.filePath("root/etc/NetworkManager/dispatcher.d/90-echo-torrent-engine")).isExecutable());
        QVERIFY(QFileInfo::exists(dir.filePath("root/etc/polkit-1/rules.d/49-echo-torrent-engine.rules")));
        QVERIFY(QFileInfo::exists(dir.filePath("root/etc/echo-torrent/resolv.conf")));
        run("uninstall-system", {"--yes"});
        run("uninstall-system", {"--yes"});
        QVERIFY(!QFileInfo::exists(unit));
        QVERIFY(!QFileInfo::exists(lock));
        QVERIFY(!QFileInfo::exists(dir.filePath("root/etc/systemd/system/echo-torrent-engine-lock.service")));
        QVERIFY(!QFileInfo::exists(dir.filePath("root/etc/echo-torrent")));
    }

    void anEngineThatWontStartGetsTheOldFilesBack_data() {
        QTest::addColumn<QString>("fails");
        // try-restart itself fails, or the engine dies just after it.
        QTest::newRow("refused") << "[ $1 = try-restart ] && { echo failed >\"$state\"; exit 1; }";
        QTest::newRow("dies") << "[ $1 = try-restart ] && echo activating >\"$state\"";
        // reset-failed exits 1 for a unit systemd has unloaded.
        QTest::newRow("dies, nothing to reset") << "[ $1 = reset-failed ] && exit 1\n"
            "[ $1 = try-restart ] && echo activating >\"$state\"";
        // Up for a few seconds first.
        QTest::newRow("dies later") << "[ $1 = try-restart ] && echo 8 >\"$state.left\"\n"
            "if [ $1 = show ] && [ -e \"$state.left\" ]; then\n"
            "  n=$(cat \"$state.left\"); echo $((n - 1)) >\"$state.left\"\n"
            "  [ $n -le 1 ] && { rm \"$state.left\"; echo activating >\"$state\"; }\nfi";
        QTest::newRow("stopped, dies") << "[ $1 = start ] && { if grep -qx old \"$UNIT\"; then echo active >\"$state\"; "
                                          "else echo activating >\"$state\"; fi; exit 0; }";
        QTest::newRow("stopped, works") << "[ $1 = start ] && { echo active >\"$state\"; exit 0; }";
        QTest::newRow("works") << "";
        // As systemd does when a running unit newly depends on one that isn't.
        QTest::newRow("reload stops it") << "[ $1 = daemon-reload ] && echo inactive >\"$state\"\n"
                                            "[ $1 = start ] && echo active >\"$state\"";
    }

    void anEngineThatWontStartGetsTheOldFilesBack() {
        QFETCH(QString, fails);
        QTemporaryDir dir;
        const QString home = QFileInfo(dir.path()).canonicalFilePath() + "/home";
        QVERIFY(QDir().mkpath(home) && QDir().mkpath(dir.filePath("bin")));
        // Each start notes what it was started with: the drop-in's command, and what
        // the folder of settings it names holds.
        const QString systemctl = "#!/bin/sh\nstate=\"$(dirname \"$0\")/state\"\necho \"$@\" >>\"$(dirname \"$0\")/asked\"\n"
            "if [ $1 = start ]; then\n"
            "  d=\"$DESTDIR/run/systemd/system/echo-torrent-engine.service.d\"\n"
            "  g=$(sed -n 's/.* -g \\([^ ]*\\) .*/\\1/p' \"$d/50-trial.conf\" 2>/dev/null)\n"
            "  echo \"folder=$g holds=$(ls \"$g\" 2>/dev/null) $(cat \"$g/settings.json\" 2>/dev/null)\" | tr '\\n' ' ' "
            ">>\"$(dirname \"$0\")/apart\"\n  echo >>\"$(dirname \"$0\")/apart\"\nfi\n"
            + fails + "\ncase $1 in\nis-active) [ \"$(cat \"$state\")\" = active ] ;;\nshow) cat \"$state\" ;;\n"
                      "restart) echo active >\"$state\" ;;\nstop) echo inactive >\"$state\" ;;\nesac\n";
        const QString row = QTest::currentDataTag();
        const bool stopped = row.startsWith("stopped");
        QVERIFY(write(dir.filePath("bin/systemctl"), systemctl.toUtf8()));
        QVERIFY(QFile::setPermissions(dir.filePath("bin/systemctl"), QFile::ReadOwner | QFile::ExeOwner));
        QVERIFY(write(dir.filePath("bin/state"), stopped ? "inactive\n" : "active\n"));
        const QString root = dir.filePath("root");
        const QStringList old{"/etc/systemd/system/echo-torrent-engine.service", "/etc/echo-torrent/folders.json",
                              "/etc/echo-torrent/resolv.conf", "/etc/echo-torrent/system-revision"};
        const QString engine = home + "/.config/echo-torrent/engine";
        QVERIFY(QDir().mkpath(engine + "/resume") && QDir().mkpath(engine + "/torrents"));
        const QByteArray settings = R"({"rpc-bind-address":"unix:/run/echo-torrent-engine/rpc.sock","peer-port":1})";
        QVERIFY(write(engine + "/settings.json", settings));
        QVERIFY(write(engine + "/resume/a.resume", "d6:pausedi0ee"));
        QVERIFY(write(engine + "/torrents/a.torrent", "torrent"));
        const auto before = [&](const QString &file) {
            return file.endsWith(".service")
                ? "old\n[Service]\nExecStart=/a/echo-torrent confine /a/engine -f -g " + engine.toUtf8() + " --log-level=warn\n"
                : QByteArray("old\n");
        };
        for (const QString &file : old) {
            QVERIFY(QDir().mkpath(QFileInfo(root + file).path()));
            QVERIFY(write(root + file, before(file)));
        }
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", root);
        env.insert("HOME", home);
        env.insert("ECHO_INSTALL_TRIAL", "1");
        env.insert("ECHO_INSTALL_SETTLE", row == "dies later" ? "12" : "1");
        env.insert("UNIT", root + old.first());
        env.insert("PATH", dir.filePath("bin") + ":" + env.value("PATH"));
        QProcess process;
        process.setProcessEnvironment(env);
        process.start(repo + "/bin/install-system", {"--yes", "--binary", "/usr/bin/true"});
        QVERIFY(process.waitForFinished(40000));
        const bool reload = row == "reload stops it";
        const bool worked = row == "works" || row == "stopped, works" || reload;
        QCOMPARE(process.exitCode() == 0, worked);
        for (const QString &file : old)
            QCOMPARE(contents(root + file) == before(file), !worked);
        // A file that wasn't there before isn't left behind.
        QCOMPARE(QFileInfo::exists(root + "/etc/polkit-1/rules.d/49-echo-torrent-engine.rules"), worked);
        QCOMPARE(contents(dir.filePath("bin/asked")).contains("\nrestart echo-torrent-engine.service\n"),
                 !worked && !stopped);
        QCOMPARE(contents(dir.filePath("bin/state")), QByteArray(stopped ? "inactive\n" : "active\n"));
        // A stopped engine was never started on the user's own torrents: both
        // times on a folder that holds its settings alone, on another socket.
        const QByteArray apart = contents(dir.filePath("bin/apart"));
        QCOMPARE(apart.count('\n'), stopped ? 2 : reload ? 1 : 0); // its one start isn't apart
        for (const QByteArray &line : apart.split('\n')) {
            if (line.isEmpty() || reload)
                continue;
            QVERIFY2(line.startsWith("folder=" + engine.toUtf8() + "/trial."), line.constData());
            QVERIFY2(line.contains(" holds=settings.json "), line.constData());
            QVERIFY2(line.contains("trial.sock") && !line.contains("rpc.sock"), line.constData());
        }
        QCOMPARE(contents(engine + "/settings.json"), settings);
        QCOMPARE(contents(engine + "/resume/a.resume"), QByteArray("d6:pausedi0ee"));
        QCOMPARE(QDir(engine).entryList(QDir::AllEntries | QDir::NoDotAndDotDot, QDir::Name),
                 (QStringList{"resume", "settings.json", "torrents"}));
        QVERIFY(!QFileInfo::exists(root + "/run/systemd/system/echo-torrent-engine.service.d"));
        QVERIFY(QDir(root + "/etc/echo-torrent").entryList({"before.*"}, QDir::Dirs).isEmpty());
    }

    // Only checked folders reach root's unit, and a drive is given whole.
    void theInstallerLetsTheEngineIntoCheckedFoldersOnly() {
        QTemporaryDir dir;
        const QString home = QFileInfo(dir.path()).canonicalFilePath() + "/home";
        QVERIFY(QDir().mkpath(home + "/.config/echo-torrent"));
        QVERIFY(QDir().mkpath(home + "/.ssh"));
        QVERIFY(QDir().mkpath(home + "/Down loads"));
        QVERIFY(QFile::link(home + "/.ssh", home + "/innocent"));
        const QString config = home + "/.config/echo-torrent/echo-torrent.json";
        const QString unit = dir.filePath("root/etc/systemd/system/echo-torrent-engine.service");
        const QString folders = dir.filePath("root/etc/echo-torrent/folders.json");
        const auto install = [&](const QString &json) {
            QDir(dir.filePath("root")).removeRecursively();
            write(config, json.toUtf8());
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("DESTDIR", dir.filePath("root"));
            env.insert("HOME", home);
            QProcess process;
            process.setProcessEnvironment(env);
            process.start(repo + "/bin/install-system", {"--yes", "--binary", "/usr/bin/true"});
            return process.waitForFinished(20000) && process.exitCode() == 0;
        };
        const auto allowed = [&] {
            QStringList list;
            const QJsonArray found = QJsonDocument::fromJson(contents(folders)).object().value("writable").toArray();
            for (const QJsonValue &value : found)
                list << value.toString();
            return list;
        };

        // Saying no is a cancelled step (130), not a failed one, and writes nothing.
        QProcess asked;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("DESTDIR", dir.filePath("declined"));
        env.insert("HOME", home);
        asked.setProcessEnvironment(env);
        asked.start(repo + "/bin/install-system", {"--binary", "/usr/bin/true"});
        asked.write("n\n");
        asked.closeWriteChannel();
        QVERIFY(asked.waitForFinished(20000));
        QCOMPARE(asked.exitCode(), 130);
        QVERIFY(!QFileInfo::exists(dir.filePath("declined")));

        QVERIFY(install("{}"));
        QCOMPARE(allowed(), (QStringList{home + "/Downloads", home + "/Videos/Movies"}));
        // A library inside the downloads is already covered, and isn't bound apart.
        QVERIFY(install(QString(R"({"downloadDir":"%1/Down loads","moviesDir":"%1/Down loads/Films"})").arg(home)));
        QCOMPARE(allowed(), QStringList{home + "/Down loads"});
        QVERIFY(contents(unit).contains("BindPaths=\"-" + home.toUtf8() + "/Down loads\"\n"));
        // A drive: all of it, by its mount point, spaces and all.
        QVERIFY(install(R"({"downloadDir":"/media/Some Drive/Torrents"})"));
        QCOMPARE(allowed(), QStringList{"/media/Some Drive"});
        QVERIFY(contents(unit).contains("ReadWritePaths=\"-/media/Some Drive\"\n"));
        QVERIFY(contents(unit).contains("InaccessiblePaths=-/mnt\n"));
        QVERIFY(!contents(unit).contains("InaccessiblePaths=-/media\n"));
        QVERIFY(!contents(unit).contains("BindPaths=-/run/media"));

        QStringList bad{"relative", home, "/", "/etc", "/media", home + "/.ssh", home + "/x/.config/y",
                        home + "/innocent", home + "/Downloads/../.ssh", home + "/a%h", home + "/a:b",
                        home + "/a$b", home + "/a\\\"b", home + "/a\\nExecStartPre=+/bin/true"};
        for (const QString &folder : std::as_const(bad))
            for (const char *key : {"downloadDir", "moviesDir", "mount"}) {
                if (qstrcmp(key, "mount") == 0 && folder == "relative")
                    continue;
                QVERIFY2(!install(QString(R"({"%1":"%2"})").arg(key, folder)), qPrintable(key + (" " + folder)));
                QVERIFY(!QFileInfo::exists(unit));
            }
        QVERIFY(!install("[]"));
        QVERIFY(!install("{broken"));
    }

    void onlyEchosFoldersAreActedIn() {
        QTemporaryDir dir;
        const QString base = QFileInfo(dir.path()).canonicalFilePath();
        RpcOptions options = throwawayOptions(dir.path());
        options.downloadDir = base + "/downloads";
        options.moviesDir = base + "/movies";
        options.downloadMount.clear();
        QVERIFY(QDir().mkpath(base + "/downloads/sub"));
        QVERIFY(QDir().mkpath(base + "/private"));
        QVERIFY(QFile::link(base + "/private", base + "/downloads/out"));
        QVERIFY(options.ownFolder(base + "/downloads"));
        QVERIFY(options.ownFolder(base + "/downloads/sub"));
        QVERIFY(options.ownFolder(base + "/movies/Film"));
        QVERIFY(options.ownFolder(options.stagingDir()));
        QVERIFY(!options.ownFolder(base + "/private"));
        QVERIFY(!options.ownFolder(base + "/downloads/out"));
        QVERIFY(!options.ownFolder(base + "/downloads/../private"));
        QVERIFY(!options.ownFolder(base + "/downloads-old"));
        QVERIFY(!options.ownFolder("downloads"));

        // What the installer recorded, and saying so when it doesn't match.
        options.allowedFile = base + "/folders.json";
        QVERIFY(options.engineAllowed("/anywhere")); // no record: not shut in
        QVERIFY(write(options.allowedFile, "{\"writable\":[\"" + base.toUtf8() + "/downloads\"]}"));
        QVERIFY(options.engineAllowed(base + "/downloads/sub"));
        QVERIFY(!options.engineAllowed(base + "/movies"));
        QVERIFY(options.notAllowed(base + "/movies").contains("echo-torrent update --finish"));
        options.downloadDir = base + "/downloads";
        options.moviesDir = base + "/movies";
        QVERIFY(options.foldersShut());
        options.moviesDir = base + "/downloads/Movies";
        QVERIFY(!options.foldersShut());
        QVERIFY(createEngineSettings(options, base + "/movies"));
        options.downloadDir = base + "/movies";
        QVERIFY(engineStartProblem(options).contains("echo-torrent update --finish"));
    }

    // An update restarts the engine through its unit, which repairs first.
    void unsafeSettingsDontStandInTheWayOfARestartByTheUnit() {
        Rig rig;
        QVERIFY(write(rig.options.settingsFile(), "{}"));
        rig.options.engineBinary.clear();
        rig.options.downloadMount.clear(); // the start check looks at real mounts
        rig.options.unit = "echo-torrent-engine.service";
        QVERIFY(!engineStartProblem(rig.options).isEmpty());
        QCOMPARE(engineRestartProblem(rig.options), QString());
        rig.options.unit.clear(); // started by hand, nothing repairs them
        QVERIFY(engineRestartProblem(rig.options).contains("Start Engine"));
    }

    // The engine owns its folder; a link it leaves there is not written through.
    void settingsAreNotWrittenThroughALink() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(QDir().mkpath(options.engineDir));
        QVERIFY(QFile::link(dir.filePath("victim"), options.settingsFile()));
        QVERIFY(createEngineSettings(options, dir.path()));
        QVERIFY(!QFileInfo(options.settingsFile()).isSymLink());
        QVERIFY(!QFileInfo::exists(dir.filePath("victim")));
    }

    // A test once added its torrent to the installed engine: a socket that is
    // a file isn't held back by a namespace, only the names a test is given.
    void systemTestsRefuseTheRealEcho() {
        const QString home = QString::fromLocal8Bit(::getpwuid(::getuid())->pw_dir);
        const auto refused = [](const QStringList &arguments) {
            QProcess guard;
            guard.start("bash", QStringList{"-c", ". \"$0\" && refuse_real \"$@\"",
                                            repo + "/tests/system/guard.sh"} + arguments);
            return guard.waitForFinished(20000) && guard.exitCode() == 1
                && guard.readAllStandardError().startsWith("refusing: ");
        };
        QVERIFY(refused({"echo-torrent-engine", "/tmp/x"}));
        QVERIFY(refused({"echo-torrent-engine.service", "/tmp/x"}));
        QVERIFY(refused({"echo-torrent-prepare", "/tmp/x"}));
        QVERIFY(refused({"t", "/run/echo-torrent-engine/rpc.sock"}));
        QVERIFY(refused({"t", "/tmp/x", home + "/.config/echo-torrent"}));
        QVERIFY(refused({"t", home + "/.local/state/echo-torrent/updates.json"}));
        QVERIFY(refused({"t", home}));
        QVERIFY(refused({"t", ""}));
        QVERIFY(!refused({"echo-torrent-engine-test", home + "/.cache/echo-engine-test", "/run/echo-torrent-engine-test/rpc.sock"}));

        // And what every system test sources asks it before anything else.
        QProcess netns;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("ECHO_TEST_UNIT", "echo-torrent-engine");
        netns.setProcessEnvironment(environment);
        netns.start("bash", {"-c", ". \"$0\"; echo went on", repo + "/tests/system/netns.sh"});
        QVERIFY(netns.waitForFinished(20000));
        QCOMPARE(netns.exitCode(), 1);
        QVERIFY(netns.readAllStandardOutput().isEmpty());
        QVERIFY(netns.readAllStandardError().startsWith("refusing: "));
    }
};

QTEST_GUILESS_MAIN(PrepareTests)
#include "prepare_tests.moc"
