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
#include "names.h"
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
        daemon.listen(options.socketPath);
    }
    void script(const QString &name, const QString &body) {
        write(dir.filePath(name), "#!/bin/sh\n" + body.toUtf8());
        QFile::setPermissions(dir.filePath(name), QFile::ReadOwner | QFile::ExeOwner);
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

// A /dev, /sys and udev of the test's own, for a block device 251:999 that
// is /dev/sda1.
struct Devices {
    QTemporaryDir dir;
    const Drive::Places before = Drive::places;
    Devices() {
        Drive::places = {dir.filePath("by-uuid"), dir.filePath("block"), dir.filePath("udev"),
                         dir.filePath("classes")};
        for (const char *folder : {"by-uuid", "block", "udev"})
            QDir(dir.path()).mkdir(folder);
        write(dir.filePath("sda1"), "");
        QFile::link(dir.filePath("sda1"), dir.filePath("block/251:999"));
    }
    ~Devices() { Drive::places = before; }
    // What udev leaves once it has read the file system; "" for one without a UUID.
    void read(const QString &uuid) {
        write(dir.filePath("udev/b251:999"), "");
        if (!uuid.isEmpty())
            QFile::link(dir.filePath("sda1"), dir.filePath("by-uuid/" + uuid));
    }
    // Plugged in anew: udev hasn't got to it.
    void forget() {
        QFile::remove(dir.filePath("udev/b251:999"));
        for (const QString &name : QDir(dir.filePath("by-uuid")).entryList(QDir::AllEntries | QDir::System
                                                                          | QDir::NoDotAndDotDot))
            QFile::remove(dir.filePath("by-uuid/" + name));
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
        Keeper(rig.options).step();       // the helper has seen which drive it is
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

    void knowsNoIdentityUntilUdevHasReadTheDrive() {
        Devices devices;
        const QString table = devices.dir.filePath("mountinfo");
        QVERIFY(write(table, "50 1 251:999 / /media/A rw - exfat /dev/sda1 rw\n"));
        const auto at = [&table] { return Drive::at("/media/A", table); };
        QVERIFY(at().usable);
        QCOMPARE(at().uuid, QString());
        devices.read("AAAA-0001");
        QCOMPARE(at().uuid, QString("AAAA-0001"));
        // Read, and it has none.
        devices.forget();
        devices.read({});
        QCOMPARE(at().uuid, QString("exfat:/dev/sda1"));
        // No udev to ask, as in the engine's unit: as before.
        Drive::places.udev = devices.dir.filePath("none");
        QCOMPARE(at().uuid, QString("exfat:/dev/sda1"));
    }

    void recordsNothingOfADriveStillBeingRead() {
        Devices devices;
        Rig rig;
        const QString mount = rig.options.downloadMount;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        rig.plug("/dev/sda1");
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(!rig.store().read().known.contains(mount));
        QVERIFY(!rig.store().read().drives.contains(mount));
        devices.read("AAAA-0001");
        keeper.step();
        QCOMPARE(rig.store().read().known.value(mount), QString("AAAA-0001"));

        rig.unplug();
        keeper.step();
        QCOMPARE(rig.store().read().drives.value(mount).uuid, QString("AAAA-0001"));
        // Back, but not read yet: it waits.
        devices.forget();
        rig.plug("/dev/sda1", 51);
        rig.daemon.did.clear();
        keeper.step();
        keeper.step();
        QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", ")));
        QVERIFY(rig.store().read().drives.contains(mount));
        devices.read("AAAA-0001");
        rig.rounds(keeper);
        QVERIFY2(rig.daemon.did.contains("start a"), qPrintable(rig.daemon.did.join(", ")));
        QVERIFY(!rig.store().read().drives.contains(mount));
    }

    // 1.0 could record a drive by its device's name, which another drive may
    // have now: such a record matches nothing with a UUID, and is kept.
    void neverGivesARecordByDeviceNameToAnotherDrive() {
        Devices devices;
        Rig rig;
        const QString mount = rig.options.downloadMount;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0)};
        rig.store().update([&](Prepare::State &s) {
            s.drives[mount] = {"exfat:/dev/sda1", {QString(40, 'a')}};
        });
        rig.plug("/dev/sda1");
        Keeper keeper(rig.options);
        keeper.step(); // not read yet
        devices.read("BBBB-0002");
        keeper.step();
        keeper.step();
        QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", ")));
        QCOMPARE(rig.store().read().drives.value(mount).uuid, QString("exfat:/dev/sda1"));
    }

    // btrfs numbers its mounts itself: the device is told by the source.
    void tellsABtrfsDriveByItsSource() {
        Devices devices;
        const QString table = devices.dir.filePath("mountinfo");
        for (const char *source : {"/dev/sdz1", "/dev/mapper/a disk"}) {
            const QString name = QString(source).contains("mapper") ? "dm-7" : "sdz1";
            const QString in = devices.dir.filePath("classes/" + name);
            QVERIFY(QDir().mkpath(in + "/dm"));
            QVERIFY(write(in + "/dev", "251:999\n"));
            if (name == "dm-7")
                QVERIFY(write(in + "/dm/name", "a disk\n"));
            QVERIFY(write(table, "50 1 0:71 /@home /media/A rw - btrfs "
                                     + QString(source).replace(" ", "\\040").toUtf8() + " rw\n"));
            devices.forget();
            QVERIFY(Drive::at("/media/A", table).usable);
            QCOMPARE(Drive::at("/media/A", table).uuid, QString()); // udev hasn't read it
            QVERIFY(Drive::at("/media/A", table).unread);
            devices.read("AAAA-0001");
            QCOMPARE(Drive::at("/media/A", table).uuid, QString("AAAA-0001"));
            QCOMPARE(Drive::at("/media/A", table).block, QString("251:999"));
            // Pulled out: the mount stays a moment, the device doesn't.
            QVERIFY(QDir(in).removeRecursively());
            QVERIFY(Drive::at("/media/A", table).present && !Drive::at("/media/A", table).usable);
        }
    }

    // A record that names no drive matches none: what is in it stays paused,
    // and is kept until it runs again.
    void neverResumesOntoADriveARecordDoesNotName() {
        Rig rig;
        const QString mount = rig.options.downloadMount, a(40, 'a'), b(40, 'b');
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0),
                               torrent('b', rig.options.downloadDir, "b.bin", 500, 4)};
        rig.store().update([&](Prepare::State &s) { s.drives[mount] = {QString(), {a}}; });
        Keeper keeper(rig.options);
        keeper.step();
        keeper.step();
        QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", ")));
        QCOMPARE(rig.store().read().drives.value(mount).resume, QStringList{a});
    }

    void resumesFromAnUnnamedRecordWhereTheFilesAre() {
        Rig rig;
        const QString mount = rig.options.downloadMount, a(40, 'a');
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0)};
        rig.store().update([&](Prepare::State &s) { s.drives[mount] = {QString(), {a}}; });
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(rig.store().read().drives.contains(mount));
        QVERIFY(write(rig.options.downloadDir + "/a.bin.part", QByteArray(100, 'a')));
        keeper.step();
        QVERIFY(!rig.store().read().drives.contains(mount));
        QVERIFY(rig.store().read().find(a));
    }

    void neverNamesARecordOfAnUnknownDrive() {
        Rig rig;
        const QString mount = rig.options.downloadMount, a(40, 'a'), b(40, 'b');
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0),
                               torrent('b', rig.options.downloadDir, "b.bin", 500, 4)};
        Keeper keeper(rig.options);
        keeper.step();
        rig.store().update([&](Prepare::State &s) { s.drives[mount] = {QString(), {a}}; });
        rig.unplug();
        keeper.step();
        QCOMPARE(rig.store().read().drives.value(mount).uuid, QString());
        QCOMPARE(rig.store().read().drives.value(mount).resume, QStringList({a, b}));
    }

    void forgetsAnUnknownDrivesRecordOnceItsTorrentsRun() {
        Rig rig;
        const QString mount = rig.options.downloadMount;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 4)};
        rig.store().update([&](Prepare::State &s) { s.drives[mount] = {QString(), {QString(40, 'a')}}; });
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(!rig.store().read().drives.contains(mount));
    }

    void fillsNothingOnADriveStillBeingRead() {
        Devices devices;
        Rig rig;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "a.bin", 500, 0)};
        rig.plug("/dev/sda1");
        rig.queue('a');
        Keeper keeper(rig.options);
        rig.rounds(keeper, 5);
        QVERIFY(!QFileInfo::exists(rig.options.downloadDir + "/a.bin.part"));
        devices.read("AAAA-0001");
        rig.rounds(keeper);
        QCOMPARE(QFileInfo(rig.options.downloadDir + "/a.bin.part").size(), qint64(500));
    }

    void startsNoRenameOnADriveStillBeingRead() {
        Devices devices;
        Rig rig;
        QJsonObject film = torrent('a', rig.options.downloadDir, "a.bin", 500, 0);
        film.insert("left_until_done", 0);
        rig.daemon.torrents = {film};
        QVERIFY(write(rig.options.downloadDir + "/a.bin", QByteArray(500, 'a')));
        rig.plug("/dev/sda1");
        const Names::Store names(rig.options.configDir);
        names.update([](Names::State &s) {
            s.since = 1;
            s.requests << Names::Request{QDateTime::currentMSecsSinceEpoch(), "rename", QString(40, 'a'), "New"};
        });
        Keeper keeper(rig.options);
        keeper.step();
        QVERIFY(names.read().journal.hash.isEmpty());
        QVERIFY(!QFileInfo::exists(rig.options.downloadDir + "/New"));
        QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", ")));
    }

    // A rename under way is finished on the drive it was begun on. One that names
    // no drive is finished only where the torrent's own files are.
    void finishesARenameOnlyOnItsOwnDrive_data() {
        QTest::addColumn<QString>("drive");
        QTest::addColumn<qint64>("size");
        QTest::addColumn<bool>("finishes");
        QTest::newRow("the same drive") << "exfat:one" << qint64(1) << true;
        QTest::newRow("another drive") << "exfat:two" << qint64(500) << false;
        QTest::newRow("no drive named, the files are there") << "" << qint64(500) << true;
        QTest::newRow("no drive named, other files are there") << "" << qint64(1) << false;
    }

    void finishesARenameOnlyOnItsOwnDrive() {
        QFETCH(QString, drive);
        QFETCH(qint64, size);
        QFETCH(bool, finishes);
        Rig rig;
        const QString hash(40, 'a');
        QJsonObject film = torrentOf('a', rig.options.downloadDir, {{"New/a.bin", 500, true}});
        film.insert("name", "New");
        film.insert("left_until_done", 0);
        rig.daemon.torrents = {film};
        QVERIFY(QDir().mkpath(rig.options.downloadDir + "/New"));
        QVERIFY(write(rig.options.downloadDir + "/New/a.bin", QByteArray(size, 'a')));
        const Names::Store names(rig.options.configDir);
        names.update([&](Names::State &s) {
            s.since = 1;
            // Stopped by the helper, to be started again.
            s.journal = {hash, rig.options.downloadDir, "Old", "New", false, false, true, false, drive};
        });
        Keeper keeper(rig.options);
        keeper.step();
        keeper.step();
        QCOMPARE(rig.daemon.did.contains("start a"), finishes);
        QCOMPARE(names.read().journal.hash, finishes ? QString() : hash);
        if (!finishes) {
            QVERIFY2(rig.daemon.did.isEmpty(), qPrintable(rig.daemon.did.join(", ")));
        }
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

    // A drive whose identity isn't known is neither the one that was lost nor
    // a name to write down.
    void theWindowMatchesNoDriveItCannotTell() {
        Devices devices;
        Rig rig;
        const QString mount = rig.options.downloadMount;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "running.bin", 500, 4)};
        rig.store().update([&](Prepare::State &s) { s.known.insert(mount, "AAAA-0001"); });
        rig.plug("/dev/sda1"); // and udev never reads it
        Session session(std::make_unique<RpcBackend>(rig.options));
        QSignalSpy back(&session.engine, &Engine::driveReturned);
        session.start();
        QTRY_COMPARE(session.torrents.count(), 1);
        QTRY_VERIFY(session.engine.driveMounted());
        rig.unplug();
        QTRY_VERIFY(rig.daemon.did.contains("stop a"));
        QCOMPARE(rig.store().read().drives.value(mount).resume, QStringList{QString(40, 'a')});
        QCOMPARE(rig.store().read().drives.value(mount).uuid, QString());
        rig.plug("other", 60);
        QTRY_VERIFY(session.engine.driveMounted());
        QCOMPARE(back.size(), 0);
    }

    void theWindowNamesNoRecordThatNamesNone() {
        Rig rig;
        const QString mount = rig.options.downloadMount;
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "running.bin", 500, 4)};
        Session session(std::make_unique<RpcBackend>(rig.options));
        session.start();
        QTRY_COMPARE(session.torrents.count(), 1);
        QTRY_VERIFY(session.engine.driveMounted());
        rig.store().update([&](Prepare::State &s) { s.drives[mount] = {QString(), {}}; });
        rig.unplug();
        QTRY_VERIFY(rig.daemon.did.contains("stop a"));
        QCOMPARE(rig.store().read().drives.value(mount).resume, QStringList{QString(40, 'a')});
        QCOMPARE(rig.store().read().drives.value(mount).uuid, QString());
    }

    void anEngineStartHoldsForADriveItCannotTell_data() {
        QTest::addColumn<QString>("known");
        QTest::addColumn<QString>("recorded");
        QTest::addColumn<QString>("read"); // empty: udev hasn't
        QTest::addColumn<bool>("holds");
        QTest::newRow("never seen, not read yet") << "" << "" << "" << true;
        QTest::newRow("never seen, read") << "" << "" << "AAAA-0001" << false;
        QTest::newRow("only a record, of another") << "" << "BBBB-0002" << "AAAA-0001" << true;
        QTest::newRow("only a record, of this one") << "" << "AAAA-0001" << "AAAA-0001" << false;
        QTest::newRow("seen, another") << "BBBB-0002" << "" << "AAAA-0001" << true;
    }

    void anEngineStartHoldsForADriveItCannotTell() {
        QFETCH(QString, known);
        QFETCH(QString, recorded);
        QFETCH(QString, read);
        QFETCH(bool, holds);
        Devices devices;
        Rig rig;
        const QString engine = rig.options.engineDir, hash(40, 'a');
        QVERIFY(QDir().mkpath(engine + "/torrents") && QDir().mkpath(engine + "/resume"));
        QVERIFY(write(engine + "/torrents/" + hash + ".magnet", "magnet:"));
        rig.store().update([&](Prepare::State &s) {
            if (!known.isEmpty())
                s.known.insert(rig.options.downloadMount, known);
            if (!recorded.isEmpty())
                s.drives[rig.options.downloadMount] = {recorded, {}};
        });
        rig.plug("/dev/sda1");
        if (!read.isEmpty())
            devices.read(read);
        QVERIFY(Held::hold(rig.options));
        QCOMPARE(QFileInfo::exists(Held::listFile(engine)), holds);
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
        QVERIFY(options.notAllowed(base + "/movies").contains("Allow folders"));
        options.downloadDir = base + "/downloads";
        options.moviesDir = base + "/movies";
        QVERIFY(options.foldersShut());
        options.moviesDir = base + "/downloads/Movies";
        QVERIFY(!options.foldersShut());
        QVERIFY(createEngineSettings(options, base + "/movies"));
        options.downloadDir = base + "/movies";
        QVERIFY(!engineStartProblem(options).isEmpty());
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

    void queuedJobWaitsIfADifferentDriveIsSwappedIn() {
        Devices devices;
        Rig rig;
        rig.plug("/dev/sda1");
        devices.read("ORIG-1111");
        const QString hash(40, 'a');
        rig.store().update([&](Prepare::State &s) { s.add(hash); });
        // Running torrent on the original drive: first sight records UUID.
        rig.daemon.torrents = {torrent('a', rig.options.downloadDir, "film.bin", 1000, 4)};
        Keeper keeper(rig.options);
        keeper.step();
        QCOMPARE(rig.store().read().find(hash)->uuid, QString("ORIG-1111"));
        QVERIFY(rig.daemon.did.contains("stop a"));

        // State::add() on an existing job preserves its recorded UUID.
        rig.store().update([&](Prepare::State &s) { s.add(hash).error = "space"; });
        rig.store().update([&](Prepare::State &s) { s.add(hash); });
        const Prepare::State afterAdd = rig.store().read();
        const Prepare::Job *kept = afterAdd.find(hash);
        QVERIFY(kept != nullptr);
        QCOMPARE(kept->uuid, QString("ORIG-1111"));
        QCOMPARE(kept->error, QString());

        // Swap to a different drive at the same mount point: triage must wait.
        devices.forget();
        devices.read("SWAP-2222");
        rig.daemon.did.clear();
        rig.daemon.torrents[0].insert("status", 4);
        keeper.step();
        QVERIFY(!rig.daemon.did.contains("stop a"));
        QVERIFY(!rig.daemon.did.contains("verify a"));
        QVERIFY(!rig.daemon.did.contains("set_location a"));
        QVERIFY(!rig.daemon.did.contains("start a"));
        QCOMPARE(rig.store().read().find(hash)->uuid, QString("ORIG-1111"));

        // Metadata-less magnet on the swapped drive must not be started either.
        rig.daemon.did.clear();
        rig.daemon.torrents[0].insert("status", 0);
        rig.daemon.torrents[0].insert("metadata_percent_complete", 0.0);
        keeper.step();
        QVERIFY(!rig.daemon.did.contains("start a"));

        // Original drive returns: triage proceeds again.
        devices.forget();
        devices.read("ORIG-1111");
        rig.daemon.did.clear();
        rig.daemon.torrents[0].insert("metadata_percent_complete", 1.0);
        rig.daemon.torrents[0].insert("status", 4);
        keeper.step();
        QVERIFY(rig.daemon.did.contains("stop a"));
    }
};

QTEST_GUILESS_MAIN(PrepareTests)
#include "prepare_tests.moc"
