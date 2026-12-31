// Looking for newer versions of Echo and of its engine, and installing one when
// the user asks. Nothing is ever installed by itself.
//
// - A check asks GitHub for Transmission's releases and Echo's own git remote
//   for its tags, with nothing about the user or the machine in either.
// - An install runs in a process of its own (`echo-torrent update --install`), so a
//   closed window doesn't cut it short: build from checked source, try the new
//   binary, swap it in with a rename, and put the old one back if it won't run.
// - The engine's source comes from the official repository at one commit,
//   through engine/fetch-source.py, which bin/update-engine uses too.
// - A packaged copy (built with ECHO_TORRENT_PACKAGE_UPDATE) installs nothing,
//   ever: that is the package manager's. It only says that there is a newer
//   version, and how to get it. "Finish update" then installs the system files
//   the package brought, or restarts an engine the upgrade left behind.
//
// Everything that reaches outside is a std::function in Options, so tests put
// fakes there. The QML singleton Updates is at the end.
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVersionNumber>
#include <functional>
#include <memory>
#include <qqmlregistration.h>

class QJSEngine;
class QQmlEngine;

namespace Update {

// "4.1.5" or "v4.1.5" alone; null for anything else, so betas and release
// candidates never count.
QVersionNumber stableVersion(const QString &tag);

enum class Status { Ok, NotSetUp, Offline, RateLimited, Failed };
QString statusName(Status status);

struct Item {
    QString kind; // "echo" or "engine"
    QString current;
    QString latest;
    bool security = false;
    QString notesUrl; // made here from the version, never taken from a release
    QString commit;   // the tagged commit; engine: as first seen for this version
    QJsonObject toJson() const;
    static Item fromJson(const QJsonObject &object);
};

struct Found {
    Status echo = Status::NotSetUp;
    Status engine = Status::NotSetUp;
    QList<Item> items;
};

struct Reply {
    int status = 0; // 0: no network
    QByteArray body;
};

struct Ran {
    int code = -1; // -1: it didn't start or didn't finish
    QByteArray out, err;
    bool timedOut = false; // it was still going at its limit and was stopped
};

struct Torrent {
    QString hash, folder;
    bool paused = false;
    bool failed = false; // a local error: the drive, a file
    bool pending = false; // a magnet still waiting for its file list
};

struct EngineView {
    QString version;
    QList<Torrent> torrents;
};

struct Options {
    QString stateDir;     // updates.json, the job's progress, the lock
    QString configDir;    // Echo's; updates.json there holds the user's choices
    QString cacheDir;     // the fetched git objects and build folders
    QString engineBinary; // the installed engine
    QString appBinary;    // the installed echo-torrent
    QString echoRemote;
    // Echo's releases are git tags signed with one SSH key. releaseKey is the
    // public half this copy trusts for updates; signedBy the key that verified
    // the release this copy was installed from, empty for one built by hand.
    QString releaseKey;
    QString signedBy;
    QString recipeDir;    // build-engine.cmake, fetch-source.py and keys/
    QString echoVersion;
    // The parts of Echo that need root: share/system/ (echo-lock and its units),
    // and what it left behind the last time it was run.
    QString systemDir;
    QString systemStamp;      // the revision installed
    QString systemUnit;       // the engine's unit file: there once installed
    QString unit;             // the engine's system unit, empty without one
    QStringList startCommand; // starts the engine when there is no unit

    std::function<Reply(const QUrl &url)> get;
    // environment holds "NAME=value" additions.
    std::function<Ran(const QStringList &command, const QStringList &environment, int timeoutMs)> run;
    std::function<qint64()> now; // seconds
    std::function<bool()> busy;  // a drive fill or a move is running
    // False if the engine doesn't answer.
    std::function<bool(EngineView *view)> view;
    // Opens a terminal running command, for the step that asks for a password.
    std::function<bool(const QStringList &command)> terminal;
    std::function<QString()> startProblem; // why the engine couldn't be started
    // A folder Echo uses is one the installed engine isn't let into.
    std::function<bool()> foldersShut;
    // Stands in for verifyRelease() below; empty for the real one.
    std::function<QString(const QString &source, const QString &tag, const QString &proof)> verify;
    // Empty if the new engine does what it must, else why not.
    std::function<QString(const QString &binary, const QString &version)> tryEngine;

    // The package manager's command that updates a packaged copy, compiled in;
    // empty for a copy built from source, which updates itself.
    QString packageUpdate;
    QString socketFile;    // the engine's socket, made anew at each of its starts
    uint packageOwner = 0; // who a package's files belong to

    int waitMs = 10000;       // between looks at a running fill or move
    int longestWaitMs = 24 * 3600 * 1000;
    int answerMs = 30000;     // for a started engine to show the same torrents
    // Hard limits: a step still going then is stopped and the update fails.
    int fetchMs = 30 * 60 * 1000; // fetching the source and checking its signature
    int buildMs = 60 * 60 * 1000;  // building it

    // The real things. Blocking: call them off the GUI thread.
    static Options fromEnvironment();
    bool enabled() const; // checking on start is not switched off
};

// The "type base64" of the SSH public key in text, empty if there is none.
QString sshKeyIn(const QByteArray &text);

// Where Echo's updates may come from: https or ssh.
bool allowedRemote(const QString &remote);

// Empty if tag, in the clone at source, is signed by options.releaseKey and
// names the commit and version of item; proof then gets what
// verifiedSystemFiles() needs later. Else why not, in plain words.
QString verifyRelease(const Options &options, const Item &item, const QString &source, const QString &tag,
                      const QString &proof);

// Checks the downloaded system files against the signed release this copy was
// installed from, and writes the very bytes checked into folder. Empty, or why
// not.
QString verifiedSystemFiles(const Options &options, const QString &folder);

// Runs command, away from any terminal. At timeoutMs it and everything it
// started are killed.
Ran runProcess(const QStringList &command, const QStringList &environment, int timeoutMs);

// The remote without a user name or password in an http(s) address, and without
// a password in any other. Signing in is git's credential helper's business.
QString withoutCredentials(const QString &remote);

// Asks both places. Blocking.
Found check(const Options &options);

// What identifies the system files in dir; empty if it holds none.
QString systemRevision(const QString &dir);
// In a packaged copy, how to get item: nothing here installs it.
QString howToUpdate(const Options &options, const Item &item);
// A packaged copy whose engine has run since before its files were replaced.
bool engineStale(const Options &options);
// Something is left for "Finish update": old system files, shut folders, or a
// stale engine.
bool unfinished(const Options &options);
// Empty if the system files a package brought are its owner's alone to write,
// else why they aren't run.
QString packagedSystemFiles(const Options &options);

// The installed system files are not the ones this Echo goes with, or were
// written for other folders than Echo now uses.
bool systemOld(const Options &options);
// The first of those alone.
bool systemFilesOld(const Options &options);

// The body of `echo-torrent update --finish`.
int finish(const Options &options, QTextStream &out, QTextStream &err);

// The last check, what was skipped, and when.
struct Memory {
    qint64 checkedAt = 0;
    QList<Item> items;
    QStringList skipped; // "engine 4.1.6"
    // The commit each release's tag first named, by "engine 4.1.6": a tag that
    // later names another is refused.
    QHash<QString, QString> commits;
    Status echo = Status::NotSetUp, engine = Status::NotSetUp;

    static Memory load(const Options &options);
    bool save(const Options &options) const;
    bool due(qint64 now) const; // a day has passed
    // Those still newer than what runs, and not skipped.
    QList<Item> offered() const;
};
// A check that remembers what it found. Offline, it keeps the earlier answer.
Memory checkAndRemember(const Options &options);

struct Progress {
    enum Phase { Building, Waiting, Done, NeedsRestart, Failed };
    Phase phase = Building;
    QString kind, version, text;
};
QString phaseName(Progress::Phase phase);
// The job's progress file, as the installing process writes it.
void writeProgress(const Options &options, const Progress &progress);
bool readProgress(const Options &options, Progress *progress);

// Builds, tries and swaps in one item. Blocking, for minutes.
bool install(const Options &options, const Item &item, const std::function<void(const Progress &)> &report);

// Puts a new binary in target's place with a rename, keeping the old one as
// target.previous. rollBack renames it back.
bool place(const QString &fresh, const QString &target);
bool rollBack(const QString &target);

// Held by whatever must not have the engine restarted under it (a move), and
// exclusively by the engine swap. Null if the other side holds it.
std::shared_ptr<void> holdForJob(const QString &configDir, bool exclusive = false);

// What of memory's offers is still newer than what is installed and running,
// and, when the system files are old, a "system" item: finishing that is an
// offer too, and Echo is not up to date without it.
QList<Item> offered(const Options &options, const Memory &memory, bool askRunning = true);

// An update was cut off part way (power, a kill) and nobody is at it.
bool interrupted(const Options &options);
// Verifies what such an update left, or puts the old version back. Does
// nothing if there is none, or an update is running.
bool recover(const Options &options, const std::function<void(const Progress &)> &report);
// Starts `echo-torrent update --recover` on its own if there is something to do.
void recoverInBackground();

} // namespace Update

// The QML singleton. state says what to show; items are maps of kind, current,
// latest, security and notesUrl. All text from outside is plain.
class Updates : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(State state READ state NOTIFY changed)
    Q_PROPERTY(QVariantList items READ items NOTIFY changed)
    Q_PROPERTY(QString progressText READ progressText NOTIFY changed)
    // False while Echo has no git remote to look at.
    Q_PROPERTY(bool echoSetUp READ echoSetUp NOTIFY changed)
    // The last look at the engine's releases got its answer.
    Q_PROPERTY(bool checked READ checked NOTIFY changed)
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    // A copy a package manager owns: nothing is installed from here.
    Q_PROPERTY(bool packaged READ packaged CONSTANT)

public:
    // Ready: built and waiting for a job to finish, or installed and waiting
    // for Echo to be restarted; progressText says which.
    enum State { Idle, Checking, Available, Building, Ready, Failed };
    Q_ENUM(State)

    // No default argument: a default-constructible singleton would be built by
    // the QML engine without create(), and so never look.
    explicit Updates(QObject *parent);
    // scenario: a fake, one of scenarios(); empty for what options say.
    Updates(const Update::Options &options, const QString &scenario, QObject *parent = nullptr);
    // What the QML engine calls: the app's own, or one made now, which then
    // looks for updates if a day has passed. ECHO_APP_UPDATES=<scenario> or
    // ECHO_APP_FAKE make it a fake.
    static Updates *create(QQmlEngine *, QJSEngine *);
    static QStringList scenarios();

    State state() const { return m_state; }
    QVariantList items() const;
    QString progressText() const { return m_text; }
    bool echoSetUp() const { return m_echoSetUp; }
    bool checked() const { return m_checked; }
    bool enabled() const { return m_enabled; }
    bool packaged() const { return !m_options.packageUpdate.isEmpty(); }
    void setEnabled(bool enabled);
    static QString stateName(State state);

    Q_INVOKABLE void check();
    Q_INVOKABLE void install(const QString &kind);
    Q_INVOKABLE void skip(const QString &kind, const QString &version);
    // The start-up check: only if switched on and a day has passed.
    void checkIfDue();

    // Starts the installing process; tests put their own here.
    std::function<bool(const QString &kind)> launch;
    int followMs = 500; // how often the job's progress is read
    int followGraceMs = 15000; // an install nobody holds for this long has died

signals:
    void changed();

private:
    void begin();
    void show(const Update::Memory &memory);
    void list(const Update::Memory &memory);
    void start(const QString &what, const QString &kind, const QString &text);
    void follow();
    void fake(const QString &scenario);

    Update::Options m_options;
    QString m_scenario;
    State m_state = Idle;
    QList<Update::Item> m_items;
    QString m_text;
    QString m_job; // the kind being installed
    QElapsedTimer m_unheld;
    QTimer m_system; // looks whether the system files were brought up to date
    bool m_echoSetUp = false;
    bool m_checked = false;
    bool m_enabled = true;
    QTimer m_follow;
};

// `echo-torrent update --check [--json]`, `--install echo|engine`, `--recover` and
// `--finish`; arguments are those after "update".
int runUpdateCommand(int argc, char *argv[]);
