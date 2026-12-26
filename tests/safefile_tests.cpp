// What a shut-in engine could plant in the folders it writes, and what Echo,
// which isn't shut in, does when it finds it there.
#include <QTest>

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <atomic>
#include <thread>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "prepare.h"
#include "rpc_support.h"
#include "safefile.h"
#include "trash.h"

namespace {

bool put(const QString &path, const QByteArray &data) {
    QDir().mkpath(path.left(path.lastIndexOf('/')));
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(data) == data.size();
}

QByteArray at(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("(missing)");
}

QByteArray name(const QString &path) {
    return QFile::encodeName(path);
}

// Runs change over and over beside the test, as an engine would.
class Meddler {
public:
    explicit Meddler(std::function<void()> change) : m_thread([this, change] {
        while (!m_stop)
            change();
    }) {}
    ~Meddler() {
        m_stop = true;
        m_thread.join();
    }

private:
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

const QByteArray secret = "-----BEGIN OPENSSH PRIVATE KEY-----\n";

} // namespace

class SafeFileTests : public QObject {
    Q_OBJECT

private:
    // Nothing in the engine's folder holds the secret.
    static bool leaked(const RpcOptions &options) {
        const QDir dir(options.engineDir);
        // Read without following: the engine may swap a name while this looks.
        QByteArray data;
        for (const QString &entry : dir.entryList(QDir::Files | QDir::System | QDir::Hidden))
            if (SafeFile::read(dir.filePath(entry), 1 << 20, &data) && data.contains("OPENSSH"))
                return true;
        return false;
    }

private slots:
    void readsOnlyPlainFiles() {
        QTemporaryDir dir;
        QVERIFY(put(dir.filePath("plain"), "0123456789"));
        QVERIFY(QFile::link(dir.filePath("plain"), dir.filePath("link")));
        QCOMPARE(::mkfifo(name(dir.filePath("pipe")).constData(), 0600), 0);
        QByteArray data;
        QVERIFY(SafeFile::read(dir.filePath("plain"), 4, &data));
        QCOMPARE(data, QByteArray("0123"));
        QVERIFY(!SafeFile::read(dir.filePath("link"), 100, &data));
        QVERIFY(SafeFile::read(dir.filePath("link"), 100, &data, true));
        QVERIFY(!SafeFile::read(dir.filePath("pipe"), 100, &data)); // and at once
        QVERIFY(!SafeFile::read("/dev/zero", 100, &data));
        QVERIFY(!SafeFile::read(dir.path(), 100, &data));
    }

    void plantedSettingsAreRemovedNotFollowed_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"link", "dangling", "pipe", "folder", "full folder", "socket"})
            QTest::newRow(what) << what;
    }

    void plantedSettingsAreRemovedNotFollowed() {
        QFETCH(QString, what);
        for (const bool create : {false, true}) {
            QTemporaryDir dir;
            const RpcOptions options = throwawayOptions(dir.path());
            QVERIFY(QDir().mkpath(options.engineDir));
            const QString settings = options.settingsFile();
            const QString key = dir.filePath("home/id_ed25519");
            QVERIFY(put(key, secret));
            QLocalServer server;
            if (what == "link")
                QVERIFY(QFile::link(key, settings));
            else if (what == "dangling")
                QVERIFY(QFile::link(dir.filePath("home/new"), settings));
            else if (what == "pipe")
                QCOMPARE(::mkfifo(name(settings).constData(), 0600), 0);
            else if (what == "folder")
                QVERIFY(QDir().mkpath(settings));
            else if (what == "full folder")
                QVERIFY(put(settings + "/x", "x"));
            else
                QVERIFY(server.listen(settings));
            QVERIFY(!engineSettingsTied(options));
            QString kept;
            if (create)
                QVERIFY(createEngineSettings(options, options.downloadDir));
            else
                QVERIFY(repairEngineSettings(options, &kept));
            QVERIFY(QFileInfo(settings).isFile() && !QFileInfo(settings).isSymLink());
            QVERIFY(engineSettingsTied(options));
            QVERIFY(kept.isEmpty()); // nothing of it was worth keeping
            QCOMPARE(at(key), secret);
            QVERIFY(!QFileInfo::exists(dir.filePath("home/new")));
            QVERIFY(!leaked(options));
        }
    }

    void aSwapDuringRepairNeverWins() {
        QTemporaryDir dir;
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(QDir().mkpath(options.engineDir));
        const QString settings = options.settingsFile();
        const QString key = dir.filePath("home/id_ed25519");
        QVERIFY(put(key, secret));
        const QByteArray target = name(settings), link = name(options.engineDir + "/.link"),
                         plain = name(options.engineDir + "/.plain"), from = name(key);
        {
            const Meddler engine([&] {
                ::unlink(link.constData());
                if (::symlink(from.constData(), link.constData()) == 0)
                    ::rename(link.constData(), target.constData());
                const int fd = ::open(plain.constData(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
                if (fd >= 0) {
                    const bool wrote = ::write(fd, "{}", 2) == 2;
                    ::close(fd);
                    if (wrote)
                        ::rename(plain.constData(), target.constData());
                }
            });
            for (int i = 0; i < 1500; ++i) {
                if (i % 2)
                    repairEngineSettings(options);
                else
                    createEngineSettings(options, options.downloadDir);
                QCOMPARE(at(key), secret);
                QVERIFY(!leaked(options));
            }
        }
    }

    void aLinkedEngineFolderIsNotUsed() {
        QTemporaryDir dir;
        const RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(put(dir.filePath("home/settings.json"), secret));
        QVERIFY(QDir().mkpath(options.configDir));
        QVERIFY(QFile::link(dir.filePath("home"), options.engineDir));
        QVERIFY(!repairEngineSettings(options));
        QVERIFY(!createEngineSettings(options, options.downloadDir));
        QCOMPARE(at(dir.filePath("home/settings.json")), secret);
    }

    void removingBelowAFolderNeverLeavesIt() {
        QTemporaryDir dir;
        const QString staging = dir.filePath("staging");
        const QStringList files{"T/a.bin", "T/d/b.bin"};
        for (const QString &file : files) {
            QVERIFY(put(dir.filePath("home/" + file), secret));
            QVERIFY(put(staging + "/" + file, "x"));
        }
        QVERIFY(put(dir.filePath("home/a.bin"), secret));
        QVERIFY(put(dir.filePath("home/b.bin"), secret));
        const QByteArray folder = name(staging + "/T/d"), aside = name(staging + "/T/was"),
                         out = name(dir.filePath("home"));
        const Meddler engine([&] {
            ::rename(folder.constData(), aside.constData());
            if (::symlink(out.constData(), folder.constData()) == 0) {
                ::sched_yield();
                ::unlink(folder.constData());
            }
            ::rename(aside.constData(), folder.constData());
        });
        for (int i = 0; i < 1500; ++i) {
            const int made = ::open(name(staging + "/T/d/b.bin").constData(), O_WRONLY | O_CREAT | O_NOFOLLOW, 0600);
            if (made >= 0)
                ::close(made);
            SafeFile::removeBelow(staging, files);
            for (const char *kept : {"home/a.bin", "home/b.bin", "home/T/a.bin", "home/T/d/b.bin"})
                QCOMPARE(at(dir.filePath(kept)), secret);
        }
    }

    // The real move, not a test's: a folder swapped under it redirects nothing.
    void aSwapNeverSendsTheUsersFileToTheTrash() {
        QTemporaryDir dir;
        const QByteArray data = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath("share")));
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", data); });
        const QString downloads = dir.filePath("dl");
        QVERIFY(put(dir.filePath("home/a.bin"), secret));
        QVERIFY(put(downloads + "/T/a.bin", "torrent"));
        const QByteArray folder = name(downloads + "/T"), aside = name(downloads + "/was"),
                         out = name(dir.filePath("home"));
        int moved = 0;
        {
            const Meddler engine([&] {
                ::rename(folder.constData(), aside.constData());
                if (::symlink(out.constData(), folder.constData()) == 0) {
                    ::sched_yield();
                    ::unlink(folder.constData());
                }
                ::rename(aside.constData(), folder.constData());
            });
            for (int i = 0; i < 20000; ++i) {
                const int made = ::open(name(downloads + "/T/a.bin").constData(), O_WRONLY | O_CREAT | O_EXCL
                                            | O_NOFOLLOW, 0600);
                if (made >= 0)
                    ::close(made);
                moved += Trash::move(downloads + "/T/a.bin", {downloads}, {}, nullptr);
                QCOMPARE(at(dir.filePath("home/a.bin")), secret);
            }
        }
        QVERIFY(moved > 0);
    }

    void theTrashIsOneTheDesktopCanRead() {
        QTemporaryDir dir;
        const QByteArray data = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath("share")));
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", data); });
        const QString path = dir.filePath("dl/a b%.bin");
        QString first, second;
        QVERIFY(put(path, "one"));
        QVERIFY(Trash::move(path, {dir.filePath("dl")}, {}, &first));
        QVERIFY(put(path, "two"));
        QVERIFY(Trash::move(path, {dir.filePath("dl")}, {}, &second));
        QCOMPARE(at(first), QByteArray("one"));
        QCOMPARE(at(second), QByteArray("two"));
        QVERIFY(first.startsWith(QFileInfo(dir.path()).canonicalFilePath() + "/share/Trash/files/"));
        const QByteArray record = at(dir.filePath("share/Trash/info/a b%.bin.trashinfo"));
        QVERIFY2(record.startsWith("[Trash Info]\nPath=/"), record.constData());
        QVERIFY(record.contains("/dl/a%20b%25.bin\nDeletionDate="));
    }

    // On another filesystem the trash is the drive's own, never through a link.
    void aDrivesTrashIsNotFollowedElsewhere() {
        const QString trash = "/dev/shm/.Trash-" + QString::number(::getuid());
        QTemporaryDir drive("/dev/shm/echo-torrent-XXXXXX"), dir;
        if (!drive.isValid() || QFileInfo::exists(trash) || QFileInfo(trash).isSymLink())
            QSKIP("/dev/shm can't stand in for a drive here");
        const QByteArray data = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath("share")));
        const auto restore = qScopeGuard([&] {
            qputenv("XDG_DATA_HOME", data);
            if (QFileInfo(trash).isSymLink())
                QFile::remove(trash);
            else
                QDir(trash).removeRecursively();
        });
        QVERIFY(put(drive.filePath("a.bin"), "torrent"));
        QVERIFY(QDir().mkpath(dir.filePath("home")));
        QVERIFY(QFile::link(dir.filePath("home"), trash));
        QVERIFY(!Trash::move(drive.filePath("a.bin"), {drive.path()}, {}, nullptr));
        QVERIFY(QDir(dir.filePath("home")).isEmpty());
        QVERIFY(QFile::remove(trash));
        QString inTrash;
        QVERIFY(Trash::move(drive.filePath("a.bin"), {drive.path()}, {}, &inTrash));
        QCOMPARE(inTrash, trash + "/files/a.bin");
        QVERIFY(at(trash + "/info/a.bin.trashinfo").contains("\nPath=" + QDir("/dev/shm").relativeFilePath(
                    drive.filePath("a.bin")).toUtf8() + "\n"));
    }

    void aTrashOthersCanReachIsNotUsed_data() {
        QTest::addColumn<QString>("open");
        for (const char *folder : {"Trash", "Trash/files", "Trash/info"})
            QTest::newRow(folder) << folder;
    }
    void aTrashOthersCanReachIsNotUsed() {
        QFETCH(QString, open);
        QTemporaryDir dir;
        const QByteArray data = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath("share")));
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", data); });
        QVERIFY(put(dir.filePath("dl/T/a.bin"), "torrent"));
        for (const char *folder : {"Trash", "Trash/files", "Trash/info"}) {
            QVERIFY(QDir().mkpath(dir.filePath("share/") + folder));
            QCOMPARE(::chmod(name(dir.filePath("share/") + folder).constData(), 0700), 0);
        }
        QCOMPARE(::chmod(name(dir.filePath("share/" + open)).constData(), 0750), 0);
        const Trash::Result result = Trash::files(dir.filePath("dl"), "T", {"T/a.bin"});
        QVERIFY(!result.ok);
        QVERIFY2(result.message.contains("no usable trash"), qPrintable(result.message));
        QCOMPARE(at(dir.filePath("dl/T/a.bin")), QByteArray("torrent"));
        QCOMPARE(::chmod(name(dir.filePath("share/" + open)).constData(), 0700), 0);
        QVERIFY(Trash::files(dir.filePath("dl"), "T", {"T/a.bin"}).ok);
    }

    void aLinkedTrashIsNotUsed_data() { aTrashOthersCanReachIsNotUsed_data(); }
    void aLinkedTrashIsNotUsed() {
        QFETCH(QString, open);
        QTemporaryDir dir;
        const QByteArray data = qgetenv("XDG_DATA_HOME");
        qputenv("XDG_DATA_HOME", QFile::encodeName(dir.filePath("share")));
        const auto restore = qScopeGuard([&] { qputenv("XDG_DATA_HOME", data); });
        QVERIFY(put(dir.filePath("dl/T/a.bin"), "torrent"));
        QVERIFY(QDir().mkpath(dir.filePath("elsewhere")));
        QVERIFY(QDir().mkpath(QFileInfo(dir.filePath("share/" + open)).path()));
        QCOMPARE(::chmod(name(QFileInfo(dir.filePath("share/" + open)).path()).constData(), 0700), 0);
        QVERIFY(QFile::link(dir.filePath("elsewhere"), dir.filePath("share/" + open)));
        QVERIFY(!Trash::files(dir.filePath("dl"), "T", {"T/a.bin"}).ok);
        QCOMPARE(at(dir.filePath("dl/T/a.bin")), QByteArray("torrent"));
        QVERIFY(QDir(dir.filePath("elsewhere")).entryList(QDir::Files | QDir::Hidden).isEmpty());
    }

    // The second file fails after the trash has been swapped for a link to a
    // folder holding a file of the same name: the first comes back regardless.
    void aSwapDuringTheRollbackRedirectsNothing() {
        QTemporaryDir dir;
        const QString trash = dir.filePath("trash"), dl = dir.filePath("dl");
        QVERIFY(put(dl + "/T/a.bin", "one") && put(dl + "/T/b.bin", "two") && put(dl + "/T/own.txt", "user"));
        QVERIFY(put(dir.filePath("home/a.bin"), secret));
        QVERIFY(QDir().mkpath(trash + "/files") && QDir().mkpath(trash + "/info"));
        int files = 0;
        const Trash::Mover mover = [&](const QString &path, QString *pathInTrash) {
            const QString leaf = QFileInfo(path).fileName();
            if (!leaf.startsWith(".echo-torrent") && ++files == 2) {
                QDir().rename(trash + "/files", trash + "/was");
                QFile::link(dir.filePath("home"), trash + "/files");
                return false;
            }
            *pathInTrash = trash + "/files/" + leaf;
            return QFile::rename(path, *pathInTrash);
        };
        const Trash::Result result = Trash::files(dl, "T", {"T/a.bin", "T/b.bin"}, mover);
        QVERIFY(!result.ok);
        QVERIFY2(result.message.contains("they were kept"), qPrintable(result.message));
        QCOMPARE(at(dl + "/T/a.bin"), QByteArray("one"));
        QCOMPARE(at(dl + "/T/b.bin"), QByteArray("two"));
        QCOMPARE(at(dir.filePath("home/a.bin")), secret);
    }

    // What is in the trash by then isn't what went: it is left where it is.
    void onlyWhatWentComesBack() {
        QTemporaryDir dir;
        const QString trash = dir.filePath("trash"), dl = dir.filePath("dl");
        QVERIFY(put(dl + "/T/a.bin", "one") && put(dl + "/T/b.bin", "two") && put(dl + "/T/own.txt", "user"));
        QVERIFY(QDir().mkpath(trash + "/files"));
        int files = 0;
        const Trash::Mover mover = [&](const QString &path, QString *pathInTrash) {
            const QString leaf = QFileInfo(path).fileName();
            if (!leaf.startsWith(".echo-torrent") && ++files == 2) {
                QFile::rename(trash + "/files/a.bin", trash + "/files/kept");
                put(trash + "/files/a.bin", "another");
                return false;
            }
            *pathInTrash = trash + "/files/" + leaf;
            return QFile::rename(path, *pathInTrash);
        };
        const Trash::Result result = Trash::files(dl, "T", {"T/a.bin", "T/b.bin"}, mover);
        QVERIFY2(result.message.contains("none were deleted"), qPrintable(result.message));
        QCOMPARE(at(trash + "/files/a.bin"), QByteArray("another"));
        QCOMPARE(at(trash + "/files/kept"), QByteArray("one"));
    }

    // Run by tests/system/trash.sh on a filesystem of its own, in a session bus
    // of its own: the desktop's trash (which Flea uses) restores what we put there.
    void trashOnARealDriveCanBeRestored() {
        const QString drive = qEnvironmentVariable("ECHO_TEST_DRIVE");
        if (drive.isEmpty())
            QSKIP("tests/system/trash.sh runs this");
        const bool permissions = qEnvironmentVariable("ECHO_TEST_FS") == "ext4";
        const QString trash = drive + "/.Trash-" + QString::number(::getuid());
        const QString home = qEnvironmentVariable("ECHO_TEST_HOME_FILES");
        QVERIFY(put(drive + "/dl/T/a b%.bin", "on the drive"));
        QVERIFY(put(home + "/at home.bin", "at home"));
        if (permissions) {
            QVERIFY(QDir().mkpath(trash));
            QCOMPARE(::chmod(name(trash).constData(), 0755), 0);
            const Trash::Result refused = Trash::files(drive + "/dl", "T", {"T/a b%.bin"});
            QVERIFY(!refused.ok);
            QVERIFY2(refused.message.contains("no usable trash"), qPrintable(refused.message));
            QCOMPARE(at(drive + "/dl/T/a b%.bin"), QByteArray("on the drive"));
            QCOMPARE(::chmod(name(trash).constData(), 0700), 0);
        }
        const Trash::Result gone = Trash::files(drive + "/dl", "T", {"T/a b%.bin"});
        QVERIFY2(gone.ok, qPrintable(gone.message));
        QVERIFY(!QFileInfo::exists(drive + "/dl/T"));
        QVERIFY(QFileInfo::exists(trash + "/files/T/a b%.bin"));
        QVERIFY(Trash::move(home + "/at home.bin", {home}, {}, nullptr));

        const auto gio = [](const QStringList &arguments) {
            QProcess process;
            process.start("gio", arguments);
            process.waitForFinished(20000);
            return QString::fromUtf8(process.readAllStandardOutput());
        };
        // Another file manager's restore, where one is named, in place of gio's.
        const QString restorer = qEnvironmentVariable("ECHO_TEST_RESTORE");
        for (const QString &original : {drive + "/dl/T", home + "/at home.bin"}) {
            if (!restorer.isEmpty()) {
                QCOMPARE(QProcess::execute(restorer, {original}), 0);
                QVERIFY(QFileInfo::exists(original));
                continue;
            }
            QString uri;
            const auto found = [&] {
                for (const QString &line : gio({"trash", "--list"}).split('\n'))
                    if (line.section('\t', 1) == original)
                        uri = line.section('\t', 0, 0);
                return !uri.isEmpty();
            };
            QTRY_VERIFY_WITH_TIMEOUT(found(), 20000);
            gio({"trash", "--restore", uri});
            QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(original), 20000);
        }
        QCOMPARE(at(drive + "/dl/T/a b%.bin"), QByteArray("on the drive"));
        QCOMPARE(at(home + "/at home.bin"), QByteArray("at home"));
    }

    void theFillerStaysInItsFolders() {
        QTemporaryDir dir;
        const QString downloads = dir.filePath("dl");
        QVERIFY(put(dir.filePath("home/a.bin.part"), secret));
        QVERIFY(QDir().mkpath(downloads));
        QVERIFY(QFile::link(dir.filePath("home"), downloads + "/sub"));
        const QStringList roots{downloads};
        QVERIFY(!Prepare::look(downloads + "/sub", "a.bin", roots).part);
        Prepare::Append append(downloads + "/sub", "a.bin", 4096, roots);
        QCOMPARE(append.step(4096, 4096), Prepare::Append::Unsafe);
        QCOMPARE(at(dir.filePath("home/a.bin.part")), secret);
    }

    void aFolderOnADriveIsNotARootOfItsOwn() {
        RpcOptions options = throwawayOptions("/nowhere");
        options.downloadMount = options.moviesMount = "/media/d";
        options.downloadDir = "/media/d/Downloads";
        options.moviesDir = "/media/d/Movies";
        QCOMPARE(options.ownRoots(), (QStringList{"/media/d", "/nowhere/c/staging"}));
    }

    void theEngineDoesNotChooseWhereAnInstalledEchoConnects() {
        QTemporaryDir dir;
        RpcOptions options = throwawayOptions(dir.path());
        QVERIFY(put(options.settingsFile(), "{\"rpc_bind_address\":\"unix:/run/docker.sock\"}"));
        options.unit = "echo-torrent-engine.service";
        QCOMPARE(engineSocket(options), options.socketPath);
    }

    void aLinkToAnotherSocketIsNotConnectedTo() {
        QTemporaryDir dir;
        QLocalServer other;
        QVERIFY(other.listen(dir.filePath("other")));
        QVERIFY(QFile::link(dir.filePath("other"), dir.filePath("rpc.sock")));
        QString through;
        QCOMPARE(SafeFile::openSocket(dir.filePath("rpc.sock"), &through), -1);
        const int held = SafeFile::openSocket(dir.filePath("other"), &through);
        QVERIFY(held >= 0);
        QLocalSocket client;
        client.connectToServer(through);
        QVERIFY(client.waitForConnected(2000));
        ::close(held);
    }
};

QTEST_GUILESS_MAIN(SafeFileTests)
#include "safefile_tests.moc"
