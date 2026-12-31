#include "updater.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJSEngine>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QThread>

#include <algorithm>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <sys/file.h>
#include <unistd.h>

#include "health.h"
#include "offthread.h"
#include "prepare.h"
#include "rpcclient.h"
#include "rpcoptions.h"
#include "translator.h"

#ifndef ECHO_UPDATE_REMOTE
#define ECHO_UPDATE_REMOTE ""
#endif
#ifndef ECHO_PACKAGE_UPDATE
#define ECHO_PACKAGE_UPDATE ""
#endif

namespace {

struct Words {
    Q_DECLARE_TR_FUNCTIONS(Updates)
};

const QString engineRepo = "transmission/transmission";

QJsonObject readJson(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.read(1 << 20)).object() : QJsonObject();
}

bool writeJson(const QString &path, const QJsonObject &object) {
    QDir().mkpath(QFileInfo(path).path());
    QSaveFile file(path);
    const QByteArray json = QJsonDocument(object).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.commit();
}

std::shared_ptr<void> lockFile(const QString &path, int operation) {
    QDir().mkpath(QFileInfo(path).path());
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0)
        return {};
    if (::flock(fd, operation | LOCK_NB) != 0) {
        ::close(fd);
        return {};
    }
    return std::shared_ptr<void>(reinterpret_cast<void *>(1), [fd](void *) { ::close(fd); });
}

QString versionIn(const QByteArray &text) {
    static const QRegularExpression pattern("(?<![\\d.])(\\d+\\.\\d+\\.\\d+)(?![\\d.])");
    return pattern.match(QString::fromLatin1(text)).captured(1);
}

// ---- The check ---------------------------------------------------------------

bool saysSecurity(const QString &text) {
    static const QRegularExpression pattern(
        "CVE-\\d{4}-|GHSA-[0-9a-z]{4}-|\\bsecurity\\s+(and\\s+bug\\s*fix\\s+)?(release|fix|fixes|update|vulnerabilit)"
        "|^#+\\s*security\\b",
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
    return pattern.match(text).hasMatch();
}

Update::Status statusOf(const Update::Reply &reply) {
    if (reply.status == 200)
        return Update::Status::Ok;
    if (reply.status == 0)
        return Update::Status::Offline;
    if (reply.status == 403 || reply.status == 429)
        return Update::Status::RateLimited;
    return Update::Status::Failed;
}

void checkEngine(const Update::Options &o, const QString &current, Update::Found *found) {
    const Update::Reply reply = o.get(QUrl("https://api.github.com/repos/" + engineRepo + "/releases?per_page=30"));
    found->engine = statusOf(reply);
    if (found->engine != Update::Status::Ok)
        return;
    const QJsonDocument document = QJsonDocument::fromJson(reply.body);
    if (!document.isArray()) {
        found->engine = Update::Status::Failed;
        return;
    }
    const QVersionNumber now = Update::stableVersion(current);
    QVersionNumber newest = now;
    Update::Item item;
    bool security = false;
    for (const QJsonValue &value : document.array()) {
        const QJsonObject release = value.toObject();
        if (release.value("draft").toBool(true) || release.value("prerelease").toBool(true))
            continue;
        const QString tag = release.value("tag_name").toString();
        const QVersionNumber version = Update::stableVersion(tag);
        if (version.isNull() || version <= now)
            continue;
        security = security || saysSecurity(release.value("name").toString() + "\n" + release.value("body").toString());
        if (version <= newest)
            continue;
        newest = version;
        item = {};
        item.kind = "engine";
        item.current = current;
        item.latest = version.toString();
        item.notesUrl = "https://github.com/" + engineRepo + "/releases/tag/" + item.latest;
    }
    if (item.latest.isEmpty())
        return;
    // An advisory fixed in a version between this one and the newest says so
    // too. Without an answer, the release notes alone decide.
    if (!security) {
        const Update::Reply advisories =
            o.get(QUrl("https://api.github.com/repos/" + engineRepo + "/security-advisories?per_page=50"));
        for (const QJsonValue &advisory : QJsonDocument::fromJson(advisories.body).array()) {
            for (const QJsonValue &affected : advisory.toObject().value("vulnerabilities").toArray()) {
                const QVersionNumber patched = Update::stableVersion(
                    versionIn(affected.toObject().value("patched_versions").toString().toLatin1()));
                security = security || (!patched.isNull() && patched > now && patched <= newest);
            }
        }
    }
    item.security = security;
    // Kept with the offer: a tag moved afterwards is refused.
    const Update::Ran resolved =
        o.run({"python3", "-I", o.recipeDir + "/fetch-source.py", "--resolve", item.latest}, {}, 90000);
    item.commit = resolved.code == 0 ? QString::fromLatin1(resolved.out).trimmed() : QString();
    if (item.commit.isEmpty()) {
        found->engine = Update::Status::Failed;
        return;
    }
    found->items << item;
}

// For the one step that asks for a password: where its question can be read.
bool openTerminal(const QStringList &command) {
    const QString omarchy = QStandardPaths::findExecutable("omarchy-launch-floating-terminal-with-presentation");
    if (!omarchy.isEmpty()) { // it takes a shell command line
        QStringList words;
        for (QString word : command)
            words << "'" + word.replace("'", "'\\''") + "'";
        return QProcess::startDetached(omarchy, {words.join(' ')});
    }
    const QString terminal = QStandardPaths::findExecutable("xdg-terminal-exec");
    return !terminal.isEmpty() && QProcess::startDetached(terminal, command);
}

QStringList gitEnvironment() {
    // The user's own credential helper and keys, and never a question.
    return {"GIT_TERMINAL_PROMPT=0", "GIT_ASKPASS=", "SSH_ASKPASS=", "SSH_ASKPASS_REQUIRE=never",
            "GIT_SSH_COMMAND=ssh -oBatchMode=yes -oConnectTimeout=10", "GCM_INTERACTIVE=never", "LC_ALL=C"};
}

// git on a remote: no password window from a configured askpass either, and no
// transport that runs a command.
QStringList git(const QStringList &arguments) {
    return QStringList{"git", "-c", "core.askPass=", "-c", "protocol.ext.allow=never"} + arguments;
}

// Echo's own repository: nothing but https and ssh, redirects and rewrites
// included.
QStringList echoEnvironment() {
    return gitEnvironment() + QStringList{"GIT_ALLOW_PROTOCOL=https:ssh"};
}

QString githubPage(const QString &remote) {
    static const QRegularExpression pattern(
        "^(?:https://(?:[^@/]+@)?github\\.com/|git@github\\.com:|ssh://git@github\\.com/)"
        "([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+?)(?:\\.git)?/?$");
    const auto match = pattern.match(remote);
    return match.hasMatch() ? "https://github.com/" + match.captured(1) : QString();
}

QVersionNumber versionHere(const Update::Options &o, const QString &kind, bool askRunning = true);

void checkEcho(const Update::Options &o, Update::Found *found) {
    if (o.echoRemote.isEmpty()) {
        found->echo = Update::Status::NotSetUp;
        return;
    }
    if (!Update::allowedRemote(o.echoRemote)) {
        found->echo = Update::Status::Failed;
        return;
    }
    const Update::Ran ran = o.run(git({"ls-remote", "--tags", "--", Update::withoutCredentials(o.echoRemote)}),
                                  echoEnvironment(), 30000);
    if (ran.code != 0) {
        static const QRegularExpression offline(
            "Could not resolve|Couldn't resolve|timed out|Network is unreachable|Failed to connect|Connection refused");
        found->echo = ran.code < 0 || offline.match(QString::fromUtf8(ran.err)).hasMatch() ? Update::Status::Offline
                                                                                           : Update::Status::Failed;
        return;
    }
    found->echo = Update::Status::Ok;
    QHash<QString, QString> commits; // by tag; an annotated tag's "^{}" line wins
    for (const QByteArray &line : ran.out.split('\n')) {
        static const QRegularExpression pattern("^([0-9a-f]{40,64})\\trefs/tags/([^\\s^]+)(\\^\\{\\})?$");
        const auto match = pattern.match(QString::fromUtf8(line));
        if (!match.hasMatch() || Update::stableVersion(match.captured(2)).isNull())
            continue;
        if (!match.captured(3).isEmpty() || !commits.contains(match.captured(2)))
            commits.insert(match.captured(2), match.captured(1));
    }
    const QVersionNumber here = versionHere(o, "echo");
    QVersionNumber newest = here;
    QString tag;
    for (auto it = commits.begin(); it != commits.end(); ++it) {
        if (Update::stableVersion(it.key()) > newest) {
            newest = Update::stableVersion(it.key());
            tag = it.key();
        }
    }
    if (tag.isEmpty())
        return;
    Update::Item item;
    item.kind = "echo";
    item.current = here.toString();
    item.latest = newest.toString();
    item.commit = commits.value(tag);
    const QString page = githubPage(o.echoRemote);
    if (!page.isEmpty())
        item.notesUrl = page + "/releases/tag/" + tag;
    found->items << item;
}

QString installedEngineVersion(const Update::Options &o) {
    if (o.engineBinary.isEmpty() || !QFileInfo::exists(o.engineBinary))
        return {};
    // -g: without it the daemon looks in ~/.config/transmission-daemon.
    const Update::Ran ran = o.run({o.engineBinary, "-g", "/nonexistent", "--version"}, {}, 10000);
    return ran.code == 0 ? versionIn(ran.err + ran.out) : QString();
}

// ---- Which commit the engine was built from -------------------------------
//
// Lines of "version commit" beside the engine, which the engine can't write:
// written at install and at every update, so that a release is only ever
// rebuilt from the commit it had then, whatever its tag says by now.

QString recordFile(const Update::Options &o) {
    return QFileInfo(o.engineBinary).path() + "/echo-torrent-engine.commit";
}

// False for a record that is there but isn't one.
bool readRecord(const Update::Options &o, QMap<QString, QString> *commits) {
    commits->clear();
    const QFileInfo info(recordFile(o));
    if (!info.exists() && !info.isSymLink())
        return true;
    QFile file(info.filePath());
    if (info.isSymLink() || !info.isFile() || info.size() > 65536 || !file.open(QIODevice::ReadOnly))
        return false;
    static const QRegularExpression line("\\A([0-9]+\\.[0-9]+\\.[0-9]+) ([0-9a-f]{40})\\z");
    for (const QString &text : QString::fromLatin1(file.readAll()).split('\n', Qt::SkipEmptyParts)) {
        const auto match = line.match(text);
        if (!match.hasMatch() || commits->contains(match.captured(1)))
            return false;
        commits->insert(match.captured(1), match.captured(2));
    }
    return !commits->isEmpty();
}

bool writeRecord(const Update::Options &o, const QString &version, const QString &commit) {
    QMap<QString, QString> commits;
    if (!readRecord(o, &commits))
        commits.clear();
    commits.insert(version, commit);
    QSaveFile file(recordFile(o));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    for (auto it = commits.begin(); it != commits.end(); ++it)
        file.write((it.key() + ' ' + it.value() + '\n').toLatin1());
    return file.commit();
}

// The release a recipe folder pins.
std::pair<QString, QString> pinIn(const QString &recipe) {
    QFile file(recipe + "/version.cmake");
    const QString text = file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.read(1 << 20)) : QString();
    static const QRegularExpression version("set\\(ENGINE_VERSION \"([0-9.]+)\"\\)");
    static const QRegularExpression commit("set\\(ENGINE_COMMIT \"([0-9a-f]{40})\"\\)");
    return {version.match(text).captured(1), commit.match(text).captured(1)};
}

// An install from before there was a record: an engine of the version its
// recipe pins was built from the pinned commit.
void noteBuiltCommit(const Update::Options &o) {
    const auto [version, commit] = pinIn(o.recipeDir);
    QMap<QString, QString> commits;
    if (!commit.isEmpty() && readRecord(o, &commits) && !commits.contains(version)
        && installedEngineVersion(o) == version)
        writeRecord(o, version, commit);
}

// ---- The real things ---------------------------------------------------------

Update::Reply httpGet(const QUrl &url) {
    QNetworkAccessManager network;
    QNetworkRequest request(url);
    // Nothing about the user or the machine: Qt would otherwise send the
    // system's languages.
    request.setHeader(QNetworkRequest::UserAgentHeader, "update-check");
    request.setRawHeader("Accept-Language", "en");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(60000);
    std::unique_ptr<QNetworkReply> reply(network.get(request));
    QEventLoop loop;
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    // Only lists of releases and advisories come this way.
    QObject::connect(reply.get(), &QNetworkReply::downloadProgress, reply.get(), [&](qint64 received, qint64) {
        if (received > (16 << 20))
            reply->abort();
    });
    // A trickle would keep the transfer limit from ever being reached.
    QTimer::singleShot(10 * 60 * 1000, reply.get(), &QNetworkReply::abort);
    if (!reply->isFinished())
        loop.exec();
    Update::Reply result;
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (result.status == 200 && reply->error() != QNetworkReply::NoError)
        result.status = 0; // cut off
    result.body = reply->readAll();
    return result;
}

RpcReply call(RpcClient &client, const QString &method, const QJsonObject &params, int timeoutMs) {
    QEventLoop loop;
    RpcReply answer;
    client.call(method, params, timeoutMs, [&](const RpcReply &reply) {
        answer = reply;
        loop.quit();
    });
    loop.exec(); // the handler is never called from inside call()
    return answer;
}

bool viewEngine(const QString &socket, Update::EngineView *view) {
    RpcClient client;
    client.setSocketPath(socket);
    const RpcReply session = call(client, "session_get", {{"fields", QJsonArray{"version"}}}, 5000);
    if (!session.ok())
        return false;
    const RpcReply list = call(client, "torrent_get",
                               {{"fields", QJsonArray{"hash_string", "status", "download_dir", "error",
                                                         "metadata_percent_complete"}}}, 15000);
    if (!list.ok())
        return false;
    view->version = versionIn(session.result.value("version").toString().toLatin1());
    view->torrents.clear();
    for (const QJsonValue &value : list.result.value("torrents").toArray()) {
        const QJsonObject t = value.toObject();
        view->torrents << Update::Torrent{t.value("hash_string").toString().toLower(), t.value("download_dir").toString(),
                                          t.value("status").toInt() == 0, t.value("error").toInt() == 3,
                                          t.value("metadata_percent_complete").toDouble(1) < 1};
    }
    return true;
}

// The new engine on a throwaway folder, reachable by nobody: does it start,
// answer as the version it should be, and take a torrent?
QString smokeEngine(const QString &binary, const QString &version) {
    QTemporaryDir folder;
    if (!folder.isValid())
        return Words::tr("Couldn't make a folder to try it in");
    const QString socket = folder.filePath("rpc.sock");
    writeJson(folder.filePath("settings.json"),
              {{"rpc-enabled", true}, {"rpc-bind-address", "unix:" + socket}, {"rpc-authentication-required", false},
               {"bind-address-ipv4", "127.0.0.1"}, {"bind-address-ipv6", "::1"}, {"peer-port-random-on-start", true},
               {"dht-enabled", false}, {"lpd-enabled", false}, {"pex-enabled", false},
               {"port-forwarding-enabled", false}, {"utp-enabled", false}, {"download-dir", folder.path()}});
    QProcess engine;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("TRANSMISSION_WEB_HOME", "/nonexistent");
    engine.setProcessEnvironment(environment);
    engine.setStandardOutputFile(QProcess::nullDevice());
    engine.setStandardErrorFile(QProcess::nullDevice());
    engine.start(binary, {"-f", "-g", folder.path(), "--no-portmap", "--no-dht", "--no-lpd"});
    QString problem = Words::tr("The new engine didn't answer");
    QElapsedTimer waited;
    waited.start();
    while (waited.elapsed() < 20000 && engine.state() != QProcess::NotRunning) {
        engine.waitForFinished(200);
        Update::EngineView view;
        if (!viewEngine(socket, &view))
            continue;
        const QByteArray torrent = "d4:infod6:lengthi1e4:name5:smoke12:piece lengthi16384e6:pieces20:"
                                   "01234567890123456789ee";
        RpcClient client;
        client.setSocketPath(socket);
        const RpcReply added = call(client, "torrent_add",
                                    {{"metainfo", QString::fromLatin1(torrent.toBase64())}, {"paused", true}}, 10000);
        if (view.version != version)
            problem = Words::tr("The new engine says it is another version");
        else if (!added.ok() || !viewEngine(socket, &view) || view.torrents.size() != 1)
            problem = Words::tr("The new engine wouldn't take a torrent");
        else
            problem.clear();
        break;
    }
    engine.terminate();
    if (!engine.waitForFinished(20000)) {
        engine.kill();
        engine.waitForFinished(2000);
    }
    return problem;
}

// ---- Installing --------------------------------------------------------------

// Behind everything else on the processor and the disks.
QStringList gently(const QStringList &command) {
    return QStringList{"nice", "-n", "19", "ionice", "-c", "3"} + command;
}

QString lastLines(const Update::Ran &ran) {
    static const QRegularExpression userinfo("([a-z][a-z0-9+.-]*://)[^/\\s'\"]*@",
                                             QRegularExpression::CaseInsensitiveOption);
    // Colour codes and the like are no use in a window or someone's terminal.
    static const QRegularExpression control("\\x1b\\[[0-9;?]*[A-Za-z]|[\\x00-\\x08\\x0b-\\x1f\\x7f-\\x{9f}]");
    QString text = QString::fromUtf8(ran.err + ran.out).trimmed();
    text.replace(userinfo, "\\1");
    text.remove(control);
    const QStringList lines = text.split('\n');
    return lines.mid(qMax(qsizetype(0), lines.size() - 3)).join('\n').right(400);
}

// ---- What is installed -------------------------------------------------------

QString installedAppVersion(const Update::Options &o) {
    const Update::Ran ran = o.run({o.appBinary, "--version"}, {}, 30000);
    return ran.code == 0 ? versionIn(ran.out) : QString();
}

// The newest version of kind that is installed or running here: nothing at or
// below it is an update. Null if neither can be told.
// askRunning: the running engine is asked too, which can take a while.
QVersionNumber versionHere(const Update::Options &o, const QString &kind, bool askRunning) {
    if (kind == "echo")
        return std::max(Update::stableVersion(o.echoVersion), Update::stableVersion(installedAppVersion(o)));
    QVersionNumber version = Update::stableVersion(installedEngineVersion(o));
    Update::EngineView view;
    if (askRunning && o.view(&view))
        version = std::max(version, Update::stableVersion(view.version));
    return version;
}

// ---- Folders, replaced whole or not at all -----------------------------------

struct NewFile {
    QString from, name;
    bool executable = false;
};

bool copySynced(const QString &from, const QString &to, bool executable) {
    QDir().mkpath(QFileInfo(to).path());
    QFile::remove(to);
    if (!QFile::copy(from, to))
        return false;
    QFile file(to);
    QFile::Permissions mode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
    if (executable)
        mode |= QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;
    return file.setPermissions(mode) && file.open(QIODevice::ReadOnly) && ::fsync(file.handle()) == 0;
}

bool copyTree(const QString &from, const QString &to) {
    const QDir source(from);
    QDirIterator files(from, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const QString path = files.next();
        if (!copySynced(path, to + "/" + source.relativeFilePath(path), files.fileInfo().permissions() & QFile::ExeOwner))
            return false;
    }
    return true;
}

// Writes folder.new with files, and keeps folder as it is in folder.previous.
// On any failure (a full disk) both are gone and folder was never touched.
bool stageFolder(const QList<NewFile> &files, const QString &folder) {
    QDir fresh(folder + ".new"), previous(folder + ".previous");
    bool ok = fresh.removeRecursively() && previous.removeRecursively() && QDir().mkpath(fresh.path())
        && QDir().mkpath(previous.path());
    for (const NewFile &file : files)
        ok = ok && copySynced(file.from, fresh.filePath(file.name), file.executable);
    ok = ok && copyTree(folder, previous.path());
    if (!ok) {
        fresh.removeRecursively();
        previous.removeRecursively();
    }
    return ok;
}

// from takes to's place in one step; what was there is then in from.
bool exchange(const QString &from, const QString &to) {
    const QByteArray a = QFile::encodeName(from), b = QFile::encodeName(to);
    if (!QFileInfo::exists(to))
        return ::rename(a.constData(), b.constData()) == 0;
    return ::renameat2(AT_FDCWD, a.constData(), AT_FDCWD, b.constData(), RENAME_EXCHANGE) == 0;
}

bool putFolder(const QString &folder) {
    if (!exchange(folder + ".new", folder))
        return false;
    QDir(folder + ".new").removeRecursively();
    return true;
}

// Puts back what stageFolder kept. The kept copy stays, so that doing this
// again after a kill changes nothing.
void restoreFolder(const QString &folder) {
    if (!QFileInfo::exists(folder + ".previous"))
        return;
    QDir fresh(folder + ".new");
    fresh.removeRecursively();
    if (QDir().mkpath(fresh.path()) && copyTree(folder + ".previous", fresh.path()))
        putFolder(folder);
    else
        exchange(folder + ".previous", folder); // no room for a copy
}

QList<NewFile> recipeIn(const QString &source) {
    QList<NewFile> files;
    for (const char *name : {"build-engine.cmake", "fetch-source.py", "version.cmake", "NOTICE"}) {
        if (QFileInfo::exists(source + "/engine/" + name))
            files << NewFile{source + "/engine/" + name, name};
    }
    const QDir keys(source + "/engine/keys");
    for (const QString &name : keys.entryList({"*.asc"}, QDir::Files))
        files << NewFile{keys.filePath(name), "keys/" + name};
    return files;
}

QList<NewFile> systemFilesIn(const QString &source, const QString &proof) {
    QList<NewFile> files;
    const QDir share(source + "/share/system");
    for (const QString &name : share.entryList(QDir::Files))
        files << NewFile{share.filePath(name), "share/system/" + name};
    const QDir signedBy(proof);
    for (const QString &name : signedBy.entryList(QDir::Files))
        files << NewFile{signedBy.filePath(name), "proof/" + name};
    return files;
}

// ---- One update --------------------------------------------------------------

struct Job {
    const Update::Options &o;
    const Update::Item &item;
    const std::function<void(const Update::Progress &)> &report;

    bool tell(Update::Progress::Phase phase, const QString &text) const {
        report({phase, item.kind, item.latest, text});
        return phase != Update::Progress::Failed;
    }
    bool fail(const QString &why) const { return tell(Update::Progress::Failed, why); }

    bool engineStart() const {
        const QStringList command = o.unit.isEmpty() ? o.startCommand
                                                     : QStringList{"systemctl", "--no-ask-password", "start", o.unit};
        return !command.isEmpty() && o.run(command, {}, 90000).code == 0;
    }
    bool engineStop() const {
        if (!o.unit.isEmpty()) {
            // Returns once it has stopped; saying goodbye to trackers takes 15 s.
            if (o.run({"systemctl", "--no-ask-password", "stop", o.unit}, {}, 90000).code != 0)
                return false;
        } else if (o.run({"pkill", "-TERM", "-f", "^" + QRegularExpression::escape(o.engineBinary) + " "}, {}, 5000)
                       .code != 0) {
            return false;
        }
        QElapsedTimer waited;
        waited.start();
        Update::EngineView view;
        while (o.view(&view)) {
            if (waited.elapsed() > 65000)
                return false;
            QThread::msleep(500);
        }
        return true;
    }
    bool engineActive() const {
        return !o.unit.isEmpty() && o.run({"systemctl", "is-active", "--quiet", o.unit}, {}, 10000).code == 0;
    }

    // Every torrent there was, paused and running as before, in the same
    // folders, with nothing newly wrong. Others may have been added meanwhile,
    // and a magnet still without its file list pauses or moves once it has it.
    static bool same(const Update::EngineView &before, const Update::EngineView &after) {
        QHash<QString, Update::Torrent> found;
        for (const Update::Torrent &t : after.torrents)
            found.insert(t.hash, t);
        for (const Update::Torrent &t : before.torrents) {
            if (!found.contains(t.hash))
                return false;
            const Update::Torrent other = found.value(t.hash);
            if (!t.pending && (other.paused != t.paused || other.folder != t.folder || (other.failed && !t.failed)))
                return false;
        }
        return true;
    }

    bool cameBack(const Update::EngineView &before, const QString &version) const {
        QElapsedTimer waited;
        waited.start();
        do {
            Update::EngineView after;
            if (o.view(&after) && (version.isEmpty() || after.version == version) && same(before, after))
                return true;
            QThread::msleep(qMin(500, o.answerMs));
        } while (waited.elapsed() < o.answerMs);
        return false;
    }

    // Stops whatever engine runs and starts what is installed now.
    bool restartEngine(const Update::EngineView &before, const QString &version = {}) const {
        engineStop(); // it may not be running
        return engineStart() && cameBack(before, version);
    }

    // Waits out a drive fill or a move, and keeps new moves from starting.
    std::shared_ptr<void> quiet() const {
        QElapsedTimer waited;
        waited.start();
        bool said = false;
        for (;;) {
            auto held = Update::holdForJob(o.configDir, true);
            if (held && !o.busy())
                return held;
            held.reset();
            if (waited.elapsed() > o.longestWaitMs)
                return {};
            if (!said)
                tell(Update::Progress::Waiting, Words::tr("Will update when the current job finishes"));
            said = true;
            QThread::msleep(o.waitMs);
        }
    }

    // ---- What is written down while files are being swapped, so that a kill or
    // a power cut at any point can be put right (recover).

    QString markerFile() const { return o.stateDir + "/swap.json"; }

    bool mark(const QString &from, bool running, const Update::EngineView &before, const QString &stage,
              bool withEngine = false) const {
        QJsonArray torrents;
        for (const Update::Torrent &t : before.torrents)
            torrents << QJsonObject{{"hash", t.hash}, {"folder", t.folder}, {"paused", t.paused},
                                    {"failed", t.failed}, {"pending", t.pending}};
        return writeJson(markerFile(), {{"kind", item.kind}, {"from", from}, {"version", item.latest},
                                        {"running", running}, {"torrents", torrents}, {"stage", stage},
                                        {"engine", withEngine}});
    }
    void unmark() const { QFile::remove(markerFile()); }

    // Echo's folders that an update replaces: only an installed copy's own.
    bool isOurs(const QString &folder) const {
        return folder.startsWith(QDir::cleanPath(QFileInfo(o.appBinary).path() + "/..") + "/lib/");
    }
    // withEngine: this update replaced the engine too.
    void rollBackEcho(bool withEngine) const {
        Update::rollBack(o.appBinary);
        if (withEngine)
            Update::rollBack(o.engineBinary); // nothing to do if it wasn't reached
        for (const QString &folder : {o.recipeDir, o.systemDir}) {
            if (isOurs(folder))
                restoreFolder(folder);
        }
    }
    void forgetPrevious() const {
        if (item.kind == "engine") {
            QFile::remove(o.engineBinary + ".previous");
            return;
        }
        QFile::remove(o.appBinary + ".previous");
        // Or one from an earlier engine update would be taken for this one's.
        QFile::remove(o.engineBinary + ".previous");
        for (const QString &folder : {o.recipeDir, o.systemDir}) {
            if (isOurs(folder))
                QDir(folder + ".previous").removeRecursively();
        }
    }

    // Finishes what an interrupted update began: keeps the new version if it is
    // all in place and works, else puts the old one back.
    bool recover(const QJsonObject &marker) const {
        const auto held = quiet();
        if (!held)
            return fail(Words::tr("A job never finished, so the interrupted update wasn't checked yet"));
        const bool engine = item.kind == "engine";
        const bool wasRunning = marker.value("running").toBool();
        Update::EngineView before, now;
        for (const QJsonValue &value : marker.value("torrents").toArray()) {
            const QJsonObject t = value.toObject();
            before.torrents << Update::Torrent{t.value("hash").toString(), t.value("folder").toString(),
                                               t.value("paused").toBool(), t.value("failed").toBool(),
                                               t.value("pending").toBool()};
        }
        const QString installed = engine ? installedEngineVersion(o) : installedAppVersion(o);
        const bool oldInPlace = installed == item.current;
        const bool whole = installed == item.latest && (engine || marker.value("stage").toString() == "placed");
        const bool up = o.view(&now);
        if (whole) {
            // It can't be told whether it works while nothing may start it. A
            // new Echo is only known to work once the engine has started under it.
            const QString problem = wasRunning && (!up || !engine) ? o.startProblem() : QString();
            if (!problem.isEmpty())
                return fail(Words::tr("An interrupted update will be checked once the engine can start: %1")
                                .arg(problem));
            if (!wasRunning
                || (engine ? (up || engineStart()) && cameBack(before, item.latest) : restartEngine(before))) {
                unmark();
                restartHelper();
                return tell(engine ? Update::Progress::Done : Update::Progress::NeedsRestart,
                            Words::tr("An interrupted update was finished"));
            }
        }
        if (wasRunning && !oldInPlace)
            engineStop();
        if (!engine) {
            rollBackEcho(marker.value("engine").toBool());
        } else if (!oldInPlace && !Update::rollBack(o.engineBinary)) {
            unmark();
            return fail(Words::tr("The new engine didn't work and the old one couldn't be put back"));
        }
        const bool back = !wasRunning || ((o.view(&now) || engineStart()) && cameBack(before, {}))
            || (o.startProblem().isEmpty() && restartEngine(before));
        unmark();
        restartHelper();
        if (!back)
            return fail(Words::tr("An update was interrupted. The old version is in place, but check your torrents"));
        return fail(Words::tr("An update was interrupted, so the old version was kept"));
    }

    bool swapEngine(const QString &fresh) const {
        const auto held = quiet();
        if (!held)
            return fail(Words::tr("A job never finished, so the engine wasn't changed"));
        Update::EngineView before;
        const bool answering = o.view(&before);
        if (!answering && engineActive())
            return fail(Words::tr("The engine isn't answering, so it wasn't changed"));
        if (answering) {
            const QString problem = o.startProblem();
            if (!problem.isEmpty())
                return fail(Words::tr("The engine couldn't be started again now, so it wasn't changed: %1").arg(problem));
        }
        const QString from = installedEngineVersion(o);
        forgetPrevious();
        if (!mark(from, answering, before, "swapping"))
            return fail(Words::tr("The new files couldn't be written, so nothing was changed. Is the disk full?"));
        if (answering) {
            tell(Update::Progress::Building, Words::tr("Restarting the engine"));
            if (!engineStop()) {
                unmark();
                return fail(Words::tr("The engine didn't stop, so it wasn't changed"));
            }
        }
        if (!Update::place(fresh, o.engineBinary)) {
            if (answering)
                engineStart();
            unmark();
            return fail(Words::tr("The new engine couldn't be put in place"));
        }
        const bool works = answering ? engineStart() && cameBack(before, item.latest)
                                     : installedEngineVersion(o) == item.latest;
        if (works) {
            unmark();
            restartHelper();
            return true;
        }
        if (answering)
            engineStop();
        const bool restored = Update::rollBack(o.engineBinary);
        const bool back = restored && (!answering || (engineStart() && cameBack(before, {})));
        unmark();
        if (!restored)
            return fail(Words::tr("The new engine didn't work and the old one couldn't be put back"));
        if (!back)
            return fail(Words::tr("The new engine didn't work. The old one is back, but check your torrents"));
        return fail(Words::tr("The new engine didn't work, so the old one was put back"));
    }

    // After a package upgrade, with nothing else to finish: the running engine
    // is restarted as after an update of Echo's own, and checked the same way.
    bool restartStale() const {
        const auto held = quiet();
        if (!held)
            return fail(Words::tr("A job never finished, so the engine wasn't restarted"));
        Update::EngineView before;
        if (!o.view(&before))
            return fail(Words::tr("The engine isn't answering, so it wasn't restarted"));
        const QString problem = o.startProblem();
        if (!problem.isEmpty())
            return fail(Words::tr("The engine couldn't be started again now, so it wasn't restarted: %1").arg(problem));
        tell(Update::Progress::Building, Words::tr("Restarting the engine"));
        const bool back = restartEngine(before);
        restartHelper();
        if (!back)
            return fail(Words::tr("The engine didn't come back as it was. Check your torrents"));
        return tell(Update::Progress::Done, Words::tr("The engine was restarted and runs the new version"));
    }

    // Only an installed setup has a helper's unit; it is never cut short, as
    // the job lock is held.
    void restartHelper() const {
        if (!o.unit.isEmpty())
            o.run({"systemctl", "--user", "try-restart", "echo-torrent-prepare.service"}, {}, 30000);
    }

    // The folder the source is unpacked and built in, gone when the job ends.
    QString workDir() const { return o.cacheDir + "/work-" + item.kind; }

    bool engine() const {
        static const QRegularExpression commit("^[0-9a-f]{40}$");
        if (!commit.match(item.commit).hasMatch())
            return fail(Words::tr("Which commit the release is isn't known. Check for updates again"));
        if (o.engineBinary.isEmpty() || !QFileInfo(QFileInfo(o.engineBinary).path()).isWritable())
            return fail(Words::tr("This engine isn't one Echo can replace"));
        // What was remembered may be behind what is installed or running now.
        if (Update::stableVersion(item.latest) <= versionHere(o, "engine"))
            return fail(Words::tr("That isn't a newer version"));
        QMap<QString, QString> commits;
        readRecord(o, &commits);
        if (commits.value(item.latest, item.commit) != item.commit)
            return fail(Words::tr("The release's tag was moved since Echo first saw it, so it wasn't built"));
        QString fresh;
        bool maintainer = false;
        if (!buildEngine(o.recipeDir, item.latest, item.commit, workDir(), &fresh, &maintainer))
            return false;
        if (!writeRecord(o, item.latest, item.commit))
            return fail(Words::tr("The new files couldn't be written, so nothing was changed. Is the disk full?"));
        if (!swapEngine(fresh))
            return false;
        noteLicences(item.current, item.latest, item.commit, workDir());
        // Said plainly: what was checked, and what nobody vouched for.
        return tell(Update::Progress::Done,
                    (maintainer
                         ? Words::tr("The engine was updated to %1, from a release a Transmission maintainer signed")
                         : Words::tr("The engine was updated to %1, built from the official release, which "
                                     "Transmission's maintainers didn't sign"))
                        .arg(item.latest));
    }

    // Fetches the release, builds it with the recipe in that folder and tries it.
    bool buildEngine(const QString &recipe, const QString &version, const QString &commit, const QString &work,
                     QString *fresh, bool *maintainer) const {
        const QString script = recipe + "/build-engine.cmake";
        const QString fetcher = recipe + "/fetch-source.py";
        if (!QFileInfo::exists(script) || !QFileInfo::exists(fetcher))
            return fail(Words::tr("The engine's build recipe is missing"));

        tell(Update::Progress::Building, Words::tr("Fetching and checking the engine's source"));
        QDir(work).removeRecursively();
        QDir().mkpath(work);
        const QString source = work + "/source";
        // The tag must still name the commit that was offered, and that commit
        // be signed by a key in the recipe's keys/.
        const Update::Ran fetched = o.run(gently({"python3", "-I", fetcher, "--release", version, "--commit", commit,
                                                  "--cache", o.cacheDir + "/git", "--dest", source}),
                                          {}, o.fetchMs);
        if (fetched.code != 0) {
            if (fetched.timedOut)
                return fail(Words::tr("Fetching the source took too long, so it was stopped"));
            if (fetched.code == 2)
                return fail(Words::tr("The release isn't signed by a key Echo accepts, so it wasn't built"));
            if (fetched.code == 3)
                return fail(Words::tr("The source isn't what the release records, so it wasn't built"));
            if (fetched.code == 5)
                return fail(Words::tr("The release's tag was moved since Echo first saw it, so it wasn't built"));
            return fail(Words::tr("The source couldn't be fetched and checked, so it wasn't built"));
        }
        *maintainer = fetched.out.trimmed() == "maintainer";

        tell(Update::Progress::Building, Words::tr("Building the engine"));
        const int jobs = qMax(1, QThread::idealThreadCount() / 2);
        const Update::Ran built = o.run(gently({"cmake", "-DVERSION=" + version, "-DSOURCE_DIR=" + source,
                                                "-DWORK_DIR=" + work, "-DJOBS=" + QString::number(jobs), "-P",
                                                script}),
                                        {}, o.buildMs);
        *fresh = work + "/echo-torrent-engine";
        if (built.timedOut)
            return fail(Words::tr("Building the engine took too long, so it was stopped"));
        if (built.code != 0 || !QFileInfo::exists(*fresh))
            return fail(Words::tr("The engine didn't build: %1").arg(lastLines(built)));

        tell(Update::Progress::Building, Words::tr("Trying the new engine"));
        const QString problem = o.tryEngine(*fresh, version);
        if (!problem.isEmpty())
            return fail(problem);
        return true;
    }

    // The engine an Echo update brings, when its recipe is not the installed
    // one (another library, another flag): empty version if none is needed.
    struct NewEngine {
        QString fresh, version, from, commit, work;
    };
    bool engineFor(const QString &source, NewEngine *engine) const {
        const QString recipe = source + "/engine";
        const auto contents = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.read(1 << 20) : QByteArray();
        };
        const auto differs = [&](const char *name) {
            return QFileInfo::exists(recipe + "/" + name) && contents(recipe + "/" + name) != contents(o.recipeDir + "/" + name);
        };
        if (!(differs("build-engine.cmake") || differs("fetch-source.py") || differs("version.cmake")))
            return true;
        const QString folder = QFileInfo(o.engineBinary).path();
        if (o.engineBinary.isEmpty() || !QFileInfo::exists(o.engineBinary) || !isOurs(o.recipeDir)
            || !QFileInfo(folder).isWritable())
            return true; // not an engine Echo replaces
        const auto [pinned, pin] = pinIn(recipe);
        engine->from = installedEngineVersion(o);
        if (Update::stableVersion(pinned).isNull() || pin.isEmpty())
            return fail(Words::tr("The engine's build recipe is missing"));
        QMap<QString, QString> commits;
        if (!readRecord(o, &commits))
            return fail(Words::tr("The record of the engine's commit is damaged, so the engine wasn't changed"));
        // Never older than what is here: that release, built the new way, from
        // the commit it had. The server is only asked if that was never noted;
        // the fetch refuses a tag that names another.
        engine->version = Update::stableVersion(engine->from) > Update::stableVersion(pinned) ? engine->from : pinned;
        engine->commit = commits.value(engine->version);
        if (engine->version == pinned) {
            if (!engine->commit.isEmpty() && engine->commit != pin)
                return fail(Words::tr("The release's tag was moved since Echo first saw it, so it wasn't built"));
            engine->commit = pin;
        } else if (engine->commit.isEmpty()) {
            const Update::Ran resolved = o.run(
                {"python3", "-I", recipe + "/fetch-source.py", "--resolve", engine->version}, {}, 90000);
            engine->commit = resolved.code == 0 ? QString::fromLatin1(resolved.out).trimmed() : QString();
            static const QRegularExpression whole("^[0-9a-f]{40}$");
            if (!whole.match(engine->commit).hasMatch())
                return fail(Words::tr("The source couldn't be fetched and checked, so it wasn't built"));
        }
        engine->work = workDir() + "/engine";
        bool maintainer = false;
        if (!buildEngine(recipe, engine->version, engine->commit, engine->work, &engine->fresh, &maintainer))
            return false;
        // Signed and built: noted before it goes in, so a kill can't lose it.
        if (!writeRecord(o, engine->version, engine->commit))
            return fail(Words::tr("The new files couldn't be written, so nothing was changed. Is the disk full?"));
        return true;
    }

    // The installed notice names the version that is now installed.
    void noteLicences(const QString &from, const QString &to, const QString &id, const QString &work) const {
        const QString folder = QDir::cleanPath(QFileInfo(o.engineBinary).path() + "/../../share/licenses/echo-torrent/engine");
        QFile notice(folder + "/NOTICE");
        if (!notice.open(QIODevice::ReadOnly))
            return;
        QString text = QString::fromUtf8(notice.readAll());
        notice.close();
        text.replace(from, to);
        static const QRegularExpression commit("(Commit:\\s+)[0-9a-f]{40}");
        text.replace(commit, "\\1" + id);
        QSaveFile out(folder + "/NOTICE");
        if (out.open(QIODevice::WriteOnly) && out.write(text.toUtf8()) >= 0)
            out.commit();
        const QDir fresh(work + "/third-party-licenses");
        QDir().mkpath(folder + "/third-party");
        for (const QString &name : fresh.entryList(QDir::Files)) {
            QFile::remove(folder + "/third-party/" + name);
            QFile::copy(fresh.filePath(name), folder + "/third-party/" + name);
        }
    }

    bool echo() const {
        static const QRegularExpression commit("^[0-9a-f]{40,64}$");
        if (o.echoRemote.isEmpty() || !commit.match(item.commit).hasMatch())
            return fail(Words::tr("Echo has nowhere to update from"));
        if (!Update::allowedRemote(o.echoRemote))
            return fail(Words::tr("Echo only updates from an https or ssh address"));
        if (o.releaseKey.isEmpty())
            return fail(Words::tr("This copy of Echo has no release key, so it can't check releases"));
        const QString folder = QFileInfo(o.appBinary).path();
        // Never over a build folder, or a copy a package manager owns.
        if (!QFileInfo(folder).isWritable() || QFileInfo::exists(folder + "/CMakeCache.txt"))
            return fail(Words::tr("This copy of Echo isn't one it can replace"));
        // What was remembered may be behind what is installed or running now.
        const QString from = installedAppVersion(o);
        if (from.isEmpty())
            return fail(Words::tr("Echo couldn't tell which version is installed, so it wasn't changed"));
        if (Update::stableVersion(item.latest) <= versionHere(o, "echo"))
            return fail(Words::tr("That isn't a newer version"));
        const QString source = workDir() + "/source", build = workDir() + "/build";
        const QString remote = Update::withoutCredentials(o.echoRemote);
        const QString tag = item.notesUrl.isEmpty() ? QString() : item.notesUrl.section('/', -1);

        tell(Update::Progress::Building, Words::tr("Downloading Echo's source"));
        // A copy of the tag alone, in the cache: the user's own is not touched.
        Update::Ran cloned;
        QString found;
        for (const QString &name : tag.isEmpty() ? QStringList{"v" + item.latest, item.latest} : QStringList{tag}) {
            QDir(source).removeRecursively();
            // Not checked out: its files are only written once it is verified.
            cloned = o.run(git({"-c", "core.hooksPath=/dev/null", "clone", "--quiet", "--no-checkout", "--depth", "1",
                                "--branch", name, "--", remote, source}),
                           echoEnvironment(), 300000);
            found = name;
            if (cloned.code == 0)
                break;
        }
        if (cloned.code != 0)
            return fail(Words::tr("Couldn't download the source"));
        const Update::Ran head = o.run({"git", "-C", source, "rev-parse", "HEAD"}, gitEnvironment(), 10000);
        if (head.code != 0 || QString::fromLatin1(head.out).trimmed() != item.commit)
            return fail(Words::tr("The release's tag was moved since Echo first saw it, so it wasn't built"));
        const QString proof = workDir() + "/proof";
        QDir(proof).removeRecursively();
        QDir().mkpath(proof);
        const QString problem = o.verify ? o.verify(source, found, proof)
                                         : Update::verifyRelease(o, item, source, found, proof);
        if (!problem.isEmpty())
            return fail(problem);
        if (o.run(git({"-C", source, "-c", "core.hooksPath=/dev/null", "checkout", "--quiet", "--force", "HEAD"}),
                  echoEnvironment(), 60000)
                .code
            != 0)
            return fail(Words::tr("Couldn't download the source"));
        QDir(source + "/.git").removeRecursively();

        tell(Update::Progress::Building, Words::tr("Building Echo"));
        const int jobs = qMax(1, QThread::idealThreadCount() / 2);
        Update::Ran built = o.run(gently({"cmake", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
                                          "-DECHO_TORRENT_ENGINE=OFF", "-DECHO_TORRENT_REMOTE=" + remote,
                                          "-DECHO_TORRENT_SIGNED_BY=" + o.releaseKey}),
                                  {}, 600000);
        if (built.code == 0)
            built = o.run(gently({"cmake", "--build", build, "--target", "echo-torrent", "--parallel",
                                  QString::number(jobs)}),
                          {}, 3600 * 1000);
        const QString fresh = build + "/echo-torrent";
        if (built.code != 0 || !QFileInfo::exists(fresh))
            return fail(Words::tr("Echo didn't build: %1").arg(lastLines(built)));

        tell(Update::Progress::Building, Words::tr("Trying the new Echo"));
        const QStringList pretend{"ECHO_APP_FAKE=normal", "ECHO_APP_UPDATES=current", "QT_QPA_PLATFORM=offscreen",
                                  "ECHO_APP_SERVICE=echotorrent.UpdateTry",
                                  "OMARCHY_LOOK_SCREENSHOT=" + workDir() + "/window.png"};
        const Update::Ran version = o.run({fresh, "--version"}, pretend, 30000);
        if (version.code != 0 || versionIn(version.out) != item.latest)
            return fail(Words::tr("The new Echo says it is another version"));
        const Update::Ran status = o.run({fresh, "status", "--json"}, pretend, 30000);
        if (status.code != 0 || !QJsonDocument::fromJson(status.out).isObject()
            || o.run({fresh}, pretend, 60000).code != 0 || !QFileInfo::exists(workDir() + "/window.png"))
            return fail(Words::tr("The new Echo didn't run"));
        // The engine's unit asks this of Echo before every start: on the real
        // settings, before anything is replaced. A fresh build has no engine
        // beside it, so it is told where the installed one is. Without settings
        // the engine was never set up, and there is nothing to ask about.
        if (QFileInfo::exists(o.configDir + "/engine/settings.json")) {
            const Update::Ran allowed = o.run({fresh, "engine-check"},
                                               {"ECHO_APP_ENGINE=" + o.engineBinary, "ECHO_APP_TRIAL=1"}, 60000);
            if (allowed.code != 0)
                return fail(Words::tr("The new Echo's engine check fails, so it wasn't installed: %1").arg(lastLines(allowed)));
        }
        noteBuiltCommit(o); // while the recipe it was built with is still here
        NewEngine engine;
        if (!engineFor(source, &engine))
            return false;
        return swapEcho(source, fresh, from, engine);
    }

    bool swapEcho(const QString &source, const QString &fresh, const QString &from, const NewEngine &engine) const {
        const auto held = quiet();
        if (!held)
            return fail(Words::tr("A job never finished, so Echo wasn't changed"));
        Update::EngineView before;
        const bool running = o.view(&before);
        const bool withEngine = !engine.fresh.isEmpty();
        if (withEngine && !running && engineActive())
            return fail(Words::tr("The engine isn't answering, so it wasn't changed"));
        if (withEngine && running) {
            const QString problem = o.startProblem();
            if (!problem.isEmpty())
                return fail(Words::tr("The engine couldn't be started again now, so it wasn't changed: %1").arg(problem));
        }
        const QString unwritten = Words::tr("The new files couldn't be written, so nothing was changed. Is the disk full?");

        // The recipe that builds the engine and the files that need root go
        // with the app that expects them. All are written out before anything
        // is replaced.
        forgetPrevious();
        QStringList folders;
        const std::pair<QString, QList<NewFile>> carried[] = {{o.recipeDir, recipeIn(source)},
                                                              {o.systemDir, systemFilesIn(source, workDir() + "/proof")}};
        for (const auto &[folder, files] : carried) {
            if (files.isEmpty() || !isOurs(folder))
                continue;
            if (!stageFolder(files, folder)) {
                for (const QString &staged : std::as_const(folders))
                    QDir(staged + ".new").removeRecursively();
                return fail(unwritten);
            }
            folders << folder;
        }
        const auto discard = [&] {
            for (const QString &folder : std::as_const(folders))
                QDir(folder + ".new").removeRecursively();
        };
        if (!mark(from, running, before, "swapping", withEngine)) {
            discard();
            return fail(unwritten);
        }
        bool placed = Update::place(fresh, o.appBinary);
        for (const QString &folder : std::as_const(folders))
            placed = placed && putFolder(folder);
        // Last, so that an old app always means an old engine.
        if (withEngine)
            placed = placed && Update::place(engine.fresh, o.engineBinary);
        if (!placed) {
            rollBackEcho(withEngine);
            discard();
            unmark();
            return fail(unwritten);
        }
        if (installedAppVersion(o) != item.latest
            || (withEngine && !running && installedEngineVersion(o) != engine.version)) {
            rollBackEcho(withEngine);
            unmark();
            return fail(Words::tr("The new Echo didn't run, so the old one was put back"));
        }
        if (!mark(from, running, before, "placed", withEngine)) {
            rollBackEcho(withEngine);
            unmark();
            return fail(unwritten);
        }
        if (running) {
            tell(Update::Progress::Building, Words::tr("Restarting the engine"));
            if (!restartEngine(before, engine.version)) {
                rollBackEcho(withEngine);
                const bool back = restartEngine(before);
                restartHelper();
                unmark();
                if (!back)
                    return fail(Words::tr("The engine didn't come back with the new Echo. The old version is back, but "
                                          "check your torrents"));
                return fail(Words::tr("The engine didn't come back with the new Echo, so the old version was put back "
                                      "and restarted"));
            }
        }
        unmark();
        restartHelper();
        if (withEngine)
            noteLicences(engine.from, engine.version, engine.commit, engine.work);
        return tell(Update::Progress::NeedsRestart,
                    Update::systemFilesOld(o) ? Words::tr("Restart Echo to use version %1, then choose Finish update: its "
                                                     "system files changed too").arg(item.latest)
                                         : Words::tr("Restart Echo to use version %1").arg(item.latest));
    }
};

} // namespace

namespace Update {

Ran runProcess(const QStringList &command, const QStringList &additions, int timeoutMs) {
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    for (const QString &entry : additions)
        environment.insert(entry.section('=', 0, 0), entry.section('=', 1));
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(QDir::rootPath());
    process.setStandardInputFile(QProcess::nullDevice());
    // A group of its own, so that stopping it stops its compilers too.
    process.setChildProcessModifier([] { ::setpgid(0, 0); });
    process.start(command.first(), command.mid(1));
    Ran ran;
    if (!process.waitForStarted(10000))
        return ran;
    const qint64 group = process.processId();
    if (!process.waitForFinished(timeoutMs)) {
        ran.timedOut = process.state() != QProcess::NotRunning;
        if (group > 0)
            ::kill(-pid_t(group), SIGKILL);
        process.kill();
        process.waitForFinished(5000);
        return ran;
    }
    ran.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    ran.out = process.readAllStandardOutput();
    ran.err = process.readAllStandardError();
    return ran;
}

QString withoutCredentials(const QString &remote) {
    static const QRegularExpression web("^(https?://)[^/]*@", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression password("^([a-z][a-z0-9+.-]*://[^/:@]*):[^/]*@",
                                             QRegularExpression::CaseInsensitiveOption);
    QString clean = remote;
    clean.replace(web, "\\1");
    clean.replace(password, "\\1@");
    return clean;
}

QVersionNumber stableVersion(const QString &tag) {
    static const QRegularExpression pattern("\\Av?(\\d{1,6})\\.(\\d{1,6})\\.(\\d{1,6})\\z");
    const auto match = pattern.match(tag);
    return match.hasMatch() ? QVersionNumber(match.captured(1).toInt(), match.captured(2).toInt(),
                                             match.captured(3).toInt())
                            : QVersionNumber();
}

QString statusName(Status status) {
    switch (status) {
    case Status::Ok: return "ok";
    case Status::NotSetUp: return "not set up";
    case Status::Offline: return "offline";
    case Status::RateLimited: return "rate limited";
    case Status::Failed: break;
    }
    return "failed";
}

QJsonObject Item::toJson() const {
    return {{"kind", kind},         {"current", current}, {"latest", latest}, {"security", security},
            {"notesUrl", notesUrl}, {"commit", commit}};
}

Item Item::fromJson(const QJsonObject &o) {
    return {o.value("kind").toString(),     o.value("current").toString(), o.value("latest").toString(),
            o.value("security").toBool(),   o.value("notesUrl").toString(), o.value("commit").toString()};
}

bool Options::enabled() const {
    return readJson(configDir + "/updates.json").value("enabled").toBool(true);
}

Options Options::fromEnvironment() {
    Options o;
    const RpcOptions rpc = RpcOptions::fromEnvironment(false);
    o.configDir = rpc.configDir;
    const QString override = qEnvironmentVariable("ECHO_APP_CONFIG_DIR");
    o.stateDir = override.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + "/echo-torrent"
        : rpc.configDir + "/state";
    o.cacheDir = override.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/echo-torrent/update"
        : rpc.configDir + "/cache";
    o.echoVersion = QCoreApplication::applicationVersion();
    o.appBinary = QCoreApplication::applicationFilePath();
    o.engineBinary = EngineHealth::binary();
    // Only what was installed with the app, never a source or build folder.
    o.recipeDir = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../lib/echo-torrent/recipe");
    o.unit = rpc.unit;
    o.systemDir = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../lib/echo-torrent/system");
    if (override.isEmpty()) { // a trial setup has nothing of root's
        o.systemStamp = "/etc/echo-torrent/system-revision";
        o.systemUnit = "/etc/systemd/system/echo-torrent-engine.service";
    }
    o.terminal = openTerminal;
    if (o.unit.isEmpty() && !o.engineBinary.isEmpty())
        o.startCommand = {o.engineBinary, "-g", rpc.engineDir};

    o.get = httpGet;
    o.run = runProcess;
    o.now = [] { return QDateTime::currentSecsSinceEpoch(); };
    o.busy = [rpc] {
        const QFileInfo file(rpc.progressFile);
        if (!file.exists() || file.lastModified().secsTo(QDateTime::currentDateTime()) > 60)
            return false;
        const auto progress = Prepare::readProgress(rpc.progressFile);
        return std::any_of(progress.begin(), progress.end(),
                           [](const Prepare::Progress &p) { return p.total > 0 && p.done < p.total; });
    };
    o.view = [rpc](EngineView *view) { return viewEngine(engineSocket(rpc), view); };
    o.startProblem = [rpc] { return engineRestartProblem(rpc); };
    o.foldersShut = [rpc] { return rpc.foldersShut(); };
    o.tryEngine = smokeEngine;
    o.packageUpdate = ECHO_PACKAGE_UPDATE;
    o.socketFile = rpc.socketPath;

    o.echoRemote = readJson(o.configDir + "/updates.json").value("echoRemote").toString();
    if (o.echoRemote.isEmpty())
        o.echoRemote = ECHO_UPDATE_REMOTE;
    o.echoRemote = withoutCredentials(o.echoRemote);
    // Compiled in, and nothing at run time can name another.
    o.releaseKey = sshKeyIn(ECHO_RELEASE_KEY);
    o.signedBy = sshKeyIn(ECHO_SIGNED_BY);
    return o;
}

Found check(const Options &o) {
    Found found;
    const QString engine = installedEngineVersion(o);
    noteBuiltCommit(o);
    checkEcho(o, &found);
    if (!engine.isEmpty())
        checkEngine(o, engine, &found);
    return found;
}

Memory Memory::load(const Options &o) {
    const QJsonObject json = readJson(o.stateDir + "/updates.json");
    Memory m;
    m.checkedAt = json.value("checkedAt").toInteger();
    for (const QJsonValue &value : json.value("items").toArray())
        m.items << Item::fromJson(value.toObject());
    for (const QJsonValue &value : json.value("skipped").toArray())
        m.skipped << value.toString();
    const QJsonObject seen = json.value("commits").toObject();
    for (auto it = seen.begin(); it != seen.end(); ++it)
        m.commits.insert(it.key(), it.value().toString());
    for (Status status : {Status::Ok, Status::NotSetUp, Status::Offline, Status::RateLimited, Status::Failed}) {
        if (json.value("echo").toString() == statusName(status))
            m.echo = status;
        if (json.value("engine").toString() == statusName(status))
            m.engine = status;
    }
    return m;
}

bool Memory::save(const Options &o) const {
    QJsonArray list;
    for (const Item &item : items)
        list << item.toJson();
    QJsonObject seen;
    for (auto it = commits.begin(); it != commits.end(); ++it)
        seen.insert(it.key(), it.value());
    return writeJson(o.stateDir + "/updates.json",
                     {{"checkedAt", checkedAt}, {"items", list}, {"skipped", QJsonArray::fromStringList(skipped)},
                      {"commits", seen}, {"echo", statusName(echo)}, {"engine", statusName(engine)}});
}

bool Memory::due(qint64 now) const {
    // A clock set back must not stop the checks for good.
    return checkedAt <= 0 || now < checkedAt || now - checkedAt >= 24 * 3600;
}

QList<Item> Memory::offered() const {
    QList<Item> result;
    for (const Item &item : items)
        if (stableVersion(item.latest) > stableVersion(item.current) && !skipped.contains(item.kind + " " + item.latest))
            result << item;
    return result;
}

Memory checkAndRemember(const Options &o) {
    const Found found = check(o);
    Memory memory = Memory::load(o);
    QList<Item> items;
    bool reached = false;
    const std::pair<QString, Status> answers[] = {{"echo", found.echo}, {"engine", found.engine}};
    for (const auto &[kind, status] : answers) {
        const bool answered = status == Status::Ok || status == Status::NotSetUp;
        reached = reached || status == Status::Ok || status == Status::RateLimited || status == Status::Failed;
        // Without an answer, what was known stays.
        for (const Item &item : answered ? found.items : memory.items)
            if (item.kind == kind)
                items << item;
    }
    for (Item &item : items) {
        const QString release = item.kind + " " + item.latest;
        if (!memory.commits.contains(release))
            memory.commits.insert(release, item.commit);
        item.commit = memory.commits.value(release);
    }
    memory.items = items;
    memory.echo = found.echo;
    memory.engine = found.engine;
    // Offline, nothing was asked, so the next start tries again.
    if (reached)
        memory.checkedAt = o.now();
    memory.save(o);
    return memory;
}

QString phaseName(Progress::Phase phase) {
    switch (phase) {
    case Progress::Building: return "building";
    case Progress::Waiting: return "waiting";
    case Progress::Done: return "done";
    case Progress::NeedsRestart: return "restart";
    case Progress::Failed: break;
    }
    return "failed";
}

void writeProgress(const Options &o, const Progress &p) {
    writeJson(o.stateDir + "/update-job.json",
              {{"phase", phaseName(p.phase)}, {"kind", p.kind}, {"version", p.version}, {"text", p.text}});
}

bool readProgress(const Options &o, Progress *progress) {
    const QJsonObject json = readJson(o.stateDir + "/update-job.json");
    for (Progress::Phase phase : {Progress::Building, Progress::Waiting, Progress::Done, Progress::NeedsRestart,
                                  Progress::Failed}) {
        if (json.value("phase").toString() != phaseName(phase))
            continue;
        *progress = {phase, json.value("kind").toString(), json.value("version").toString(),
                     json.value("text").toString()};
        return true;
    }
    return false;
}

// Puts right what an update cut off part way left; the lock is held.
static bool finishInterrupted(const Options &o, const std::function<void(const Progress &)> &report) {
    const QJsonObject marker = readJson(o.stateDir + "/swap.json");
    const QString kind = marker.value("kind").toString();
    if (kind != "engine" && kind != "echo")
        return true;
    const Item item{kind, marker.value("from").toString(), marker.value("version").toString(), false, {}, {}};
    const Job job{o, item, report};
    return job.recover(marker);
}

bool interrupted(const Options &o) {
    // A packaged copy swaps nothing; a record left by a source install isn't its.
    return o.packageUpdate.isEmpty() && QFileInfo::exists(o.stateDir + "/swap.json") && lockFile(o.stateDir + "/update.lock", LOCK_EX);
}

bool recover(const Options &o, const std::function<void(const Progress &)> &report) {
    if (!o.packageUpdate.isEmpty())
        return true;
    const auto running = lockFile(o.stateDir + "/update.lock", LOCK_EX);
    return !running || finishInterrupted(o, report); // else someone is at it
}

// Starts this program's installing side on its own, so that closing the window
// (or restarting the helper) doesn't end it.
static bool startInstaller(const QString &appBinary, const QStringList &arguments) {
    const QStringList command = QStringList{appBinary, "update"} + arguments;
    if (runProcess(QStringList{"systemd-run", "--user", "--quiet", "--collect", "--unit=echo-torrent-update",
                               "--property=Nice=19", "--property=IOSchedulingClass=idle", "--property=CPUWeight=20"}
                       + command,
                   {}, 15000)
            .code
        == 0)
        return true;
    return QProcess::startDetached(command.first(), command.mid(1));
}

void recoverInBackground() {
    if (qEnvironmentVariableIsSet("ECHO_APP_FAKE"))
        return;
    const Options options = Options::fromEnvironment();
    if (interrupted(options))
        startInstaller(options.appBinary, {"--recover"});
}

QString systemRevision(const QString &dir) {
    QStringList files;
    for (const QString &name : QDir(dir + "/share/system").entryList(QDir::Files, QDir::Name))
        files << "share/system/" + name;
    if (files.isEmpty())
        return {};
    QByteArray sums;
    for (const QString &name : std::as_const(files)) {
        QFile file(dir + "/" + name);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        sums += QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex();
    }
    return QString::fromLatin1(QCryptographicHash::hash(sums, QCryptographicHash::Sha256).toHex());
}

bool systemOld(const Options &o) {
    if (o.systemStamp.isEmpty() || !QFileInfo::exists(o.systemUnit))
        return false; // not installed: there is nothing old
    return systemFilesOld(o) || (o.foldersShut && o.foldersShut());
}

bool systemFilesOld(const Options &o) {
    if (o.systemStamp.isEmpty() || !QFileInfo::exists(o.systemUnit))
        return false;
    const QString wanted = systemRevision(o.systemDir);
    QFile stamp(o.systemStamp);
    const QString installed =
        stamp.open(QIODevice::ReadOnly) ? QString::fromLatin1(stamp.read(100)).trimmed() : QString();
    return !wanted.isEmpty() && installed != wanted;
}

QList<Item> offered(const Options &o, const Memory &memory, bool askRunning) {
    QList<Item> result;
    for (Item item : memory.offered()) {
        const QVersionNumber here = versionHere(o, item.kind, askRunning);
        if (!here.isNull()) {
            if (stableVersion(item.latest) <= here)
                continue;
            item.current = here.toString();
        }
        result << item;
    }
    if (unfinished(o)) // the window leads with it
        result.prepend(Item{"system", {},
                            systemFilesOld(o) ? QString() : engineStale(o) ? "restart" : "folders", false, {}, {}});
    return result;
}

QString howToUpdate(const Options &o, const Item &item) {
    if (item.kind == "engine")
        return Words::tr("Transmission %1 is out. Echo's engine comes with its package, so it arrives with a package "
                         "update: %2")
            .arg(item.latest, o.packageUpdate);
    return Words::tr("Echo %1 is available. Update it with your package manager: %2").arg(item.latest, o.packageUpdate);
}

bool engineStale(const Options &o) {
    if (o.packageUpdate.isEmpty())
        return false; // Echo's own updates restart the engine themselves
    const QFileInfo socket(o.socketFile);
    if (o.socketFile.isEmpty() || !socket.exists())
        return false; // not running
    // A package manager keeps a file's build time: when it was put here is the
    // time its entry last changed.
    for (const QString &path : {o.engineBinary, o.appBinary}) {
        const QDateTime put = QFileInfo(path).fileTime(QFileDevice::FileMetadataChangeTime);
        if (put.isValid() && socket.lastModified() < put)
            return true;
    }
    return false;
}

bool unfinished(const Options &o) {
    return systemOld(o) || engineStale(o);
}

QString packagedSystemFiles(const Options &o) {
    const QString bad = Words::tr("The system files aren't as the package installed them, so nothing was run. "
                                  "Reinstall the package");
    QStringList paths{o.systemDir, o.systemDir + "/share", o.systemDir + "/share/system"};
    const QDir share(o.systemDir + "/share/system");
    for (const QString &name : share.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
        paths << share.filePath(name);
    for (const QString &path : std::as_const(paths)) {
        const QFileInfo file(path);
        if (file.isSymLink() || !file.exists() || file.ownerId() != o.packageOwner
            || (file.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
            return bad;
    }
    return {};
}

QString sshKeyIn(const QByteArray &text) {
    static const QRegularExpression line("^((?:ssh-ed25519|sk-ssh-ed25519@openssh\\.com) [A-Za-z0-9+/]+={0,3})(?:\\s.*)?$",
                                         QRegularExpression::MultilineOption);
    return line.match(QString::fromUtf8(text)).captured(1);
}

bool allowedRemote(const QString &remote) {
    // git@host:path is ssh; a bare word before the colon needs a user or a dot,
    // so that http:, file: and ext:: aren't taken for hosts.
    static const QRegularExpression pattern(
        "^(?:(?:https|ssh)://[A-Za-z0-9_\\[]\\S*"
        "|(?:[A-Za-z0-9_][A-Za-z0-9_.-]*@[A-Za-z0-9][A-Za-z0-9_.-]*"
        "|[A-Za-z0-9][A-Za-z0-9_-]*(?:\\.[A-Za-z0-9_-]+)+):(?!:|//)\\S+)$");
    return pattern.match(remote).hasMatch();
}

namespace {

QByteArray readAll(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(4 << 20) : QByteArray();
}

bool writeAll(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.flush();
}

// git's name for an object, to check one without git.
QString objectId(const QByteArray &type, const QByteArray &data, qsizetype length) {
    QCryptographicHash hash(length == 64 ? QCryptographicHash::Sha256 : QCryptographicHash::Sha1);
    hash.addData(type + ' ' + QByteArray::number(data.size()) + '\0');
    hash.addData(data);
    return QString::fromLatin1(hash.result().toHex());
}

struct Entry {
    QByteArray mode;
    QString id;
    bool isFile() const { return mode == "100644" || mode == "100755"; }
};

QHash<QString, Entry> entriesOf(const QByteArray &tree, qsizetype idLength) {
    QHash<QString, Entry> entries;
    for (qsizetype at = 0; at < tree.size();) {
        const qsizetype space = tree.indexOf(' ', at), nul = tree.indexOf('\0', at);
        if (space < 0 || nul < space || nul + idLength / 2 >= tree.size())
            break;
        entries.insert(QString::fromUtf8(tree.mid(space + 1, nul - space - 1)),
                       {tree.mid(at, space - at), QString::fromLatin1(tree.mid(nul + 1, idLength / 2).toHex())});
        at = nul + 1 + idLength / 2;
    }
    return entries;
}

struct SignedTag {
    QString commit, name;
};

// Reads a tag object, if key signed it. Only an SSH signature counts, checked
// against that key alone: no git or gpg setting has a say.
bool signedTag(const Options &o, const QByteArray &tag, const QString &key, SignedTag *out) {
    const qsizetype at = tag.indexOf("\n-----BEGIN SSH SIGNATURE-----\n");
    if (at < 0 || key.isEmpty())
        return false;
    const QByteArray payload = tag.left(at + 1);
    QTemporaryDir dir;
    if (!dir.isValid() || !writeAll(dir.filePath("signers"), "echo-release namespaces=\"git\" " + key.toUtf8() + "\n")
        || !writeAll(dir.filePath("payload"), payload) || !writeAll(dir.filePath("signature"), tag.mid(at + 1)))
        return false;
    const Ran ran = o.run({"sh", "-c", "exec ssh-keygen -Y verify -f \"$1\" -I echo-release -n git -s \"$2\" <\"$3\"",
                           "sh", dir.filePath("signers"), dir.filePath("signature"), dir.filePath("payload")},
                          {"LC_ALL=C"}, 30000);
    if (ran.code != 0)
        return false;
    // The headers of what was signed, up to the message.
    for (const QByteArray &line : payload.left(payload.indexOf("\n\n") + 1).split('\n')) {
        if (line.startsWith("object "))
            out->commit = QString::fromLatin1(line.mid(7));
        else if (line.startsWith("tag "))
            out->name = QString::fromUtf8(line.mid(4));
        else if (line.startsWith("type ") && line != "type commit")
            return false;
    }
    return !out->commit.isEmpty() && !out->name.isEmpty();
}

QString treeOf(const QByteArray &commit) {
    return commit.startsWith("tree ") ? QString::fromLatin1(commit.mid(5, commit.indexOf('\n') - 5)) : QString();
}

} // namespace

QString verifyRelease(const Options &o, const Item &item, const QString &source, const QString &tag,
                      const QString &proof) {
    const auto object = [&](const QString &type, const QString &name) {
        const Ran ran = o.run({"git", "-C", source, "--no-replace-objects", "cat-file", type, name},
                              gitEnvironment(), 30000);
        return ran.code == 0 ? ran.out : QByteArray();
    };
    const QByteArray raw = object("tag", "refs/tags/" + tag);
    if (raw.isEmpty() || !raw.contains("-----BEGIN "))
        return Words::tr("The release's tag isn't signed, so it wasn't built");
    SignedTag release;
    if (!signedTag(o, raw, o.releaseKey, &release))
        return Words::tr("The release isn't signed with Echo's release key, so it wasn't built");
    if (release.name != tag || release.commit != item.commit || stableVersion(tag) != stableVersion(item.latest))
        return Words::tr("The signature is for another release than the tag names, so it wasn't built");
    if (sshKeyIn(object("blob", release.commit + ":share/echo-release.pub")).isEmpty())
        return Words::tr("The release carries no release key, so later ones couldn't be checked and it wasn't built");

    // What `update --finish` needs to check the system files again.
    const QByteArray commit = object("commit", release.commit);
    const qsizetype length = release.commit.size();
    bool kept = !commit.isEmpty() && writeAll(proof + "/tag", raw) && writeAll(proof + "/commit", commit);
    const auto keep = [&](const QString &id) {
        const QByteArray tree = id.isEmpty() ? QByteArray() : object("tree", id);
        kept = kept && !tree.isEmpty() && writeAll(proof + "/" + id, tree);
        return entriesOf(tree, length);
    };
    const QHash<QString, Entry> root = keep(treeOf(commit));
    if (root.contains("bin"))
        keep(root.value("bin").id);
    if (root.contains("share")) {
        const QHash<QString, Entry> share = keep(root.value("share").id);
        if (share.contains("system"))
            keep(share.value("system").id);
    }
    return kept ? QString() : Words::tr("The signed release couldn't be recorded, so it wasn't built");
}

QString verifiedSystemFiles(const Options &o, const QString &folder) {
    const QString missing = Words::tr("The signed release these system files came from is missing or damaged, so "
                                      "nothing was installed");
    const QString changed = Words::tr("Echo's system files were changed after they were downloaded, so nothing was "
                                      "installed");
    const QString proof = o.systemDir + "/proof";
    SignedTag release;
    if (!signedTag(o, readAll(proof + "/tag"), o.signedBy, &release)
        || stableVersion(release.name) != stableVersion(o.echoVersion))
        return missing;
    const qsizetype length = release.commit.size();
    const QByteArray commit = readAll(proof + "/commit");
    if (objectId("commit", commit, length) != release.commit)
        return missing;
    bool whole = true;
    const auto tree = [&](const QString &id) {
        static const QRegularExpression hex("^[0-9a-f]{40,64}$");
        const QByteArray data = hex.match(id).hasMatch() ? readAll(proof + "/" + id) : QByteArray();
        whole = whole && objectId("tree", data, length) == id;
        return whole ? entriesOf(data, length) : QHash<QString, Entry>();
    };
    const QHash<QString, Entry> root = tree(treeOf(commit));
    const QHash<QString, Entry> system = tree(tree(root.value("share").id).value("system").id);
    if (!whole || system.isEmpty())
        return missing;
    QStringList staged = QDir(o.systemDir + "/share/system").entryList(QDir::AllEntries | QDir::Hidden
                                                                       | QDir::System | QDir::NoDotAndDotDot);
    QStringList wanted = system.keys();
    staged.sort();
    wanted.sort();
    if (staged != wanted)
        return changed;
    const auto copy = [&](const QString &name, const Entry &entry) {
        const QByteArray data = readAll(o.systemDir + "/" + name);
        return entry.isFile() && objectId("blob", data, length) == entry.id && writeAll(folder + "/" + name, data);
    };
    for (const QString &name : std::as_const(wanted)) {
        if (!copy("share/system/" + name, system.value(name)))
            return changed;
    }
    return QString();
}

bool install(const Options &o, const Item &item, const std::function<void(const Progress &)> &report) {
    const Job job{o, item, report};
    if (!o.packageUpdate.isEmpty()) // never around the package manager
        return job.fail(howToUpdate(o, item));
    std::shared_ptr<void> running;
    for (int i = 0; i < 20 && !(running = lockFile(o.stateDir + "/update.lock", LOCK_EX)); ++i)
        QThread::msleep(100);
    if (!running)
        return false; // another is at it and writes its own progress
    finishInterrupted(o, report);
    // Never a downgrade, whatever was remembered.
    if (stableVersion(item.latest).isNull() || stableVersion(item.latest) <= stableVersion(item.current))
        return job.fail(Words::tr("That isn't a newer version"));
    const bool ok = item.kind == "engine" ? job.engine() : item.kind == "echo" && job.echo();
    QDir(job.workDir()).removeRecursively();
    return ok;
}

bool place(const QString &fresh, const QString &target) {
    const QString staged = target + ".new", previous = target + ".previous";
    QFile::remove(staged);
    if (!QFile::copy(fresh, staged))
        return false;
    QFile file(staged);
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup
                        | QFile::ReadOther | QFile::ExeOther);
    if (!file.open(QIODevice::ReadOnly) || ::fsync(file.handle()) != 0)
        return false;
    file.close();
    QFile::remove(previous);
    // A second name for the old file, so target is never missing.
    if (QFileInfo::exists(target) && ::link(QFile::encodeName(target).constData(),
                                            QFile::encodeName(previous).constData()) != 0)
        return false;
    return ::rename(QFile::encodeName(staged).constData(), QFile::encodeName(target).constData()) == 0;
}

bool rollBack(const QString &target) {
    return ::rename(QFile::encodeName(target + ".previous").constData(), QFile::encodeName(target).constData()) == 0;
}

std::shared_ptr<void> holdForJob(const QString &configDir, bool exclusive) {
    return lockFile(configDir + "/job.lock", exclusive ? LOCK_EX : LOCK_SH);
}

} // namespace Update

// ---- The QML singleton -------------------------------------------------------

Updates::Updates(QObject *parent) : QObject(parent) {
    m_scenario = qEnvironmentVariable("ECHO_APP_UPDATES");
    // Pretend data, and a screenshot run, never go near the network.
    if (m_scenario.isEmpty()
        && (qEnvironmentVariableIsSet("ECHO_APP_FAKE") || qEnvironmentVariableIsSet("OMARCHY_LOOK_SCREENSHOT")))
        m_scenario = "current";
    if (m_scenario.isEmpty())
        m_options = Update::Options::fromEnvironment();
    begin();
}

Updates::Updates(const Update::Options &options, const QString &scenario, QObject *parent)
    : QObject(parent), m_options(options), m_scenario(scenario) {
    begin();
}

Updates *Updates::create(QQmlEngine *, QJSEngine *) {
    static Updates *instance = nullptr;
    if (!instance) {
        instance = new Updates(QCoreApplication::instance());
        // After the window has had its turn.
        QTimer::singleShot(3000, instance, &Updates::checkIfDue);
    }
    QJSEngine::setObjectOwnership(instance, QJSEngine::CppOwnership);
    return instance;
}

QStringList Updates::scenarios() {
    return {"current", "checking", "available", "security", "not-set-up", "building", "waiting", "ready", "failed", "system"};
}

QString Updates::stateName(State state) {
    static const char *const names[] = {"idle", "checking", "available", "building", "ready", "failed"};
    return names[state];
}

void Updates::begin() {
    launch = [this](const QString &kind) {
        return Update::startInstaller(m_options.appBinary, kind == "recover" ? QStringList{"--recover"}
                                                                             : QStringList{"--install", kind});
    };
    connect(&m_follow, &QTimer::timeout, this, &Updates::follow);
    connect(&m_system, &QTimer::timeout, this, [this] {
        if (!Update::unfinished(m_options))
            show(Update::Memory::load(m_options));
    });
    if (!m_scenario.isEmpty())
        return fake(m_scenario);
    m_enabled = m_options.enabled();
    show(Update::Memory::load(m_options));
    Update::Progress progress;
    if (Update::readProgress(m_options, &progress)
        && (progress.phase == Update::Progress::Building || progress.phase == Update::Progress::Waiting)
        && !lockFile(m_options.stateDir + "/update.lock", LOCK_EX)) {
        // An install left running by an earlier window is picked up again.
        m_job = progress.kind;
        m_follow.start(followMs);
        follow();
    } else if (Update::interrupted(m_options)) {
        // Cut off part way: verified, or put back, before anything else.
        start("recover", readJson(m_options.stateDir + "/swap.json").value("kind").toString(),
              Words::tr("Finishing an interrupted update"));
    }
}

// Runs the installing process for what is "install"ed, and follows its job.
void Updates::start(const QString &what, const QString &kind, const QString &text) {
    m_job = kind;
    m_state = Building;
    m_text = text;
    emit changed();
    Update::writeProgress(m_options, {Update::Progress::Building, kind, {}, m_text});
    if (!launch(what)) {
        m_state = Failed;
        m_text = Words::tr("Couldn't start the update");
        emit changed();
        return;
    }
    m_unheld.invalidate();
    m_follow.start(followMs);
}

QVariantList Updates::items() const {
    QVariantList list;
    for (const Update::Item &item : m_items)
        list << QVariantMap{{"kind", item.kind}, {"current", item.current}, {"latest", item.latest},
                            {"security", item.security}, {"notesUrl", item.notesUrl}};
    return list;
}

// What the window offers. The running engine is asked off this thread: one that
// hangs mustn't freeze the window.
void Updates::list(const Update::Memory &memory) {
    m_items = Update::offered(m_options, memory, false);
    if (std::none_of(m_items.begin(), m_items.end(), [](const Update::Item &i) { return i.kind == "engine"; }))
        return;
    const Update::Options options = m_options;
    OffThread::run(this, [options] {
        Update::EngineView view;
        return options.view(&view) ? view.version : QString();
    }, [this](const QString &running) {
        const QVersionNumber here = Update::stableVersion(running);
        const auto there = [&](const Update::Item &i) {
            return i.kind == "engine" && !here.isNull() && Update::stableVersion(i.latest) <= here;
        };
        if (!m_items.removeIf(there))
            return;
        if (m_items.isEmpty() && m_state == Available)
            m_state = Idle;
        emit changed();
    });
}

void Updates::show(const Update::Memory &memory) {
    list(memory);
    const bool system = !m_items.isEmpty() && m_items.first().kind == "system";
    if (!system)
        m_system.stop();
    else if (!m_system.isActive())
        m_system.start(3000);
    m_echoSetUp = memory.echo != Update::Status::NotSetUp;
    m_checked = memory.engine == Update::Status::Ok;
    if (m_state != Building && m_state != Ready) {
        m_state = m_items.isEmpty() ? Idle : Available;
        m_text = !system ? QString()
            : m_items.first().latest == "folders"
            ? Words::tr("Echo's engine isn't allowed into your folders yet. Choose Allow folders to let it in")
            : m_items.first().latest == "restart"
            ? Words::tr("Echo was updated. Finish the update to restart its engine")
            : Words::tr("Echo's system files need updating. Finish the update to install them");
    }
    emit changed();
}

void Updates::setEnabled(bool enabled) {
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    if (m_scenario.isEmpty()) {
        const QString path = m_options.configDir + "/updates.json";
        QJsonObject config = readJson(path);
        config.insert("enabled", enabled);
        writeJson(path, config);
    }
    emit changed();
}

void Updates::checkIfDue() {
    if (m_scenario.isEmpty() && m_enabled && Update::Memory::load(m_options).due(m_options.now()))
        check();
}

void Updates::check() {
    if (m_state == Checking || m_follow.isActive())
        return;
    if (!m_scenario.isEmpty())
        return fake(m_scenario);
    const State before = m_state;
    m_state = Checking;
    emit changed();
    const Update::Options options = m_options;
    OffThread::run(this, [options] { return Update::checkAndRemember(options); }, [this, before](const Update::Memory &m) {
        if (m_state != Checking)
            return;
        m_state = before == Ready ? Ready : Idle;
        show(m);
    });
}

void Updates::install(const QString &kind) {
    if (m_state == Building || m_state == Checking || m_follow.isActive()
        || std::none_of(m_items.begin(), m_items.end(), [&](const Update::Item &i) { return i.kind == kind; }))
        return;
    if (kind == "system") {
        const auto it = std::find_if(m_items.begin(), m_items.end(),
                                     [](const Update::Item &i) { return i.kind == "system"; });
        const QString latest = it != m_items.end() ? it->latest : QString();
        if (latest == "folders")
            return;
        if (latest == "restart") {
            if (m_scenario.isEmpty()) {
                const bool opened = m_options.terminal
                    && m_options.terminal({m_options.appBinary, "update", "--finish"});
                m_text = opened ? Words::tr("A terminal was opened to finish the update")
                                : Words::tr("Run this in a terminal to finish the update: %1 update --finish")
                                      .arg(m_options.appBinary);
                emit changed();
            }
            return;
        }
        if (m_scenario.isEmpty()) {
            if (!m_options.packageUpdate.isEmpty()) {
                m_text = Words::tr("Reinstall Echo with your package manager to update its system files: %1")
                             .arg(m_options.packageUpdate);
            } else {
                m_text = Words::tr("Rebuild and reinstall Echo to update its system files: "
                                   "sudo cmake --install build --prefix /usr");
            }
            emit changed();
        }
        return;
    }
    if (m_scenario.isEmpty() && packaged()) {
        // Said, not done: the package manager's job.
        for (const Update::Item &item : std::as_const(m_items)) {
            if (item.kind != kind)
                continue;
            m_state = Ready;
            m_text = Update::howToUpdate(m_options, item);
            emit changed();
        }
        return;
    }
    if (!m_scenario.isEmpty()) {
        m_job = kind;
        m_state = Building;
        m_text = Words::tr("Starting the update");
        emit changed();
        QTimer::singleShot(800, this, [this] { fake("ready"); });
        return;
    }
    // Another window or the command line is at it: its progress is left alone
    // and followed.
    if (!lockFile(m_options.stateDir + "/update.lock", LOCK_EX)) {
        Update::Progress progress;
        m_job = Update::readProgress(m_options, &progress) ? progress.kind : kind;
        m_state = Building;
        m_text = Words::tr("Another update is running");
        emit changed();
        m_unheld.invalidate();
        m_follow.start(followMs);
        return;
    }
    start(kind, kind, Words::tr("Starting the update"));
}

void Updates::follow() {
    Update::Progress progress;
    const bool read = Update::readProgress(m_options, &progress);
    const bool held = !lockFile(m_options.stateDir + "/update.lock", LOCK_SH);
    if (read && held)
        m_job = progress.kind; // whoever holds the lock is who writes
    const bool mine = read && progress.kind == m_job;
    const bool unfinished = !mine || progress.phase == Update::Progress::Building
        || progress.phase == Update::Progress::Waiting;
    // Unfinished, and no process holding the lock: it never started or it died.
    if (!unfinished || held) {
        m_unheld.invalidate();
    } else if (!m_unheld.isValid()) {
        m_unheld.start();
    } else if (m_unheld.elapsed() > followGraceMs) {
        progress = {Update::Progress::Failed, m_job, {}, Words::tr("The update was interrupted")};
        Update::writeProgress(m_options, progress);
    }
    if (progress.kind != m_job)
        return;
    m_text = progress.text;
    switch (progress.phase) {
    case Update::Progress::Building: m_state = Building; break;
    case Update::Progress::Waiting: m_state = Ready; break;
    case Update::Progress::NeedsRestart: m_state = Ready; break;
    case Update::Progress::Failed: m_state = Failed; break;
    case Update::Progress::Done: m_state = Idle; break;
    }
    if (progress.phase != Update::Progress::Building && progress.phase != Update::Progress::Waiting) {
        m_follow.stop();
        Update::Memory memory = Update::Memory::load(m_options);
        if (progress.phase != Update::Progress::Failed) {
            memory.items.removeIf([this](const Update::Item &i) { return i.kind == m_job; });
            memory.save(m_options);
        }
        // What is left to do, the system files included. A failure stays said.
        if (progress.phase == Update::Progress::Failed) {
            list(memory);
            emit changed();
            return;
        }
        show(memory);
        if (m_state == Idle && !m_items.isEmpty())
            m_state = Available;
    }
    emit changed();
}

void Updates::skip(const QString &kind, const QString &version) {
    // The system files can't be skipped: Echo isn't up to date without them.
    const auto matches = [&](const Update::Item &i) { return i.kind == kind && kind != "system" && i.latest == version; };
    if (m_state == Building || std::none_of(m_items.begin(), m_items.end(), matches))
        return;
    if (m_scenario.isEmpty()) {
        Update::Memory memory = Update::Memory::load(m_options);
        memory.skipped << kind + " " + version;
        memory.save(m_options);
    }
    m_items.removeIf(matches);
    if (m_items.isEmpty() && (m_state == Available || m_state == Failed)) {
        m_state = Idle;
        m_text.clear();
    }
    emit changed();
}

void Updates::fake(const QString &scenario) {
    const Update::Item engine{"engine", "4.1.5", "4.1.6", scenario == "security",
                              "https://github.com/transmission/transmission/releases/tag/4.1.6", {}};
    const Update::Item echo{"echo", "0.1.3", "0.2.0", false, {}, {}};
    m_echoSetUp = scenario != "not-set-up";
    m_checked = scenario != "checking";
    m_items.clear();
    m_text.clear();
    m_state = Idle;
    if (scenario == "checking") {
        m_state = Checking;
    } else if (scenario == "available" || scenario == "security") {
        m_items = {echo, engine};
        m_state = Available;
    } else if (scenario == "building") {
        m_items = {engine};
        m_state = Building;
        m_text = Words::tr("Building the engine");
    } else if (scenario == "waiting") {
        m_items = {engine};
        m_state = Ready;
        m_text = Words::tr("Will update when the current job finishes");
    } else if (scenario == "ready") {
        m_state = Ready;
        m_text = Words::tr("Restart Echo to use version %1").arg(echo.latest);
    } else if (scenario == "system") {
        m_items = {Update::Item{"system", {}, {}, false, {}, {}}};
        m_state = Available;
        m_text = Words::tr("Echo's system files need updating. Finish the update to install them");
    } else if (scenario == "failed") {
        m_items = {engine};
        m_state = Failed;
        m_text = Words::tr("The new engine didn't work, so the old one was put back");
    }
    emit changed();
}

// ---- The command line --------------------------------------------------------

int Update::finish(const Update::Options &options, QTextStream &out, QTextStream &err) {
    // From a signed release, what runs is a fresh copy of exactly what was
    // signed.
    QTemporaryDir checked;
    QString from = options.systemDir;
    if (!Update::systemFilesOld(options) && Update::engineStale(options)) {
        const Update::Item item{"system", {}, {}, false, {}, {}};
        const std::function<void(const Update::Progress &)> say = [&](const Update::Progress &progress) {
            out << progress.text << Qt::endl;
        };
        return Job{options, item, say}.restartStale() ? 0 : 1;
    }
    if (!options.packageUpdate.isEmpty()) {
        const QString problem = Update::packagedSystemFiles(options);
        if (!problem.isEmpty()) {
            err << problem << Qt::endl;
            return 1;
        }
        out << Words::tr("These files came with the installed package.") << Qt::endl;
    } else if (options.signedBy.isEmpty()) {
        out << Words::tr("This copy of Echo was built by hand: these are your build's own files, not a release "
                         "Echo checked.")
            << Qt::endl;
    } else {
        const QString problem = Update::verifiedSystemFiles(options, checked.path());
        if (!problem.isEmpty()) {
            err << problem << Qt::endl;
            return 1;
        }
        from = checked.path();
        out << Words::tr("These files match the signed release.") << Qt::endl;
    }
    if (!options.packageUpdate.isEmpty()) {
        err << Words::tr("Reinstall Echo with your package manager to update its system files: %1")
                   .arg(options.packageUpdate)
            << Qt::endl;
    } else {
        err << Words::tr("Rebuild and reinstall Echo to update its system files: "
                         "sudo cmake --install build --prefix /usr")
            << Qt::endl;
    }
    return 1;
}

int runUpdateCommand(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    app.setApplicationName("echo-torrent");
    app.setApplicationVersion("1.2.1"); // main.cpp's describe()
    Translator translator;
    app.installTranslator(&translator);
    QStringList arguments = app.arguments().mid(1);
    arguments.removeFirst(); // "update"
    QTextStream out(stdout), err(stderr);
    const bool json = arguments.removeAll("--json") > 0;

    if (arguments == QStringList{"--check"}) {
        const Update::Options options = Update::Options::fromEnvironment();
        const Update::Memory memory = Update::checkAndRemember(options);
        const QList<Update::Item> offered = Update::offered(options, memory);
        const bool system = Update::systemOld(options);
        const bool packaged = !options.packageUpdate.isEmpty();
        const bool stale = Update::engineStale(options);
        QJsonArray items;
        for (const Update::Item &item : offered) {
            items << QJsonObject{{"kind", item.kind}, {"current", item.current}, {"latest", item.latest},
                                 {"security", item.security}, {"notesUrl", item.notesUrl}};
        }
        if (json) {
            out << QJsonDocument(QJsonObject{{"echo", Update::statusName(memory.echo)},
                                             {"engine", Update::statusName(memory.engine)},
                                             {"systemFiles", system ? "old" : "current"},
                                             {"packaged", packaged},
                                             {"howToUpdate", options.packageUpdate},
                                             {"items", items}})
                       .toJson(QJsonDocument::Compact)
                << Qt::endl;
        } else {
            bool engine = false;
            for (const Update::Item &item : offered) {
                if (item.kind == "system")
                    continue;
                engine = engine || item.kind == "engine";
                out << item.kind << " " << item.current << " -> " << item.latest
                    << (item.security ? " (security)" : "") << " " << item.notesUrl << Qt::endl;
                if (packaged)
                    out << Update::howToUpdate(options, item) << Qt::endl;
            }
            if (engine) {
                out << Words::tr("Transmission's maintainers don't sign 4.1 releases: only GitHub does, which says a "
                                 "release was made on GitHub, not who approved it.")
                    << Qt::endl;
            }
            if (system) {
                out << (Update::systemFilesOld(options)
                            ? Words::tr("Echo's system files need updating. Finish the update to install them")
                            : Words::tr("Echo's engine isn't allowed into your folders yet. Choose Allow folders to let it in"))
                    << Qt::endl;
            } else if (stale) {
                out << Words::tr("Echo was updated. Finish the update to restart its engine") << Qt::endl;
            }
            out << "echo: " << Update::statusName(memory.echo) << ", engine: " << Update::statusName(memory.engine)
                << Qt::endl;
        }
        return 0;
    }
    if (arguments == QStringList{"--recover"}) {
        const Update::Options options = Update::Options::fromEnvironment();
        return Update::recover(options,
                               [&](const Update::Progress &progress) {
                                   Update::writeProgress(options, progress);
                                   out << progress.text << Qt::endl;
                               })
            ? 0
            : 1;
    }
    if (arguments == QStringList{"--finish"}) {
        // In the user's terminal: the installer says what it writes, asks, and
        // uses sudo itself.
        const Update::Options options = Update::Options::fromEnvironment();
        return Update::finish(options, out, err);
    }
    if (arguments.size() == 2 && arguments[0] == "--install"
        && (arguments[1] == "echo" || arguments[1] == "engine")) {
        const Update::Options options = Update::Options::fromEnvironment();
        if (!options.packageUpdate.isEmpty()) {
            err << Words::tr("This copy of Echo is updated by your package manager: %1").arg(options.packageUpdate)
                << Qt::endl;
            return 1;
        }
        // A job that is running keeps its progress to itself.
        if (!lockFile(options.stateDir + "/update.lock", LOCK_EX)) {
            err << Words::tr("Another update is running") << Qt::endl;
            return 1;
        }
        for (const Update::Item &item : Update::Memory::load(options).offered()) {
            if (item.kind != arguments[1])
                continue;
            return Update::install(options, item,
                                   [&](const Update::Progress &progress) {
                                       Update::writeProgress(options, progress);
                                       out << progress.text << Qt::endl;
                                   })
                ? 0
                : 1;
        }
        err << "Nothing newer is known. Run: echo-torrent update --check" << Qt::endl;
        Update::writeProgress(options, {Update::Progress::Failed, arguments[1], {}, Words::tr("Nothing newer is known")});
        return 1;
    }
    err << "echo-torrent update --check [--json]\necho-torrent update --install echo|engine\necho-torrent update --recover | --finish\n";
    return 1;
}
