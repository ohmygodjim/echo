// The updater with everything outside it faked: GitHub's answers, git, cmake,
// systemctl and the engine. Nothing here touches the network or a real binary.
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <pwd.h>
#include <unistd.h>

#include "health.h"
#include "updater.h"

Q_IMPORT_QML_PLUGIN(EchoTorrentPlugin)

using namespace Update;

namespace {

const QString commit = QString(40, 'a');
// A release's engine/version.cmake: the engine installed here, built anew.
const QByteArray newRecipe = "set(ENGINE_VERSION \"4.1.5\")\nset(ENGINE_COMMIT \"" + QByteArray(40, 'a') + "\")\n";

QJsonObject release(const QString &version, const QString &body = "Bug fixes.", bool beta = false, bool draft = false) {
    return {{"tag_name", version},
            {"name", "Transmission " + version},
            {"body", body},
            {"prerelease", beta},
            {"draft", draft}};
}

bool write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The world: the "binaries" are files holding their version.
struct World {
    QTemporaryDir dir;
    Options o;
    QList<QJsonObject> releases{release("4.1.5")};
    QByteArray advisories = "[]";
    int status = 200;
    QByteArray tags;
    int gitCode = 0;
    QByteArray gitErr;
    QString head = commit;
    int urlsAsked = 0;

    bool buildFails = false;
    int fetchCode = 0; // what engine/fetch-source.py says of the release
    QByteArray buildError = "error: it does not compile";
    bool startFails = false; // systemctl start fails for any engine
    QString engineCommit = commit; // what the official repository's tag names
    QByteArray signedBy = "github";
    QString trial;              // what trying the new engine says
    bool newStartFails = false; // systemctl start fails for the new engine
    bool newLosesTorrent = false;
    bool running = true;
    int busyFor = 0; // looks before the fill is over
    QString newEchoSays = "0.2.0";
    QString blocked; // startProblem
    bool engineCheckFails = false;      // the new Echo's own `engine-check`
    QStringList checkEnvironment;       // what that was run with
    bool newEchoBreaksEngine = false;   // the engine's unit won't start under the new Echo
    bool magnetArrives = false;         // another torrent turns up during the restart
    bool magnetSettles = false;         // one without its file list gets it, and pauses
    int recipeBytes = 0;                // the new release's recipe file
    QString runningVersion;             // what the running engine says, if not its file's
    QList<QStringList> terminals;
    QList<QStringList> commands;
    qint64 clock = 1000000;

    World() {
        o.stateDir = dir.filePath("state");
        o.configDir = dir.filePath("config");
        o.cacheDir = dir.filePath("cache");
        o.engineBinary = dir.filePath("lib/echo-torrent/echo-torrent-engine");
        o.appBinary = dir.filePath("bin/echo-torrent");
        o.recipeDir = dir.filePath("lib/echo-torrent/recipe");
        o.echoRemote = "https://github.com/someone/echo.git";
        o.echoVersion = "0.1.0";
        o.releaseKey = "ssh-ed25519 AAAA";
        o.verify = [](const QString &, const QString &, const QString &) { return QString(); };
        o.systemDir = dir.filePath("lib/echo-torrent/system");
        o.systemStamp = dir.filePath("etc/system-revision");
        o.systemUnit = dir.filePath("etc/echo-torrent-engine.service"); // not there: not installed
        write(o.systemDir + "/bin/install-system", "old installer");
        write(o.systemDir + "/share/system/echo-torrent-engine.service.in", "old unit");
        o.terminal = [this](const QStringList &command) { return terminals << command, true; };
        o.unit = "echo-torrent-engine.service";
        o.waitMs = 5;
        o.longestWaitMs = 2000;
        o.answerMs = 50;
        write(o.engineBinary, "4.1.5");
        write(o.configDir + "/engine/settings.json", "{}");
        write(o.appBinary, "0.1.0");
        write(o.recipeDir + "/build-engine.cmake", "# recipe");
        write(o.recipeDir + "/fetch-source.py", "# fetcher");

        o.now = [this] { return clock; };
        o.busy = [this] { return busyFor > 0 && busyFor--; };
        o.startProblem = [this] { return blocked; };
        o.tryEngine = [this](const QString &, const QString &) { return trial; };
        o.view = [this](EngineView *view) {
            if (!running)
                return false;
            view->version = runningVersion.isEmpty() ? QString::fromLatin1(read(o.engineBinary)) : runningVersion;
            view->torrents = {{"aa", "/d", false, false}, {"bb", "/d", true, false}};
            const bool changed = view->version != "4.1.5" || read(o.appBinary) != "0.1.0";
            if (newLosesTorrent && changed)
                view->torrents.removeLast();
            if (magnetSettles)
                view->torrents << Torrent{"cc", changed ? "/films" : "/staging", changed, false, !changed};
            if (magnetArrives && changed)
                view->torrents << Torrent{"dd", "/d", false, false, true};
            return true;
        };
        o.get = [this](const QUrl &url) -> Reply {
            ++urlsAsked;
            if (status != 200)
                return {status, {}};
            if (url.path().endsWith("security-advisories"))
                return {200, advisories};
            QJsonArray list;
            for (const QJsonObject &r : releases)
                list << r;
            return {200, QJsonDocument(list).toJson()};
        };
        o.run = [this](const QStringList &command, const QStringList &environment, int) {
            if (command.contains("engine-check"))
                checkEnvironment = environment;
            return ran(command);
        };
    }

    // Where in the commands the first one holding text is, or -1.
    int at(const QString &text) const {
        for (int i = 0; i < commands.size(); ++i)
            if (commands[i].join(' ').contains(text))
                return i;
        return -1;
    }
    bool asked(const QString &word) const {
        return std::any_of(commands.begin(), commands.end(), [&](const QStringList &c) { return c.contains(word); });
    }

    Ran ran(const QStringList &command) {
        commands << command;
        const QString line = command.join(' ');
        if (line.contains("fetch-source.py ")) {
            if (command.contains("--resolve"))
                return {engineCommit.isEmpty() ? 1 : 0, engineCommit.toLatin1() + "\n", {}};
            return {fetchCode, signedBy + "\n", {}};
        }
        if (command.contains("ls-remote"))
            return {gitCode, tags, gitErr};
        if (command.contains("clone")) {
            write(command.last() + "/engine/version.cmake",
                  recipeBytes ? newRecipe + QByteArray(recipeBytes, 'x') : newRecipe);
            write(command.last() + "/engine/build-engine.cmake", "new build");
            write(command.last() + "/engine/fetch-source.py", "new fetcher");
            write(command.last() + "/bin/install-system", "new installer");
            write(command.last() + "/share/system/echo-torrent-engine.service.in", "new unit");
            return {0, {}, {}};
        }
        if (command.contains("checkout"))
            return {0, {}, {}};
        if (command.contains("rev-parse"))
            return {0, head.toLatin1() + "\n", {}};
        if (command.first() == "systemctl") {
            if (command.contains("stop"))
                running = false;
            if (command.contains("start")) {
                if (startFails || (newStartFails && read(o.engineBinary) != "4.1.5")
                    || (newEchoBreaksEngine && read(o.appBinary) != "0.1.0"))
                    return {1, {}, {}};
                running = true;
            }
            return {command.contains("is-active") && !running ? 3 : 0, {}, {}};
        }
        if (command.first() == "nice") {
            if (buildFails)
                return {1, {}, buildError};
            for (const QString &argument : command) {
                // An Echo update's engine says the version it was asked for.
                if (argument.startsWith("-DWORK_DIR="))
                    write(argument.mid(11) + "/echo-torrent-engine",
                          argument.endsWith("work-echo/engine") ? command.filter("-DVERSION=").value(0).mid(10).toLatin1()
                                                                : newVersion.toLatin1());
            }
            const int build = command.indexOf("--build");
            if (build >= 0)
                write(command[build + 1] + "/echo-torrent", newEchoSays.toLatin1());
            return {0, {}, {}};
        }
        if (command.contains("engine-check"))
            return {engineCheckFails ? 1 : 0, {}, "The engine's settings don't tie it to the VPN"};
        // A binary being asked for its version, or smoke tried.
        const QByteArray version = read(command.first());
        if (command.size() == 1)
            write(o.cacheDir + "/work-echo/window.png", "png");
        if (command.contains("status"))
            return {0, "{}", {}};
        return {version.isEmpty() ? 127 : 0, version, {}};
    }

    QString newVersion = "4.1.6";

    Item engineItem() const {
        return {"engine", "4.1.5", "4.1.6", false, {}, commit};
    }
    Item echoItem() const {
        return {"echo", "0.1.0", "0.2.0", false, "https://github.com/someone/echo/releases/tag/v0.2.0", commit};
    }

    QList<Progress> progress;
    bool install(const Item &item) {
        progress.clear();
        return Update::install(o, item, [this](const Progress &p) { progress << p; });
    }
    Progress last() const { return progress.isEmpty() ? Progress() : progress.last(); }
};

// An upstream Echo repository with signed tags, on this machine, with keys made
// for the test; git and ssh-keygen are the real ones.
struct Upstream {
    World w;
    const QString repo = w.dir.filePath("upstream");
    const QStringList plain{"GIT_CONFIG_GLOBAL=/dev/null", "GIT_CONFIG_NOSYSTEM=1", "GIT_AUTHOR_NAME=t",
                            "GIT_AUTHOR_EMAIL=t@example.invalid", "GIT_COMMITTER_NAME=t",
                            "GIT_COMMITTER_EMAIL=t@example.invalid", "LC_ALL=C"};

    Upstream() {
        for (const char *name : {"release", "stranger", "next"})
            runProcess({"ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-C", "test", "-f", key(name)}, plain, 20000);
        QDir().mkpath(repo);
        git({"init", "-q"});
        publish("release");
        w.o.verify = {};
        w.o.releaseKey = pub("release");
        w.o.run = [this](const QStringList &command, const QStringList &environment, int timeoutMs) {
            if (command.first() != "git" && command.first() != "sh")
                return w.ran(command);
            w.commands << command;
            QStringList real = command, added = environment;
            const qsizetype url = real.indexOf(w.o.echoRemote);
            if (url >= 0) { // stands for the GitHub repository
                real[url] = "file://" + repo;
                added << "GIT_ALLOW_PROTOCOL=file";
            }
            return runProcess(real, added, timeoutMs);
        };
    }
    QString key(const QString &name) const { return w.dir.filePath(name + "-key"); }
    QString pub(const QString &name) const { return sshKeyIn(read(key(name) + ".pub")); }
    QByteArray git(const QStringList &arguments) const {
        const Ran ran = runProcess(QStringList{"git", "-C", repo} + arguments, plain, 20000);
        if (ran.code != 0)
            qWarning() << arguments << ran.err;
        return ran.out.trimmed();
    }
    // A release's files, its own key the named one (none: without a key file).
    void publish(const QString &keyName) {
        write(repo + "/engine/version.cmake", newRecipe);
        write(repo + "/engine/build-engine.cmake", "new build");
        write(repo + "/engine/fetch-source.py", "new fetcher");
        write(repo + "/bin/install-system", "new installer");
        write(repo + "/share/system/echo-torrent-engine.service.in", "new unit");
        write(repo + "/share/system/resolv.conf", "nameserver 10.14.0.1\n");
        QFile::remove(repo + "/share/echo-release.pub");
        if (!keyName.isEmpty())
            write(repo + "/share/echo-release.pub", read(key(keyName) + ".pub"));
        git({"add", "-A"});
        git({"commit", "-q", "--allow-empty", "-m", "release"});
    }
    void sign(const QString &tag, const QString &keyName) const {
        git({"-c", "gpg.format=ssh", "-c", "user.signingkey=" + key(keyName), "tag", "-f", "-s", "-m", tag, tag});
    }
    Item item() const {
        Item item = w.echoItem();
        item.commit = QString::fromLatin1(git({"rev-parse", "HEAD"}));
        return item;
    }
};


} // namespace

class UpdaterTests : public QObject {
    Q_OBJECT

private slots:
    void versions() {
        QVERIFY(stableVersion("4.1.10") > stableVersion("4.1.9"));
        QCOMPARE(stableVersion("v1.2.3"), stableVersion("1.2.3"));
        for (const char *bad : {"4.1.6-beta.1", "4.2.0-rc1", "4.1", "nightly", "4.1.6+x", " 4.1.6", "4.1.6\n"})
            QVERIFY2(stableVersion(bad).isNull(), bad);
    }

    void engineReleases_data() {
        QTest::addColumn<QStringList>("tags");
        QTest::addColumn<QString>("offered");
        QTest::newRow("newer") << QStringList{"4.1.5", "4.1.6"} << "4.1.6";
        QTest::newRow("newest of several") << QStringList{"4.1.7", "4.1.6"} << "4.1.7";
        QTest::newRow("same") << QStringList{"4.1.5"} << "";
        QTest::newRow("older only") << QStringList{"4.1.4", "3.00"} << "";
        QTest::newRow("beta tag") << QStringList{"4.2.0-beta.1", "4.1.5"} << "";
    }

    void engineReleases() {
        QFETCH(QStringList, tags);
        QFETCH(QString, offered);
        World w;
        w.releases.clear();
        for (const QString &tag : tags)
            w.releases << release(tag);
        const Found found = check(w.o);
        QCOMPARE(found.engine, Status::Ok);
        QCOMPARE(found.items.size(), offered.isEmpty() ? 0 : 1);
        if (!offered.isEmpty()) {
            QCOMPARE(found.items[0].latest, offered);
            QCOMPARE(found.items[0].current, QString("4.1.5"));
            QCOMPARE(found.items[0].commit, commit);
            QCOMPARE(found.items[0].security, false);
        }
    }

    void betasAndDraftsFlaggedByGitHubNeverCount() {
        World w;
        w.releases = {release("4.2.0", "", true), release("4.3.0", "", false, true)};
        QVERIFY(check(w.o).items.isEmpty());
    }

    void securityFromTheNotesOrAnAdvisory() {
        World w;
        w.releases = {release("4.1.7"), release("4.1.6", "This is a security and bugfix release.")};
        QVERIFY(check(w.o).items[0].security); // said by a release in between
        w.releases = {release("4.1.6")};
        QVERIFY(!check(w.o).items[0].security);
        w.advisories = R"([{"vulnerabilities":[{"patched_versions":"4.1.6"}]}])";
        QVERIFY(check(w.o).items[0].security);
        w.advisories = R"([{"vulnerabilities":[{"patched_versions":"4.1.5"}]}])";
        QVERIFY(!check(w.o).items[0].security); // already has it
    }

    void onlyPlainThingsComeThrough() {
        World w;
        QJsonObject hostile = release("4.1.6", "<img src=x onerror=alert(1)>");
        hostile.insert("html_url", "javascript:alert(1)");
        w.releases = {hostile};
        QCOMPARE(check(w.o).items[0].notesUrl,
                 QString("https://github.com/transmission/transmission/releases/tag/4.1.6"));
    }

    void noNetworkAndRateLimit() {
        World w;
        w.releases = {release("4.1.6")};
        w.tags = commit.toLatin1() + "\trefs/tags/v0.2.0\n";
        QCOMPARE(checkAndRemember(w.o).offered().size(), 2);

        w.clock += 100000;
        w.status = 0;
        w.gitCode = 128;
        w.gitErr = "fatal: Could not resolve host: github.com";
        Memory offline = checkAndRemember(w.o);
        QCOMPARE(offline.engine, Status::Offline);
        QCOMPARE(offline.echo, Status::Offline);
        QCOMPARE(offline.offered().size(), 2);      // what was known stays
        QCOMPARE(offline.checkedAt, qint64(1000000)); // and the next start tries again
        QVERIFY(offline.due(w.clock));

        w.status = 403;
        const Memory limited = checkAndRemember(w.o);
        QCOMPARE(limited.engine, Status::RateLimited);
        QVERIFY(!limited.due(w.clock)); // not asked again today
    }

    void onceADay() {
        Memory m;
        QVERIFY(m.due(5));
        m.checkedAt = 1000000;
        QVERIFY(!m.due(1000000 + 86399));
        QVERIFY(m.due(1000000 + 86400));
        QVERIFY(m.due(10)); // the clock was set back
    }

    void echoTags() {
        World w;
        w.releases = {release("4.1.5")};
        w.o.echoRemote.clear();
        QCOMPARE(check(w.o).echo, Status::NotSetUp);
        QVERIFY(!w.asked("ls-remote"));

        w.o.echoRemote = "git@github.com:someone/echo.git";
        const QByteArray other = QByteArray(40, 'b');
        w.tags = other + "\trefs/tags/v0.3.0-beta\n" + other + "\trefs/tags/v0.2.0\n" + commit.toLatin1()
            + "\trefs/tags/v0.2.0^{}\n" + other + "\trefs/tags/v0.0.9\n";
        const Found found = check(w.o);
        QCOMPARE(found.echo, Status::Ok);
        QCOMPARE(found.items.size(), 1);
        QCOMPARE(found.items[0].latest, QString("0.2.0"));
        QCOMPARE(found.items[0].commit, commit); // the commit, not the tag object
        QCOMPARE(found.items[0].notesUrl, QString("https://github.com/someone/echo/releases/tag/v0.2.0"));

        w.tags = other + "\trefs/tags/v0.1.0\n";
        QVERIFY(check(w.o).items.isEmpty());
    }

    void skipped() {
        World w;
        w.releases = {release("4.1.6")};
        Memory m = checkAndRemember(w.o);
        m.skipped << "engine 4.1.6";
        QVERIFY(m.save(w.o));
        QVERIFY(checkAndRemember(w.o).offered().isEmpty());
        w.releases = {release("4.1.7")};
        QCOMPARE(checkAndRemember(w.o).offered().size(), 1);
    }

    void engineInstalled() {
        World w;
        QVERIFY2(w.install(w.engineItem()), qPrintable(w.last().text));
        QCOMPARE(w.last().phase, Progress::Done);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.6"));
        QCOMPARE(read(w.o.engineBinary + ".previous"), QByteArray("4.1.5"));
        QVERIFY(w.running);
        QVERIFY(!QFileInfo::exists(w.o.cacheDir + "/work-engine"));
    }

    void engineNotRunningStaysStopped() {
        World w;
        w.running = false;
        QVERIFY(w.install(w.engineItem()));
        QVERIFY(!w.running);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.6"));
    }

    void engineRefused_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"no commit", "build fails", "trial fails", "not newer", "can't start now"})
            QTest::newRow(what) << QString(what);
    }

    // Each leaves the running engine alone.
    void engineRefused() {
        QFETCH(QString, what);
        World w;
        Item item = w.engineItem();
        if (what == "no commit")
            item.commit.clear();
        else if (what == "build fails")
            w.buildFails = true;
        else if (what == "trial fails")
            w.trial = "no answer";
        else if (what == "not newer")
            item.latest = "4.1.4";
        else
            w.blocked = "The drive isn't connected";
        QVERIFY(!w.install(item));
        QCOMPARE(w.last().phase, Progress::Failed);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QVERIFY(w.running);
        QVERIFY(!w.asked("stop"));
        QVERIFY(!QFileInfo::exists(w.o.cacheDir + "/work-engine"));
    }

    void rolledBack_data() {
        QTest::addColumn<bool>("startFails");
        QTest::newRow("doesn't start") << true;
        QTest::newRow("loses a torrent") << false;
    }

    void rolledBack() {
        QFETCH(bool, startFails);
        World w;
        w.newStartFails = startFails;
        w.newLosesTorrent = !startFails;
        QVERIFY(!w.install(w.engineItem()));
        QCOMPARE(w.last().phase, Progress::Failed);
        QVERIFY2(w.last().text.contains("old one was put back"), qPrintable(w.last().text));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QVERIFY(w.running);
    }

    void waitsForAFill() {
        World w;
        w.busyFor = 3;
        QVERIFY(w.install(w.engineItem()));
        QCOMPARE(w.busyFor, 0);
        QVERIFY(std::any_of(w.progress.begin(), w.progress.end(), [](const Progress &p) {
            return p.phase == Progress::Waiting && p.text == "Will update when the current job finishes";
        }));
        // Nothing was stopped before the wait was over.
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.6"));
    }

    void waitsForAMoveAndGivesUpInTheEnd() {
        World w;
        w.o.longestWaitMs = 30;
        const auto move = holdForJob(w.o.configDir);
        QVERIFY(move);
        QVERIFY(!w.install(w.engineItem()));
        QVERIFY(!w.asked("stop"));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
    }

    // The address is part of the app: no source or build folder is asked for it.
    void theAddressIsCompiledIn() {
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        const Options real = Options::fromEnvironment();
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QCOMPARE(real.echoRemote, QString("https://github.com/ohmygodjim/echo.git"));
        QVERIFY(allowedRemote(real.echoRemote));
        QVERIFY(!real.recipeDir.startsWith(ECHO_APP_SOURCE_DIR "/engine"));
        QVERIFY(real.systemDir != ECHO_APP_SOURCE_DIR);
    }

    void anEchoUpdateRebuildsTheEngineWhenItsRecipeChanged() {
        World w;
        write(w.o.engineBinary + ".previous", "older");
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        const int built = w.at("work-echo/engine -DJOBS");
        QVERIFY(built >= 0);
        QVERIFY(w.commands[built].contains("-DVERSION=4.1.5"));
        // Stopped for the swap and started under both.
        QVERIFY(w.at("start " + w.o.unit) > built);
        QCOMPARE(read(w.o.engineBinary + ".previous"), QByteArray("4.1.5"));
    }

    void anUnchangedRecipeLeavesTheEngine() {
        World w;
        write(w.o.recipeDir + "/build-engine.cmake", "new build");
        write(w.o.recipeDir + "/fetch-source.py", "new fetcher");
        write(w.o.recipeDir + "/version.cmake", newRecipe);
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        QCOMPARE(w.at("work-echo/engine"), -1);
    }

    // An engine updated on its own is rebuilt as that release, not the older pin.
    void aNewerEngineIsNotPutBackToThePin() {
        World w;
        write(w.o.engineBinary, "4.1.7");
        w.runningVersion = "4.1.7";
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        QVERIFY(w.at("--resolve 4.1.7") >= 0);
        QVERIFY(w.at("-DVERSION=4.1.7") >= 0);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.7"));
    }

    // The commit noted for the installed engine decides, not what its tag says now.
    void aNewerEngineIsRebuiltFromTheNotedCommit() {
        World w;
        const QString noted = QString(40, 'c'), file = QFileInfo(w.o.engineBinary).path() + "/echo-torrent-engine.commit";
        write(w.o.engineBinary, "4.1.7");
        w.runningVersion = "4.1.7";
        write(file, "4.1.7 " + noted.toLatin1() + "\n");
        w.fetchCode = 5; // the server's tag names another
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("tag was moved"), qPrintable(w.last().text));
        QVERIFY(w.at("--release 4.1.7 --commit " + noted) >= 0);
        QCOMPARE(w.at("--resolve"), -1);
        QCOMPARE(w.at("-DWORK_DIR=" + w.o.cacheDir + "/work-echo/engine"), -1);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.7"));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(file), "4.1.7 " + noted.toLatin1() + "\n");
    }

    void aPinThatDisagreesWithTheNoteIsRefused() {
        World w;
        write(QFileInfo(w.o.engineBinary).path() + "/echo-torrent-engine.commit",
              "4.1.5 " + QByteArray(40, 'c') + "\n");
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("tag was moved"), qPrintable(w.last().text));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
    }

    // With nothing noted the server is asked once, and its answer noted.
    void anEngineNeverNotedIsAskedFor() {
        World w;
        write(w.o.engineBinary, "4.1.7");
        w.runningVersion = "4.1.7";
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        QVERIFY(w.at("--resolve 4.1.7") >= 0);
        QCOMPARE(read(QFileInfo(w.o.engineBinary).path() + "/echo-torrent-engine.commit"),
                 "4.1.7 " + commit.toLatin1() + "\n");
    }

    // An install from before the record: the pinned engine gets the pinned commit,
    // at a check as at an update.
    void anOlderInstallIsNotedFromItsRecipe() {
        const QByteArray real = "004527f8d1e96dd853a041fa56a88f699201ed79";
        World w;
        write(w.o.recipeDir + "/version.cmake",
              "set(ENGINE_VERSION \"4.1.5\")\nset(ENGINE_COMMIT \"" + real + "\") # the release tag\n");
        check(w.o);
        QCOMPARE(read(QFileInfo(w.o.engineBinary).path() + "/echo-torrent-engine.commit"), "4.1.5 " + real + "\n");
        QCOMPARE(w.at("--resolve 4.1.5"), -1);
    }

    void aDamagedNoteStopsTheRebuild_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("garbage") << QByteArray("4.1.5 nonsense\n");
        QTest::newRow("twice") << "4.1.5 " + QByteArray(40, 'a') + "\n4.1.5 " + QByteArray(40, 'b') + "\n";
        QTest::newRow("a link") << QByteArray("link");
        QTest::newRow("unreadable") << QByteArray("unreadable");
    }
    void aDamagedNoteStopsTheRebuild() {
        QFETCH(QByteArray, content);
        World w;
        const QString file = QFileInfo(w.o.engineBinary).path() + "/echo-torrent-engine.commit";
        if (content == "link") {
            write(file + ".other", "4.1.5 " + commit.toLatin1() + "\n");
            QVERIFY(QFile::link(file + ".other", file));
        } else {
            write(file, content);
            if (content == "unreadable")
                QVERIFY(QFile::setPermissions(file, QFile::WriteOwner));
        }
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("damaged"), qPrintable(w.last().text));
        QCOMPARE(w.at("--resolve"), -1);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
    }

    void anEngineThatWontBuildChangesNothing() {
        World w;
        w.trial = "no";
        QVERIFY(!w.install(w.echoItem()));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QCOMPARE(read(w.o.recipeDir + "/build-engine.cmake"), QByteArray("# recipe"));
        QCOMPARE(w.at("systemctl"), -1);
    }

    void noMoveDuringTheSwap() {
        World w;
        const auto swap = holdForJob(w.o.configDir, true);
        QVERIFY(swap);
        QVERIFY(!holdForJob(w.o.configDir));
    }

    void echoInstalled() {
        World w;
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        QCOMPARE(w.last().phase, Progress::NeedsRestart);
        QCOMPARE(read(w.o.appBinary), QByteArray("0.2.0"));
        QCOMPARE(read(w.o.appBinary + ".previous"), QByteArray("0.1.0"));
        QCOMPARE(read(w.o.recipeDir + "/version.cmake"), newRecipe);
        // Nothing is ever run in, or against, a working copy: what is checked
        // out is the clone in the cache.
        for (const QStringList &command : std::as_const(w.commands)) {
            for (const char *verb : {"pull", "fetch", "reset"})
                QVERIFY2(!command.contains(verb), qPrintable(command.join(' ')));
            if (command.contains("checkout"))
                QVERIFY(command.value(command.indexOf("-C") + 1).startsWith(w.o.cacheDir));
        }
    }

    void echoRefused_data() {
        QTest::addColumn<QString>("what");
        for (const char *what : {"other commit", "build fails", "wrong version", "no remote"})
            QTest::newRow(what) << QString(what);
    }

    void echoRefused() {
        QFETCH(QString, what);
        World w;
        if (what == "other commit")
            w.head = QString(40, 'f');
        else if (what == "build fails")
            w.buildFails = true;
        else if (what == "wrong version")
            w.newEchoSays = "0.1.0";
        else
            w.o.echoRemote.clear();
        QVERIFY(!w.install(w.echoItem()));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
    }

    void placeAndRollBack() {
        QTemporaryDir dir;
        write(dir.filePath("bin"), "one");
        write(dir.filePath("two"), "two");
        write(dir.filePath("three"), "three");
        QVERIFY(place(dir.filePath("two"), dir.filePath("bin")));
        QVERIFY(place(dir.filePath("three"), dir.filePath("bin")));
        QCOMPARE(read(dir.filePath("bin")), QByteArray("three"));
        QCOMPARE(read(dir.filePath("bin.previous")), QByteArray("two")); // one only
        QVERIFY(rollBack(dir.filePath("bin")));
        QCOMPARE(read(dir.filePath("bin")), QByteArray("two"));
        QVERIFY(!place(dir.filePath("absent"), dir.filePath("bin")));
        QCOMPARE(read(dir.filePath("bin")), QByteArray("two"));
    }

    void singletonStates() {
        World w;
        for (const QString &scenario : Updates::scenarios()) {
            Updates updates(w.o, scenario);
            const QString state = Updates::stateName(updates.state());
            if (scenario == "available" || scenario == "security") {
                QCOMPARE(state, QString("available"));
                QCOMPARE(updates.items().size(), 2);
                QCOMPARE(updates.items()[1].toMap().value("security").toBool(), scenario == "security");
            } else if (scenario == "system") {
                QCOMPARE(state, QString("available"));
                QCOMPARE(updates.items()[0].toMap().value("kind").toString(), QString("system"));
            } else if (scenario == "waiting" || scenario == "ready") {
                QCOMPARE(state, QString("ready"));
                QVERIFY(!updates.progressText().isEmpty());
            } else if (scenario == "current" || scenario == "not-set-up") {
                QCOMPARE(state, QString("idle"));
                QCOMPARE(updates.echoSetUp(), scenario == "current");
            } else {
                QCOMPARE(state, scenario);
            }
        }
        QCOMPARE(w.urlsAsked, 0);
    }

    void singletonChecksInstallsAndSkips() {
        World w;
        w.releases = {release("4.1.6")};
        Updates updates(w.o, {});
        QCOMPARE(updates.state(), Updates::Idle);
        updates.check();
        QCOMPARE(updates.state(), Updates::Checking);
        QTRY_COMPARE(updates.state(), Updates::Available);

        QString launched;
        updates.followMs = 5;
        updates.launch = [&](const QString &kind) { return launched = kind, true; };
        updates.install("echo"); // nothing of that kind
        QVERIFY(launched.isEmpty());
        updates.install("engine");
        QCOMPARE(launched, QString("engine"));
        QCOMPARE(updates.state(), Updates::Building);
        writeProgress(w.o, {Progress::Waiting, "engine", "4.1.6", "Will update when the current job finishes"});
        QTRY_COMPARE(updates.state(), Updates::Ready);
        writeProgress(w.o, {Progress::Done, "engine", "4.1.6", "The engine was updated to 4.1.6"});
        QTRY_COMPARE(updates.state(), Updates::Idle);
        QVERIFY(updates.items().isEmpty());

        updates.check();
        QTRY_COMPARE(updates.state(), Updates::Available);
        updates.skip("engine", "4.1.6");
        QCOMPARE(updates.state(), Updates::Idle);
        QVERIFY(Memory::load(w.o).offered().isEmpty());
    }

    void anInstallThatDiesIsSaid() {
        World w;
        w.releases = {release("4.1.6")};
        Updates updates(w.o, {});
        updates.check();
        QTRY_COMPARE(updates.state(), Updates::Available);
        updates.followMs = 5;
        updates.followGraceMs = 30;
        updates.launch = [](const QString &) { return true; }; // and nothing runs
        updates.install("engine");
        QTRY_COMPARE(updates.state(), Updates::Failed);
        QCOMPARE(updates.progressText(), QString("The update was interrupted"));
    }

    // As the window gets it: through create(), by the module's name.
    void qmlSeesTheSingleton() {
        qputenv("ECHO_APP_UPDATES", "security");
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData("import QtQml\nimport EchoTorrent\nQtObject {\n"
                          "property int count: Updates.items.length\n"
                          "property bool security: Updates.items[1].security\n"
                          "property bool available: Updates.state === Updates.Available }", QUrl());
        const std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QCOMPARE(object->property("count").toInt(), 2);
        QVERIFY(object->property("security").toBool());
        QVERIFY(object->property("available").toBool());
        QVERIFY(QCoreApplication::instance()->findChild<Updates *>()); // made by create()
        qunsetenv("ECHO_APP_UPDATES");
    }

    // The real request: nothing about the user or the machine in it.
    void theRequestSaysNothing() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QByteArray request;
        connect(&server, &QTcpServer::newConnection, this, [&] {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::readyRead, this, [&request, socket] {
                request += socket->readAll();
                if (request.contains("\r\n\r\n")) {
                    socket->write("HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    socket->disconnectFromHost();
                }
            });
        });
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        const Options real = Options::fromEnvironment();
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QCOMPARE(real.get(QUrl(QString("http://127.0.0.1:%1/x").arg(server.serverPort()))).status, 429);
        QStringList names;
        for (const QByteArray &line : request.split('\n').mid(1))
            if (line.contains(':'))
                names << QString::fromLatin1(line.left(line.indexOf(':'))).toLower();
        names.sort();
        QCOMPARE(names, (QStringList{"accept-encoding", "accept-language", "connection", "host", "user-agent"}));
        QVERIFY(request.contains("User-Agent: update-check\r\n"));
        QVERIFY(request.contains("Accept-Language: en\r\n"));
    }

    // The real trying of an engine, on the one just built.
    void theRealEngineIsTried() {
        const QString binary = EngineHealth::binary();
        if (binary.isEmpty())
            QSKIP("Echo's engine isn't built");
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        const Options real = Options::fromEnvironment();
        qunsetenv("ECHO_APP_CONFIG_DIR");
        const Ran said = real.run({binary, "--version"}, {}, 10000);
        const QString version = QString::fromLatin1(said.err).section(' ', 1, 1);
        QCOMPARE(real.tryEngine(binary, version), QString());
        QCOMPARE(real.tryEngine(binary, "9.9.9"), QString("The new engine says it is another version"));
        QVERIFY(!real.tryEngine("/bin/false", version).isEmpty());
    }

    // git itself, on a repository made here: tags read, nothing written to it.
    void realGitTags() {
        QTemporaryDir dir;
        qputenv("ECHO_APP_CONFIG_DIR", dir.filePath("config").toUtf8());
        const Options real = Options::fromEnvironment();
        qunsetenv("ECHO_APP_CONFIG_DIR");
        const QString repo = dir.filePath("repo");
        const auto git = [&](const QStringList &arguments) {
            return real.run(QStringList{"git", "-C", repo, "-c", "user.name=t", "-c", "user.email=t@invalid",
                                        "-c", "commit.gpgsign=false", "-c", "tag.gpgsign=false"} + arguments,
                            {}, 20000);
        };
        QVERIFY(QDir().mkpath(repo));
        QCOMPARE(git({"init", "-q"}).code, 0);
        QCOMPARE(git({"commit", "-q", "--allow-empty", "-m", "one"}).code, 0);
        QCOMPARE(git({"tag", "-a", "-m", "two", "v0.2.0"}).code, 0);
        const QString head = QString::fromLatin1(git({"rev-parse", "HEAD"}).out).trimmed();
        Options o = real;
        o.engineBinary.clear();
        // The GitHub address stands for the repository made here.
        QString upstream = repo;
        o.echoRemote = "https://github.com/someone/echo.git";
        o.run = [&](const QStringList &command, const QStringList &environment, int timeoutMs) {
            QStringList local = command;
            const qsizetype url = local.indexOf(o.echoRemote);
            if (url < 0)
                return real.run(command, environment, timeoutMs);
            local[url] = upstream;
            return real.run(local, environment + QStringList{"GIT_ALLOW_PROTOCOL=file"}, timeoutMs);
        };
        o.echoVersion = "0.1.0";
        const Found found = check(o);
        QCOMPARE(found.echo, Status::Ok);
        QCOMPARE(found.items.size(), 1);
        QCOMPARE(found.items[0].commit, head);
        upstream = dir.filePath("absent");
        QCOMPARE(check(o).echo, Status::Failed);
    }

    // A real upgrade of a running engine, from an older build of it: opt in with
    // ECHO_TEST_OLD_ENGINE, ECHO_TEST_NEW_COMMIT, ECHO_TEST_CACHE and ECHO_TEST_NEW_VERSION,
    // inside a network namespace with a stand-in tunnel
    // (tests/bundle/upgrade.sh).
    void realEngineUpgrade() {
        if (!qEnvironmentVariableIsSet("ECHO_TEST_OLD_ENGINE"))
            QSKIP("tests/bundle/upgrade.sh runs this");
        const QString configDir = qEnvironmentVariable("ECHO_APP_CONFIG_DIR");
        // Without one of its own this would replace the installed engine.
        const QString theirs = QString::fromLocal8Bit(::getpwuid(::getuid())->pw_dir) + "/.config/echo-torrent";
        QVERIFY2(!configDir.isEmpty() && QDir::cleanPath(configDir) != theirs, "needs a config folder of its own");
        const QString version = qEnvironmentVariable("ECHO_TEST_NEW_VERSION");
        Options o = Options::fromEnvironment();
        o.engineBinary = configDir + "/lib/echo-torrent-engine";
        o.recipeDir = qEnvironmentVariable("ECHO_TEST_RECIPE");
        QDir().mkpath(configDir + "/lib");
        QVERIFY(QFile::copy(qEnvironmentVariable("ECHO_TEST_OLD_ENGINE"), o.engineBinary));
        o.startCommand = {o.engineBinary, "-g", configDir + "/engine", "--no-portmap"};
        const auto real = o.run;
        o.run = [real](QStringList command, const QStringList &environment, int timeoutMs) {
            // No network in upgrade.sh's namespace, so the tag and signature
            // go unasked (fetch_test.py has those); the commit comes from the
            // cache the build filled.
            const qsizetype release = command.indexOf("--release");
            if (release >= 0)
                command.remove(release, 2);
            const qsizetype cache = command.indexOf("--cache");
            if (cache >= 0)
                command[cache + 1] = qEnvironmentVariable("ECHO_TEST_CACHE");
            return real(command, environment, timeoutMs);
        };
        const QString old = QString::fromLatin1(o.run({o.engineBinary, "--version"}, {}, 10000).err).section(' ', 1, 1);
        QVERIFY(old != version);

        QCOMPARE(o.run(o.startCommand, {}, 20000).code, 0);
        EngineView before;
        QTRY_VERIFY_WITH_TIMEOUT(o.view(&before), 20000);
        QCOMPARE(before.version, old);
        // Two torrents, one paused and one running.
        const QString peer = QFINDTESTDATA("system/peer.py");
        for (const char *name : {"one", "two"}) {
            QFile file(configDir + "/" + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(100000, name[1]));
            file.close();
            QCOMPARE(o.run({"python3", "-I", peer, "make", file.fileName()}, {}, 20000).code, 0);
            const QString add = QString("{\"filename\":\"%1.torrent\",\"paused\":%2}")
                                    .arg(file.fileName(), name[0] == 'o' ? "true" : "false");
            QCOMPARE(o.run({"python3", "-I", peer, "rpc", configDir + "/rpc.sock", "torrent_add", add}, {}, 20000).code,
                     0);
        }
        QVERIFY(o.view(&before));
        QCOMPARE(before.torrents.size(), 2);

        QStringList said;
        const Item item{"engine", old, version, false, {}, qEnvironmentVariable("ECHO_TEST_NEW_COMMIT")};
        const bool installed = install(o, item, [&](const Progress &p) {
            said << p.text;
            qInfo("%s", qPrintable(p.text));
        });
        QVERIFY2(installed, qPrintable(said.join('\n')));
        EngineView after;
        QVERIFY(o.view(&after));
        QCOMPARE(after.version, version);
        QCOMPARE(after.torrents.size(), 2);
        for (const Torrent &t : std::as_const(before.torrents))
            QVERIFY(std::any_of(after.torrents.begin(), after.torrents.end(), [&](const Torrent &a) {
                return a.hash == t.hash && a.paused == t.paused && a.folder == t.folder;
            }));
        QVERIFY(QFileInfo::exists(o.engineBinary + ".previous"));
        o.run({"pkill", "-TERM", "-f", "^" + o.engineBinary + " "}, {}, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!o.view(&after), 30000);
    }

    // A commit id is not enough for a new release: the tag must still name it
    // and it must be signed. Nothing is built before that.
    void unprovenSourceIsNotBuilt_data() {
        QTest::addColumn<int>("code");
        QTest::addColumn<QString>("said");
        QTest::newRow("unsigned, or signed by someone else") << 2 << "isn't signed by a key Echo accepts";
        QTest::newRow("strange submodule or commit") << 3 << "isn't what the release records";
        QTest::newRow("tag moved") << 5 << "tag was moved";
        QTest::newRow("no network") << 1 << "couldn't be fetched and checked";
        QTest::newRow("didn't finish") << -1 << "couldn't be fetched and checked";
    }
    void unprovenSourceIsNotBuilt() {
        QFETCH(int, code);
        QFETCH(QString, said);
        World w;
        w.fetchCode = code;
        QVERIFY(!w.install(w.engineItem()));
        QVERIFY2(w.last().text.contains(said), qPrintable(w.last().text));
        QCOMPARE(w.at("-DWORK_DIR="), -1);
        QCOMPARE(w.at("systemctl"), -1);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
    }

    void onlyTheCheckedOutSourceIsBuilt() {
        World w;
        QVERIFY(w.install(w.engineItem()));
        const int fetched = w.at("fetch-source.py --release 4.1.6 --commit " + commit);
        const int built = w.at("-DWORK_DIR=");
        QVERIFY(fetched >= 0 && fetched < built);
        const QStringList fetch = w.commands[fetched];
        QVERIFY(w.commands[built].contains("-DSOURCE_DIR=" + fetch.last()));
        QCOMPARE(w.urlsAsked, 0); // no tarball, nothing downloaded beside git
        QVERIFY2(w.last().text.contains("maintainers didn't sign"), qPrintable(w.last().text));
        QVERIFY(w.at("systemctl --user try-restart echo-torrent-prepare.service") > w.at("systemctl --no-ask-password start"));

        World other;
        other.signedBy = "maintainer";
        QVERIFY(other.install(other.engineItem()));
        QVERIFY2(other.last().text.contains("maintainer signed"), qPrintable(other.last().text));
    }

    // The commit is remembered when a version is first seen; a tag that later
    // names another is held to the first.
    void aTagThatMovesLaterIsHeldToTheFirstCommit() {
        World w;
        w.releases = {release("4.1.6")};
        QCOMPARE(checkAndRemember(w.o).offered().value(0).commit, commit);
        w.engineCommit = QString(40, 'b');
        w.clock += 24 * 3600;
        const Memory later = checkAndRemember(w.o);
        QCOMPARE(later.offered().value(0).commit, commit);
        QCOMPARE(Memory::load(w.o).commits.value("engine 4.1.6"), commit);
        w.fetchCode = 5; // which is what fetch-source.py says of that
        QVERIFY(!w.install(later.offered().value(0)));
        QVERIFY(w.at("--release 4.1.6 --commit " + commit) >= 0);
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
    }

    void anEchoTagThatMovesLaterIsRefused() {
        World w;
        w.releases = {release("4.1.5")};
        w.o.echoRemote = "git@github.com:someone/echo.git";
        w.tags = commit.toLatin1() + "\trefs/tags/v0.2.0\n";
        QCOMPARE(checkAndRemember(w.o).offered().value(0).commit, commit);
        const QString moved(40, 'f');
        w.tags = moved.toLatin1() + "\trefs/tags/v0.2.0\n";
        w.clock += 24 * 3600;
        const Memory later = checkAndRemember(w.o);
        QCOMPARE(later.offered().value(0).commit, commit);
        w.head = moved; // what cloning the tag now gives
        QVERIFY(!w.install(later.offered().value(0)));
        QVERIFY2(w.last().text.contains("tag was moved"), qPrintable(w.last().text));
        QCOMPARE(w.at("-DCMAKE_BUILD_TYPE=Release"), -1);
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
    }

    // Looking only offers, once a day; installing takes a call of its own.
    void checkingNeverInstalls() {
        World w;
        w.releases = {release("4.1.6")};
        Updates updates(w.o, {});
        int launched = 0;
        updates.launch = [&](const QString &) { return ++launched, true; };
        updates.checkIfDue();
        QTRY_COMPARE(updates.state(), Updates::Available);
        const int asked = w.urlsAsked;
        updates.checkIfDue();
        QCOMPARE(updates.state(), Updates::Available);
        w.clock += 24 * 3600 - 1;
        updates.checkIfDue();
        QCOMPARE(w.urlsAsked, asked);
        QCOMPARE(launched, 0);
        QCOMPARE(w.at("--release"), -1); // nothing fetched, built or stopped
        QCOMPARE(w.at("systemctl"), -1);
        w.clock += 1;
        updates.checkIfDue();
        QTRY_VERIFY(w.urlsAsked > asked);
        QTRY_COMPARE(updates.state(), Updates::Available);
        QCOMPARE(launched, 0);
    }

    void anOfferCarriesTheTagsCommit() {
        World w;
        w.releases = {release("4.1.6")};
        QCOMPARE(check(w.o).items.value(0).commit, commit);
        w.engineCommit.clear(); // unreadable: nothing is offered that couldn't be held to it
        const Found found = check(w.o);
        QVERIFY(found.items.isEmpty());
        QCOMPARE(found.engine, Status::Failed);
        Item item = w.engineItem();
        item.commit.clear();
        QVERIFY(!w.install(item));
        QCOMPARE(w.at("--release"), -1);
    }

    void remotesWithoutCredentials_data() {
        QTest::addColumn<QString>("given");
        QTest::addColumn<QString>("kept");
        QTest::newRow("token") << "https://dummy-token@github.com/a/b.git" << "https://github.com/a/b.git";
        QTest::newRow("password") << "https://me:dummy-secret@example.org/a/b" << "https://example.org/a/b";
        QTest::newRow("at sign in it") << "HTTP://me:du@mmy@example.org/a" << "HTTP://example.org/a";
        QTest::newRow("ssh keeps the user") << "ssh://git:dummy-secret@example.org/a" << "ssh://git@example.org/a";
        QTest::newRow("scp form") << "git@github.com:a/b.git" << "git@github.com:a/b.git";
        QTest::newRow("path") << "https://example.org/a@b" << "https://example.org/a@b";
        QTest::newRow("folder") << "/home/x/echo.git" << "/home/x/echo.git";
    }
    void remotesWithoutCredentials() {
        QFETCH(QString, given);
        QFETCH(QString, kept);
        QCOMPARE(withoutCredentials(given), kept);
    }

    void aCredentialInTheRemoteGoesNowhere() {
        World w;
        w.o.echoRemote = "https://someone:dummy-secret@github.com/someone/echo.git";
        w.tags = commit.toLatin1() + "\trefs/tags/v0.2.0\n";
        const Memory memory = checkAndRemember(w.o);
        QVERIFY(memory.offered().size() >= 1);
        QVERIFY(w.install(w.echoItem()));
        QVERIFY(w.at("-DECHO_TORRENT_REMOTE=https://github.com/someone/echo.git") >= 0);
        for (const QStringList &command : std::as_const(w.commands))
            QVERIFY2(!command.join(' ').contains("dummy-secret"), "a command carries the credential");
        QVERIFY(!read(w.o.stateDir + "/updates.json").contains("dummy-secret"));
        for (const Progress &p : std::as_const(w.progress))
            QVERIFY(!p.text.contains("dummy-secret"));

        // Not from a failing build's last lines either.
        World failing;
        failing.buildFails = true;
        failing.buildError = "fatal: https://someone:dummy-secret@example.org/x.git refused";
        QVERIFY(!failing.install(failing.echoItem()));
        QVERIFY(failing.last().text.contains("example.org"));
        QVERIFY(!failing.last().text.contains("dummy-secret"));

        // And it is gone as soon as it is read.
        QTemporaryDir dir;
        write(dir.filePath("updates.json"),
              QJsonDocument(QJsonObject{{"echoRemote", "https://someone:dummy-secret@github.com/someone/echo.git"}})
                  .toJson());
        qputenv("ECHO_APP_CONFIG_DIR", dir.path().toUtf8());
        const Options real = Options::fromEnvironment();
        qunsetenv("ECHO_APP_CONFIG_DIR");
        QCOMPARE(real.echoRemote, QString("https://github.com/someone/echo.git"));
    }

    // A step that never ends is stopped with all it started, and the engine in
    // use is left as it was.
    void aHungStepIsStopped_data() {
        QTest::addColumn<QString>("step");
        QTest::addColumn<QString>("said");
        QTest::newRow("fetching") << "fetch-source.py --release" << "Fetching the source took too long";
        QTest::newRow("building") << "-DWORK_DIR=" << "Building the engine took too long";
    }
    void aHungStepIsStopped() {
        QFETCH(QString, step);
        QFETCH(QString, said);
        World w;
        w.o.fetchMs = 700;
        w.o.buildMs = 700;
        const QString child = w.dir.filePath("child");
        w.o.run = [&](const QStringList &command, const QStringList &environment, int timeoutMs) {
            if (!command.join(' ').contains(step))
                return w.ran(command);
            // As a build does: a process that starts another and waits for it.
            return runProcess({"sh", "-c", "sleep 300 & echo $! >\"$0\"; wait", child}, environment, timeoutMs);
        };
        QElapsedTimer taken;
        taken.start();
        QVERIFY(!w.install(w.engineItem()));
        QVERIFY(taken.elapsed() < 20000);
        QVERIFY2(w.last().text.contains(said), qPrintable(w.last().text));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QCOMPARE(w.at("systemctl"), -1);
        const pid_t pid = read(child).trimmed().toInt();
        QVERIFY(pid > 0);
        // Gone, or dead and waiting to be collected.
        const QString stat = "/proc/" + QByteArray::number(pid) + "/stat";
        QTRY_VERIFY2_WITH_TIMEOUT(::kill(pid, 0) != 0 || read(stat).contains(") Z "), read(stat).constData(), 15000);
    }

    void anEchoUpdateRestartsTheEngineAndTheHelper() {
        World w;
        w.busyFor = 3; // a fill: nothing is restarted until it is over
        QVERIFY(w.install(w.echoItem()));
        QCOMPARE(w.busyFor, 0);
        const int stop = w.at("systemctl --no-ask-password stop echo-torrent-engine.service");
        const int start = w.at("systemctl --no-ask-password start echo-torrent-engine.service");
        const int helper = w.at("systemctl --user try-restart echo-torrent-prepare.service");
        QVERIFY(stop >= 0 && start > stop && helper > start);
        QVERIFY(std::any_of(w.progress.begin(), w.progress.end(),
                            [](const Progress &p) { return p.phase == Progress::Waiting; }));
        QCOMPARE(w.last().phase, Progress::NeedsRestart);
    }

    void anEchoUpdateSaysWhenTheEngineStaysDown() {
        World w;
        w.startFails = true;
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("check your torrents"), qPrintable(w.last().text));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
    }

    // ---- never a downgrade, whatever was remembered

    void neverBelowWhatIsInstalledOrRunning_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("installed");
        QTest::addColumn<QString>("running");
        QTest::newRow("Echo updated by hand since") << "echo" << "0.3.0" << "0.1.0";
        QTest::newRow("a newer Echo running") << "echo" << "0.1.0" << "0.3.0";
        QTest::newRow("Echo already there") << "echo" << "0.2.0" << "0.1.0";
        QTest::newRow("engine updated by hand since") << "engine" << "4.1.9" << "";
        QTest::newRow("a newer engine running") << "engine" << "4.1.5" << "4.1.9";
    }
    void neverBelowWhatIsInstalledOrRunning() {
        QFETCH(QString, kind);
        QFETCH(QString, installed);
        QFETCH(QString, running);
        World w;
        if (kind == "echo") {
            write(w.o.appBinary, installed.toLatin1());
            w.o.echoVersion = running;
        } else {
            write(w.o.engineBinary, installed.toLatin1());
            w.runningVersion = running;
        }
        const Item item = kind == "echo" ? w.echoItem() : w.engineItem();
        // Not offered, in the window or on the command line ...
        Memory memory;
        memory.items = {item};
        QVERIFY(offered(w.o, memory).isEmpty());
        QVERIFY(memory.save(w.o));
        Updates updates(w.o, {});
        QTRY_COMPARE(updates.state(), Updates::Idle); // the running engine is asked aside
        QVERIFY(updates.items().isEmpty());
        // ... and refused if asked for all the same.
        QVERIFY(!w.install(item));
        QVERIFY2(w.last().text.contains("newer version"), qPrintable(w.last().text));
        QCOMPARE(w.at("clone"), -1);
        QCOMPARE(w.at("--release"), -1);
        QCOMPARE(read(kind == "echo" ? w.o.appBinary : w.o.engineBinary), installed.toLatin1());
    }

    // ---- the files that need root

    static void installedSystem(World &w, const QString &stamp) {
        write(w.o.systemUnit, "[Unit]");
        write(w.o.systemStamp, stamp.toLatin1() + "\n");
    }

    void oldSystemFilesAreNeverUpToDate() {
        World w;
        QVERIFY(!systemOld(w.o)); // nothing installed, nothing old
        installedSystem(w, systemRevision(w.o.systemDir));
        QVERIFY(!systemOld(w.o));
        installedSystem(w, "0000");
        QVERIFY(systemOld(w.o));
        Memory newer;
        newer.items = {w.engineItem()};
        QCOMPARE(offered(w.o, newer).value(0).kind, QString("system")); // before anything else

        Updates updates(w.o, {});
        QCOMPARE(updates.state(), Updates::Available);
        QVERIFY2(updates.progressText().contains("system files need updating"), qPrintable(updates.progressText()));
        updates.skip("system", "");
        QCOMPARE(updates.items().size(), 1);
        QVERIFY(w.terminals.isEmpty()); // nothing happens without the click
        updates.install("system");
        QVERIFY(w.terminals.isEmpty());
        QVERIFY2(updates.progressText().contains("cmake --install"), qPrintable(updates.progressText()));
        QCOMPARE(w.at("sudo"), -1);
        QCOMPARE(w.at("install-system"), -1);
        // Done in the terminal: the window notices by itself.
        installedSystem(w, systemRevision(w.o.systemDir));
        QTRY_COMPARE_WITH_TIMEOUT(updates.state(), Updates::Idle, 8000);
    }

    void anEchoUpdateWithOtherSystemFilesSaysSo() {
        World w;
        installedSystem(w, systemRevision(w.o.systemDir));
        QVERIFY(w.install(w.echoItem()));
        QCOMPARE(read(w.o.systemDir + "/share/system/echo-torrent-engine.service.in"), QByteArray("new unit"));
        QVERIFY(systemOld(w.o));
        QVERIFY2(w.last().text.contains("Finish update"), qPrintable(w.last().text));
        QCOMPARE(w.at("sudo"), -1);
    }

    // ---- an Echo update that would take the engine down

    void aFailingEngineCheckStopsTheUpdateFirst() {
        World w;
        w.engineCheckFails = true;
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("engine check fails"), qPrintable(w.last().text));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(w.o.recipeDir + "/build-engine.cmake"), QByteArray("# recipe"));
        QCOMPARE(w.at("systemctl"), -1);
    }

    // A freshly built Echo has no engine beside it.
    void theTrialCheckIsToldWhereTheEngineIs() {
        World w;
        QVERIFY(w.install(w.echoItem()));
        QCOMPARE(w.checkEnvironment, (QStringList{"ECHO_APP_ENGINE=" + w.o.engineBinary, "ECHO_APP_TRIAL=1"}));
    }

    void anEngineNeverSetUpIsNotChecked() {
        World w;
        QVERIFY(QFile::remove(w.o.configDir + "/engine/settings.json"));
        w.engineCheckFails = true;
        QVERIFY2(w.install(w.echoItem()), qPrintable(w.last().text));
        QCOMPARE(w.at("engine-check"), -1);
    }

    // The same with the real binary, alone in a folder as a fresh build is.
    void aLoneEchoPassesItsCheckWithTheInstalledEngine() {
        const QString engine = QFileInfo(ECHO_APP_BINARY).path() + "/engine/echo-torrent-engine";
        if (!QFileInfo::exists(engine))
            QSKIP("built without the engine");
        QTemporaryDir dir;
        const QString app = dir.filePath("build/echo-torrent"), config = dir.filePath("config");
        QVERIFY(QDir().mkpath(dir.filePath("build")) && QDir().mkpath(dir.filePath("downloads")));
        QVERIFY(QFile::copy(ECHO_APP_BINARY, app));
        write(config + "/echo-torrent.json",
              QString("{\"downloadDir\":\"%1\",\"mount\":\"\"}").arg(dir.filePath("downloads")).toUtf8());
        write(config + "/engine/settings.json",
              "{\"bind-address-ipv4\":\"10.14.0.2\",\"bind-address-ipv6\":\"2001:db8::1\","
              "\"lpd-enabled\":false,\"port-forwarding-enabled\":false}");
        const QStringList trial{"ECHO_APP_CONFIG_DIR=" + config};
        QVERIFY(Update::runProcess({app, "engine-check"}, trial, 30000).code != 0);
        const QStringList told = trial + QStringList{"ECHO_APP_ENGINE=" + engine};
        // These settings are ones the unit would set right before starting: by
        // hand that is said, and the updater's trial doesn't hold it against the
        // new build. Neither touches the file.
        const QByteArray settings = read(config + "/engine/settings.json");
        const Ran byHand = Update::runProcess({app, "engine-check"}, told, 30000);
        QVERIFY2(byHand.code != 0 && byHand.err.contains("Start Engine"), byHand.err.constData());
        const Ran tried = Update::runProcess({app, "engine-check"}, told + QStringList{"ECHO_APP_TRIAL=1"}, 30000);
        QVERIFY2(tried.code == 0, tried.err.constData());
        QCOMPARE(read(config + "/engine/settings.json"), settings);
    }

    void foldersTheEngineIsShutOutOfAreOfferedToBeAllowed() {
        World w;
        bool shut = true;
        w.o.foldersShut = [&shut] { return shut; };
        QVERIFY(!systemOld(w.o)); // nothing installed
        installedSystem(w, systemRevision(w.o.systemDir));
        QVERIFY(systemOld(w.o));
        QVERIFY(!systemFilesOld(w.o));
        Updates updates(w.o, {});
        QCOMPARE(updates.state(), Updates::Available);
        QCOMPARE(updates.items()[0].toMap().value("latest").toString(), QString("folders"));
        QVERIFY2(updates.progressText().contains("into your folders"), qPrintable(updates.progressText()));
        updates.install("system");
        QVERIFY(w.terminals.isEmpty());
        QVERIFY2(!updates.progressText().contains("cmake --install"), qPrintable(updates.progressText()));
        QVERIFY2(!updates.progressText().contains("Reinstall Echo"), qPrintable(updates.progressText()));
        shut = false; // the installer has run
        QTRY_COMPARE_WITH_TIMEOUT(updates.state(), Updates::Idle, 8000);
    }

    void packagedOldSystemFilesSayReinstallWithoutTerminal() {
        World w;
        w.o.packageUpdate = "paru -Syu echo-torrent";
        installedSystem(w, "0000");
        QVERIFY(systemOld(w.o));
        QVERIFY(systemFilesOld(w.o));
        Updates updates(w.o, {});
        QCOMPARE(updates.state(), Updates::Available);
        QCOMPARE(updates.items()[0].toMap().value("latest").toString(), QString());
        updates.install("system");
        QVERIFY(w.terminals.isEmpty());
        QVERIFY2(updates.progressText().contains("Reinstall Echo"), qPrintable(updates.progressText()));
        QVERIFY2(updates.progressText().contains("paru -Syu echo-torrent"), qPrintable(updates.progressText()));
    }

    static void everythingOld(const World &w) {
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(w.o.recipeDir + "/build-engine.cmake"), QByteArray("# recipe"));
        QCOMPARE(read(w.o.recipeDir + "/fetch-source.py"), QByteArray("# fetcher"));
        QVERIFY(!QFileInfo::exists(w.o.recipeDir + "/version.cmake"));
        QCOMPARE(read(w.o.systemDir + "/bin/install-system"), QByteArray("old installer"));
        QCOMPARE(read(w.o.systemDir + "/share/system/echo-torrent-engine.service.in"), QByteArray("old unit"));
    }
    static void everythingNew(const World &w) {
        QCOMPARE(read(w.o.appBinary), QByteArray("0.2.0"));
        QCOMPARE(read(w.o.recipeDir + "/build-engine.cmake"), QByteArray("new build"));
        QCOMPARE(read(w.o.recipeDir + "/version.cmake"), newRecipe);
        QCOMPARE(read(w.o.systemDir + "/share/system/echo-torrent-engine.service.in"), QByteArray("new unit"));
    }

    void aRestartThatFailsPutsEverythingBack() {
        World w;
        w.newEchoBreaksEngine = true;
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.contains("put back and restarted"), qPrintable(w.last().text));
        everythingOld(w);
        QVERIFY(w.running);
        QVERIFY(!QFileInfo::exists(w.o.stateDir + "/swap.json"));
    }

    void aFullDiskChangesNothing() {
        World w;
        w.recipeBytes = 1 << 20;
        struct rlimit before;
        QCOMPARE(::getrlimit(RLIMIT_FSIZE, &before), 0);
        const auto handler = ::signal(SIGXFSZ, SIG_IGN); // the write fails instead
        const struct rlimit small{1 << 18, before.rlim_max};
        // The new recipe is written by the fake clone before the limit bites.
        const auto real = w.o.run;
        w.o.run = [&](const QStringList &command, const QStringList &environment, int timeoutMs) {
            const Ran ran = real(command, environment, timeoutMs);
            if (command.contains("engine-check"))
                ::setrlimit(RLIMIT_FSIZE, &small);
            return ran;
        };
        const bool installed = w.install(w.echoItem());
        ::setrlimit(RLIMIT_FSIZE, &before);
        ::signal(SIGXFSZ, handler);
        QVERIFY(!installed);
        QVERIFY2(w.last().text.contains("disk full"), qPrintable(w.last().text));
        everythingOld(w);
        QCOMPARE(w.at("systemctl"), -1);
        for (const QString &left : {w.o.recipeDir + ".new", w.o.systemDir + ".new"})
            QVERIFY2(!QFileInfo::exists(left), qPrintable(left));
    }

    // ---- torrents that come and change during a restart

    void aMagnetDuringTheRestartIsNoFailure_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("settles");
        for (const char *kind : {"engine", "echo"}) {
            QTest::addRow("%s, added meanwhile", kind) << kind << false;
            QTest::addRow("%s, got its file list", kind) << kind << true;
        }
    }
    void aMagnetDuringTheRestartIsNoFailure() {
        QFETCH(QString, kind);
        QFETCH(bool, settles);
        World w;
        w.magnetArrives = !settles;
        w.magnetSettles = settles;
        QVERIFY2(w.install(kind == "echo" ? w.echoItem() : w.engineItem()), qPrintable(w.last().text));
    }

    // ---- cut off part way

    // Installs in a child that is killed with SIGKILL at its nth step outside
    // its own memory (before and after each command and look at the engine).
    // False once the child gets through, with fewer steps than that.
    static bool killedAt(World &w, const std::function<void()> &job, int nth) {
        const QString state = w.dir.filePath("running");
        write(state, w.running ? "1" : "0");
        const pid_t child = ::fork();
        if (child == 0) {
            int steps = 0;
            const auto step = [&] {
                if (++steps == nth) {
                    write(state, w.running ? "1" : "0");
                    ::raise(SIGKILL);
                }
            };
            const auto run = w.o.run;
            const auto view = w.o.view;
            w.o.run = [&](const QStringList &command, const QStringList &environment, int timeoutMs) {
                step();
                const Ran ran = run(command, environment, timeoutMs);
                step();
                return ran;
            };
            w.o.view = [&](EngineView *seen) {
                step();
                return view(seen);
            };
            job();
            write(state, w.running ? "1" : "0");
            ::_exit(0);
        }
        int status = 0;
        ::waitpid(child, &status, 0);
        w.running = read(state) == "1";
        return WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
    }

    void killedAtAnyStep_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<bool>("broken");
        for (const char *kind : {"engine", "echo"}) {
            QTest::addRow("%s, a good one", kind) << kind << false;
            QTest::addRow("%s, one that won't start", kind) << kind << true;
        }
    }
    void killedAtAnyStep() {
        QFETCH(QString, kind);
        QFETCH(bool, broken);
        const bool echo = kind == "echo";
        int kills = 0, recoveryKills = 0;
        for (int nth = 1; nth < 200; ++nth) {
            // The recovery is killed too, at each of its own steps in turn.
            for (int again = 1; again < 100; ++again) {
                World w;
                w.newStartFails = broken && !echo;
                w.newEchoBreaksEngine = broken && echo;
                const Item item = echo ? w.echoItem() : w.engineItem();
                if (!killedAt(w, [&] { w.install(item); }, nth))
                    goto done;
                const bool twice = killedAt(w, [&] { recover(w.o, [](const Progress &) {}); }, again);
                QVERIFY(recover(w.o, [](const Progress &) {}) || !interrupted(w.o));
                const QByteArray where = "killed at " + QByteArray::number(nth) + ", recovery at "
                    + QByteArray::number(again);
                QVERIFY2(!QFileInfo::exists(w.o.stateDir + "/swap.json"), where.constData());
                QVERIFY2(w.running, where.constData());
                const QByteArray engine = read(w.o.engineBinary), app = read(w.o.appBinary);
                if (!echo) {
                    QVERIFY2(engine == "4.1.5" || (!broken && engine == "4.1.6"), where.constData());
                } else if (app == "0.1.0") {
                    everythingOld(w);
                } else {
                    QVERIFY2(!broken, where.constData());
                    everythingNew(w);
                }
                if (QTest::currentTestFailed())
                    return;
                ++kills;
                if (!twice)
                    break;
                ++recoveryKills;
            }
        }
    done:
        qInfo("%d runs, %d of them with the recovery killed as well", kills, recoveryKills);
        QVERIFY(kills > 10 && recoveryKills > 0);
    }

    // ---- two at once

    void aSecondInstallLeavesTheFirstAlone() {
        World w;
        w.releases = {release("4.1.6")};
        Updates updates(w.o, {});
        updates.check();
        QTRY_COMPARE(updates.state(), Updates::Available);
        int launched = 0;
        updates.followMs = 5;
        updates.followGraceMs = 30;
        updates.launch = [&](const QString &) { return ++launched, true; };

        // Another process holds the job, as the installer does.
        QDir().mkpath(w.o.stateDir);
        const int fd = ::open(QFile::encodeName(w.o.stateDir + "/update.lock").constData(), O_RDWR | O_CREAT, 0600);
        QVERIFY(fd >= 0 && ::flock(fd, LOCK_EX) == 0);
        writeProgress(w.o, {Progress::Building, "echo", "0.2.0", "Building Echo"});
        const QByteArray theirs = read(w.o.stateDir + "/update-job.json");

        updates.install("engine");
        QCOMPARE(launched, 0);
        QVERIFY(!w.install(w.engineItem()));
        QVERIFY(w.progress.isEmpty());
        QCOMPARE(read(w.o.stateDir + "/update-job.json"), theirs);
        QTRY_COMPARE(updates.progressText(), QString("Building Echo")); // theirs is followed
        QCOMPARE(updates.state(), Updates::Building);
        // It ends without a last word: the window doesn't stay "Building".
        ::close(fd);
        QTRY_COMPARE(updates.state(), Updates::Failed);
    }

    void buildOutputIsPlainWords() {
        World w;
        w.buildFails = true;
        w.buildError = "\x1b[31merror:\x1b[0m <img src=x>\x07 broke";
        QVERIFY(!w.install(w.echoItem()));
        QVERIFY2(w.last().text.endsWith("error: <img src=x> broke"), qPrintable(w.last().text));
    }

    // ---- only releases signed with Echo's key

    void onlySignedReleasesAreBuilt_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("said"); // empty: it installs
        QTest::newRow("signed") << "signed" << "";
        QTest::newRow("unsigned tag") << "unsigned" << "isn't signed";
        QTest::newRow("bare tag") << "bare" << "isn't signed";
        QTest::newRow("another key") << "stranger" << "release key";
        QTest::newRow("an older release's tag under a new name") << "renamed" << "another release";
        QTest::newRow("tag moved since it was offered") << "moved" << "moved";
        QTest::newRow("new key, signed by the old one") << "rotated" << "";
        QTest::newRow("new key, signed by a stranger") << "stolen" << "release key";
        QTest::newRow("no key of its own") << "keyless" << "no release key";
    }
    void onlySignedReleasesAreBuilt() {
        QFETCH(QString, how);
        QFETCH(QString, said);
        Upstream u;
        if (how == "rotated" || how == "stolen")
            u.publish("next");
        if (how == "keyless")
            u.publish("");
        if (how == "unsigned") {
            u.git({"tag", "-a", "-m", "v0.2.0", "v0.2.0"});
        } else if (how == "bare") {
            u.git({"tag", "v0.2.0"});
        } else if (how == "stranger") {
            u.sign("v0.2.0", "stranger");
        } else if (how == "stolen") {
            u.sign("v0.2.0", "next");
        } else if (how == "renamed") {
            u.sign("v0.1.5", "release");
            u.git({"update-ref", "refs/tags/v0.2.0", "refs/tags/v0.1.5"});
        } else {
            u.sign("v0.2.0", "release");
        }
        const Item offeredItem = u.item();
        if (how == "moved") {
            u.publish("release");
            u.sign("v0.2.0", "release"); // properly signed, but not what was seen
        }
        const bool installed = u.w.install(offeredItem);
        QCOMPARE(installed, said.isEmpty());
        if (installed) {
            QCOMPARE(read(u.w.o.appBinary), QByteArray("0.2.0"));
            QCOMPARE(read(u.w.o.systemDir + "/share/system/echo-torrent-engine.service.in"), QByteArray("new unit"));
            // Built to remember which key it was verified with.
            QVERIFY(u.w.at("-DECHO_TORRENT_SIGNED_BY=" + u.pub("release")) >= 0);
            return;
        }
        QVERIFY2(u.w.last().text.contains(said), qPrintable(u.w.last().text));
        QCOMPARE(u.w.at("cmake"), -1);    // nothing built
        QCOMPARE(u.w.at("--force"), -1); // nor even written out
        QCOMPARE(read(u.w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(u.w.o.systemDir + "/bin/install-system"), QByteArray("old installer"));
    }

    void systemFilesAreCheckedAgainBeforeRoot_data() {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("said"); // empty: they pass
        QTest::newRow("as downloaded") << "" << "";
        QTest::newRow("unit altered") << "unit" << "changed after";
        QTest::newRow("installer altered") << "installer" << "changed after";
        QTest::newRow("a file added") << "added" << "changed after";
        QTest::newRow("proof altered") << "proof" << "missing or damaged";
        QTest::newRow("proof gone") << "gone" << "missing or damaged";
        QTest::newRow("another release's") << "version" << "missing or damaged";
        QTest::newRow("another signer") << "signer" << "missing or damaged";
    }
    void systemFilesAreCheckedAgainBeforeRoot() {
        QFETCH(QString, how);
        QFETCH(QString, said);
        Upstream u;
        u.sign("v0.2.0", "release");
        QVERIFY2(u.w.install(u.item()), qPrintable(u.w.last().text));
        Options o = u.w.o; // as the new Echo sees it
        o.run = [](const QStringList &command, const QStringList &environment, int timeoutMs) {
            return runProcess(command, environment, timeoutMs);
        };
        o.signedBy = u.pub("release");
        o.echoVersion = "0.2.0";
        if (how == "unit")
            write(o.systemDir + "/share/system/echo-torrent-engine.service.in", "[Service]\nExecStart=/tmp/x");
        if (how == "installer")
            QSKIP("bin/install-system was retired in Echo 1.0");
        if (how == "added")
            write(o.systemDir + "/share/system/extra", "x");
        if (how == "proof")
            write(o.systemDir + "/proof/commit", read(o.systemDir + "/proof/commit") + "x");
        if (how == "gone")
            QVERIFY(QFile::remove(o.systemDir + "/proof/tag"));
        if (how == "version")
            o.echoVersion = "0.3.0";
        if (how == "signer")
            o.signedBy = u.pub("stranger");
        QTemporaryDir out;
        const QString problem = verifiedSystemFiles(o, out.path());
        if (!said.isEmpty()) {
            QVERIFY2(problem.contains(said), qPrintable(problem));
            return;
        }
        QCOMPARE(problem, QString());
        QCOMPARE(read(out.filePath("share/system/echo-torrent-engine.service.in")), QByteArray("new unit"));
    }

    void onlyHttpsAndSshRemotes_data() {
        QTest::addColumn<QString>("remote");
        QTest::addColumn<bool>("allowed");
        QTest::newRow("https") << "https://github.com/a/b.git" << true;
        QTest::newRow("ssh") << "ssh://git@github.com/a/b.git" << true;
        QTest::newRow("scp style") << "git@github.com:a/b.git" << true;
        QTest::newRow("http") << "http://github.com/a/b.git" << false;
        QTest::newRow("git") << "git://github.com/a/b.git" << false;
        QTest::newRow("file") << "file:///tmp/b" << false;
        QTest::newRow("path") << "/tmp/b" << false;
        QTest::newRow("command") << "ext::sh -c id" << false;
    }
    void onlyHttpsAndSshRemotes() {
        QFETCH(QString, remote);
        QFETCH(bool, allowed);
        QCOMPARE(allowedRemote(remote), allowed);
        World w;
        w.o.echoRemote = remote;
        QCOMPARE(w.install(w.echoItem()), allowed);
        if (!allowed) {
            QVERIFY2(w.last().text.contains("https or ssh"), qPrintable(w.last().text));
            check(w.o);
            QVERIFY(!w.asked("ls-remote"));
            QVERIFY(!w.asked("clone"));
        }
    }

    // bin/release signs what installed copies accept, or nothing.
    void theReleaseScriptSignsAndChecks() {
        Upstream u;
        const QString script = QFINDTESTDATA("../bin/release");
        QDir().mkpath(u.repo + "/bin");
        QVERIFY(QFile::copy(script, u.repo + "/bin/release"));
        write(u.repo + "/src/main.cpp", "app.setApplicationVersion(\"0.2.0\");\n");
        u.git({"add", "-A"});
        u.git({"commit", "-q", "-m", "the script"});
        u.git({"config", "user.name", "t"});
        u.git({"config", "user.email", "t@example.invalid"});
        const auto release = [&](const QString &version, const QString &keyName) {
            return runProcess({u.repo + "/bin/release", version, "--key", u.key(keyName)}, u.plain, 30000);
        };
        QVERIFY(release("0.2.0", "stranger").code != 0); // not the pinned key
        QVERIFY(release("0.3.0", "release").code != 0);  // the source says 0.2.0
        QCOMPARE(u.git({"tag", "--list"}), QByteArray());
        const Ran made = release("0.2.0", "release");
        QVERIFY2(made.code == 0, made.err.constData());
        QVERIFY(made.out.contains("Nothing was pushed"));
        QVERIFY2(u.w.install(u.item()), qPrintable(u.w.last().text));
    }

    // ---- a packaged copy

    void aPackagedCopyNeverInstalls_data() {
        QTest::addColumn<QString>("kind");
        QTest::newRow("echo") << "echo";
        QTest::newRow("engine") << "engine";
    }
    void aPackagedCopyNeverInstalls() {
        QFETCH(QString, kind);
        World w;
        w.o.packageUpdate = "paru -Syu echo-torrent";
        const Item item = kind == "echo" ? w.echoItem() : Item{"engine", "4.1.5", "4.1.6", false, {}, commit};
        QVERIFY(!w.install(item));
        QVERIFY2(w.last().text.contains("paru -Syu echo-torrent"), qPrintable(w.last().text));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QCOMPARE(read(w.o.engineBinary), QByteArray("4.1.5"));
        QVERIFY(w.commands.isEmpty()); // nothing fetched, built or stopped
    }

    void aPackagedCopyOnlySaysHowToUpdate() {
        World w;
        w.o.packageUpdate = "paru -Syu echo-torrent";
        w.tags = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\trefs/tags/v0.2.0\n";
        const Memory memory = checkAndRemember(w.o);
        QCOMPARE(memory.offered().size(), 1);
        Updates updates(w.o, {});
        bool launched = false;
        updates.launch = [&](const QString &) { return launched = true; };
        QVERIFY(updates.packaged());
        updates.install("echo");
        QCOMPARE(updates.state(), Updates::Ready);
        QVERIFY2(updates.progressText().contains("paru -Syu echo-torrent"), qPrintable(updates.progressText()));
        QVERIFY(!launched);
        QCOMPARE(w.at("clone"), -1);
    }

    // A record a source install left behind is not a packaged copy's to act on.
    void aPackagedCopyRecoversNothing() {
        World w;
        w.o.packageUpdate = "paru -Syu echo-torrent";
        write(w.o.stateDir + "/swap.json", "{\"kind\": \"echo\", \"from\": \"0.0.9\", \"version\": \"0.1.0\"}");
        write(w.o.appBinary + ".previous", "0.0.9");
        QVERIFY(!interrupted(w.o));
        QVERIFY(recover(w.o, [](const Progress &) {}));
        QCOMPARE(read(w.o.appBinary), QByteArray("0.1.0"));
        QVERIFY(w.commands.isEmpty());
    }

    // After the package manager replaced the files under a running engine.
    void anEngineOlderThanItsFilesIsOfferedARestart() {
        World w;
        w.o.socketFile = w.dir.filePath("run/rpc.sock");
        write(w.o.socketFile, "");
        const auto startedAt = [&](int secondsFromNow) {
            QFile socket(w.o.socketFile);
            QVERIFY(socket.open(QIODevice::ReadWrite));
            QVERIFY(socket.setFileTime(QDateTime::currentDateTime().addSecs(secondsFromNow),
                                       QFileDevice::FileModificationTime));
        };
        startedAt(-3600);
        QVERIFY(!engineStale(w.o)); // built from source: its updater restarts it
        w.o.packageUpdate = "paru -Syu echo-torrent";
        QVERIFY(engineStale(w.o));
        const QList<Item> items = offered(w.o, {});
        QCOMPARE(items.size(), 1);
        QCOMPARE(items[0].kind, QString("system"));
        QCOMPARE(items[0].latest, QString("restart"));
        Updates updates(w.o, {});
        QCOMPARE(updates.state(), Updates::Available);
        updates.install("system");
        QCOMPARE(w.terminals.size(), 1);
        QCOMPARE(w.terminals[0], (QStringList{w.o.appBinary, "update", "--finish"}));
        QVERIFY2(!updates.progressText().contains("Reinstall Echo"), qPrintable(updates.progressText()));
        w.o.terminal = [](const QStringList &) { return false; };
        Updates noTerminal(w.o, {});
        noTerminal.install("system");
        QVERIFY2(noTerminal.progressText().contains("update --finish"), qPrintable(noTerminal.progressText()));
        QVERIFY2(!noTerminal.progressText().contains("choose Finish update"), qPrintable(noTerminal.progressText()));
        startedAt(3600);
        QVERIFY(!engineStale(w.o));
        QVERIFY(QFile::remove(w.o.socketFile));
        QVERIFY(!engineStale(w.o)); // not running
    }

    void packagedSystemFilesMustBeTheOwnersAlone() {
        World w;
        const auto plain = [](const QString &path, bool folder) {
            QFile::Permissions mode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
            if (folder)
                mode |= QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;
            return QFile::setPermissions(path, mode);
        };
        for (const char *folder : {"", "/share", "/share/system"})
            QVERIFY(plain(w.o.systemDir + folder, true));
        const QString unit = w.o.systemDir + "/share/system/echo-torrent-engine.service.in";
        QVERIFY(plain(unit, false));
        w.o.packageOwner = ::getuid();
        QCOMPARE(packagedSystemFiles(w.o), QString());
        w.o.packageOwner = ::getuid() + 1; // somebody else's
        QVERIFY(!packagedSystemFiles(w.o).isEmpty());
        w.o.packageOwner = ::getuid();
        QVERIFY(QFile::setPermissions(unit, QFile::ReadOwner | QFile::WriteOwner | QFile::WriteOther));
        QVERIFY(!packagedSystemFiles(w.o).isEmpty());
    }

    void startUpCheckCanBeSwitchedOff() {
        World w;
        Updates updates(w.o, {});
        updates.setEnabled(false);
        updates.checkIfDue();
        QCOMPARE(w.urlsAsked, 0);
        QVERIFY(!w.o.enabled());
        updates.check(); // by hand it still looks
        QTRY_VERIFY(w.urlsAsked > 0);
    }

    void finishRestartsStaleEngineWhenOnlyFoldersAreShut() {
        World w;
        w.o.packageUpdate = "paru -Syu echo-torrent";
        installedSystem(w, systemRevision(w.o.systemDir));
        w.o.foldersShut = [] { return true; };
        w.o.socketFile = w.dir.filePath("run/rpc.sock");
        write(w.o.socketFile, "");
        QFile socket(w.o.socketFile);
        QVERIFY(socket.open(QIODevice::ReadWrite));
        QVERIFY(socket.setFileTime(QDateTime::currentDateTime().addSecs(-3600), QFileDevice::FileModificationTime));
        socket.close();

        QVERIFY(!systemFilesOld(w.o));
        QVERIFY(systemOld(w.o));
        QVERIFY(engineStale(w.o));

        QString outText;
        QString errText;
        QTextStream out(&outText);
        QTextStream err(&errText);
        const int code = finish(w.o, out, err);
        QCOMPARE(code, 0);
        QVERIFY2(outText.contains("restarted"), qPrintable(outText));
        QVERIFY2(!errText.contains("Reinstall Echo"), qPrintable(errText));
        QVERIFY(w.asked("stop"));
        QVERIFY(w.asked("start"));
    }
};

QTEST_GUILESS_MAIN(UpdaterTests)
#include "updater_tests.moc"
