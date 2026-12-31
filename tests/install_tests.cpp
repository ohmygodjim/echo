// Installing for strangers and taking it away again, below folders of its own:
// what `cmake --install` lays out is covered in prepare_tests.cpp, here are the
// removers. Nothing needs root and nothing of the system is touched.
#include <QDirIterator>
#include <QQmlExtensionPlugin>
#include <QtTest>

#include <unistd.h>

#include "updater.h"

Q_IMPORT_QML_PLUGIN(EchoTorrentPlugin)

namespace {

bool write(const QString &path, const QByteArray &data = "x") {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QStringList filesUnder(const QString &folder) {
    QStringList found;
    QDirIterator left(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (left.hasNext())
        found << left.next().mid(folder.size());
    found.sort();
    return found;
}

QString script(const char *name) {
    return QString(ECHO_APP_SOURCE_DIR) + "/bin/" + name;
}

// One hook of the package's .install, with systemctl a function of the shell:
// the system's is never reached. What it was asked for goes to the log.
QString hook(const char *name, bool engineRuns, QString *asked) {
    QTemporaryDir dir;
    const QString log = dir.filePath("systemctl");
    const Update::Ran ran = Update::runProcess(
        {"bash", "-c",
         "systemctl() { echo \"$*\" >>\"$LOG\"; [[ $1 != list-units || -z $ENGINE ]] || echo running; }\n"
         "source \"$1\"; \"$2\"",
         "hook", QString(ECHO_APP_SOURCE_DIR) + "/packaging/arch/echo-torrent.install", name},
        {"LOG=" + log, QString("ENGINE=") + (engineRuns ? "1" : "")}, 30000);
    QFile file(log);
    *asked = file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
    return ran.code == 0 ? QString::fromUtf8(ran.out) : QString();
}

} // namespace

class InstallTests : public QObject {
    Q_OBJECT

private slots:
    // The old engine runs the old copy until the lock is updated, so the note
    // has the lock updated first, from the program no old copy comes before.
    void theNoteRemovesAnOldCopyOnlyAfterTheLockIsUpdated() {
        for (const char *name : {"post_install", "post_upgrade"}) {
            QString asked;
            const QString said = hook(name, false, &asked);
            const qsizetype open = said.indexOf("/usr/bin/echo-torrent"), update = said.indexOf("\"Update lock\""),
                            remove = said.indexOf("rm -f ~/.local/bin/echo-torrent");
            QVERIFY2(open >= 0 && update > open && remove > update, qPrintable(said));
        }
    }

    // The watcher has no way to change over by itself.
    void anUpgradeLeavesAWatcherWithAnEngineAndSaysHowToChangeIt() {
        QString asked;
        const QString said = hook("post_upgrade", true, &asked);
        QVERIFY2(asked.contains("daemon-reload"), qPrintable(asked));
        QVERIFY2(!asked.contains("restart"), qPrintable(asked));
        QVERIFY2(said.contains("sudo systemctl restart echo-torrent-watch.service"), qPrintable(said));
        QVERIFY2(!said.contains("downloads stop"), qPrintable(said));
    }

    void anUpgradeWithNoEngineRestartsTheWatcher() {
        QString asked;
        const QString said = hook("post_upgrade", false, &asked);
        QVERIFY2(asked.contains("try-restart echo-torrent-watch.service"), qPrintable(asked));
        QVERIFY2(!said.contains("sudo systemctl"), qPrintable(said));
    }

    // What install-system writes, and what later parts of the root side will
    // name the same way, all goes. What isn't Echo's stays.
    void removingTheSystemPartsLeavesNothingOfEchos() {
        QTemporaryDir dir;
        const QString root = dir.filePath("root");
        const QStringList environment{"DESTDIR=" + root, "HOME=" + dir.filePath("home")};
        QVERIFY(QDir().mkpath(dir.filePath("home")));
        for (const char *path : {"/etc/systemd/system/echo-torrent-engine-lock.service",
                                 "/etc/systemd/system/echo-torrent-engine.service",
                                 "/etc/systemd/system/echo-torrent-watch.service",
                                 "/etc/systemd/system/multi-user.target.wants/echo-torrent-engine@somebody.service",
                                 "/run/systemd/system/echo-torrent-engine@somebody.service.d/50-tunnel.conf",
                                 "/etc/NetworkManager/dispatcher.d/90-echo-torrent-engine",
                                 "/etc/polkit-1/rules.d/49-echo-torrent-engine.rules",
                                 "/etc/echo-torrent/somebody/vpn.json", "/run/echo-torrent/somebody/tunnel.json",
                                 "/usr/lib/echo-torrent/engine-lock"})
            QVERIFY(write(root + path));
        const QStringList others{"/etc/NetworkManager/dispatcher.d/10-other", "/etc/polkit-1/rules.d/50-other.rules",
                                 "/etc/systemd/system/other.service", "/usr/lib/echo-torrent/echo-torrent-engine"};
        for (const QString &path : others)
            QVERIFY(write(root + path));
        for (int i = 0; i < 2; ++i) { // and again, with nothing there
            const Update::Ran out = Update::runProcess({script("remove-system")}, environment, 30000);
            QVERIFY2(out.code == 0, out.err.constData());
        }
        QStringList expected = others;
        expected.sort();
        QCOMPARE(filesUnder(root), expected);
    }

    // As a package is made: everything under the prefix inside DESTDIR, the
    // users' units where systemd looks, and nothing that runs or is enabled.
    void installingForAPackage() {
        QTemporaryDir dir;
        const Update::Ran ran = Update::runProcess(
            {"cmake", "--install", ECHO_APP_BUILD_DIR, "--prefix", "/usr"}, {"DESTDIR=" + dir.path()}, 120000);
        QVERIFY2(ran.code == 0, ran.err.constData());
        const QStringList files = filesUnder(dir.path());
        for (const QString &file : files) {
            QVERIFY2(file.startsWith("/usr/"), qPrintable(file));
            QVERIFY2(!file.contains(".wants/"), qPrintable(file));
        }
        for (const char *file : {"/usr/bin/echo-torrent", "/usr/lib/echo-torrent/echo-torrent-engine",
                                 "/usr/lib/echo-torrent/remove-system",
                                 "/usr/lib/systemd/user/echo-torrent-prepare.service",
                                 "/usr/share/applications/echo-torrent.desktop",
                                 "/usr/share/licenses/echo-torrent/LICENSE",
                                 "/usr/share/licenses/echo-torrent/engine/NOTICE",
                                 "/usr/share/echo-torrent/widget/echotorrent.bar/manifest.json"})
            QVERIFY2(files.contains(file), file);
        QFile unit(dir.path() + "/usr/lib/systemd/user/echo-torrent-prepare.service");
        QVERIFY(unit.open(QIODevice::ReadOnly));
        QVERIFY(unit.readAll().contains("ExecStart=/usr/bin/echo-torrent prepare\n"));
    }

    void removingTheSystemPartsNeedsRoot() {
        if (::getuid() == 0)
            QSKIP("run as root");
        const Update::Ran ran = Update::runProcess({script("remove-system")}, {"DESTDIR="}, 30000);
        QCOMPARE(ran.code, 1);
        QVERIFY(ran.err.contains("run it as root"));
    }

    void uninstallingASourceBuild_data() {
        QTest::addColumn<bool>("settings");
        QTest::newRow("settings stay") << false;
        QTest::newRow("settings too") << true;
    }
    void uninstallingASourceBuild() {
        QFETCH(bool, settings);
        QTemporaryDir dir;
        const QString root = dir.filePath("root");
        const QString home = "/home/somebody", prefix = home + "/.local";
        const QStringList app{"/bin/echo-torrent", "/bin/echo-torrent.previous",
                              "/lib/echo-torrent/echo-torrent-engine", "/lib/echo-torrent/echo-torrent-engine.previous",
                              "/lib/echo-torrent/recipe.previous/version.cmake",
                              "/share/systemd/user/echo-torrent-prepare.service",
                              "/share/applications/echo-torrent.desktop",
                              "/share/icons/hicolor/scalable/apps/echo-torrent.svg",
                              "/share/licenses/echo-torrent/engine/third-party/later-LICENSE",
                              "/share/echo-torrent/widget/echotorrent.bar/manifest.json"};
        for (const QString &path : app)
            QVERIFY(write(root + prefix + path));
        const QStringList kept{home + "/.local/bin/other", home + "/Downloads/film.mkv"};
        const QStringList own{home + "/.config/echo-torrent/echo-torrent.json",
                              home + "/.local/state/echo-torrent/updates.json",
                              home + "/.cache/echo-torrent/engine-src/x"};
        for (const QString &path : kept + own)
            QVERIFY(write(root + path));
        QVERIFY(write(root + home + "/.config/omarchy/plugins/echotorrent.bar/manifest.json"));
        QVERIFY(write(root + "/etc/echo-torrent/folders.json"));
        QStringList command{script("uninstall"), "--prefix", prefix, "--yes"};
        if (settings)
            command << "--settings";
        const Update::Ran ran = Update::runProcess(
            command, {"DESTDIR=" + root, "HOME=" + home, "XDG_CONFIG_HOME=", "XDG_STATE_HOME=", "XDG_CACHE_HOME="},
            30000);
        QVERIFY2(ran.code == 0, ran.err.constData());
        QStringList expected = kept;
        if (!settings)
            expected += own;
        expected.sort();
        QCOMPARE(filesUnder(root), expected);
    }

    void uninstallingAPackageLayoutLeavesNothing() {
        QTemporaryDir dir;
        const QString root = dir.path();
        const Update::Ran installed = Update::runProcess(
            {"cmake", "--install", ECHO_APP_BUILD_DIR, "--prefix", "/usr"}, {"DESTDIR=" + root}, 120000);
        QVERIFY2(installed.code == 0, installed.err.constData());
        QVERIFY(!filesUnder(root).isEmpty());
        const Update::Ran removed = Update::runProcess(
            {script("uninstall"), "--yes"},
            {"DESTDIR=" + root, "HOME=" + dir.filePath("home"), "ECHO_UNINSTALL_NO_SYSTEMD=1"}, 30000);
        QVERIFY2(removed.code == 0, removed.err.constData());
        QCOMPARE(filesUnder(root), QStringList{});
    }
};

QTEST_GUILESS_MAIN(InstallTests)
#include "install_tests.moc"
