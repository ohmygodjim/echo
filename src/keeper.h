// The helper, `echo-torrent prepare`: what has to go on whether or not a window is
// open. It is one systemd user service (share/echo-torrent-prepare.service.in),
// enabled from login by bin/install-system and started by the window if it
// isn't running. With nothing to do it sleeps until the engine's folder
// appears, a job is queued or a drive comes or goes. One started for a moved
// configuration (tests, development) leaves instead.
//
// - Readies torrents on drives without sparse files (prepare.h): waits for a
//   magnet's metadata and the daemon's check, fills a batch at a time, then
//   starts the torrent.
// - Looks after unpluggable drives: when one goes, what was running on it is
//   stopped and remembered; when the same filesystem is back it is checked and
//   resumed.
//
// It waits for each answer, since it has nothing else to do, and it only ever
// stops, checks, moves out of the staging folder or starts a torrent. The one
// thing it adds is what was opened and is still waiting (pending.h).
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QObject>
#include <QFileInfo>
#include <memory>

#include "drive.h"
#include "names.h"
#include "prepare.h"
#include "rpcclient.h"
#include "rpcoptions.h"

class Keeper : public QObject {
    Q_OBJECT

public:
    explicit Keeper(const RpcOptions &options, QObject *parent = nullptr);
    ~Keeper() override;

    // False if another helper is already at it.
    bool lock();
    // One round, at most one batch of zeros. Returns how long to wait before
    // the next, in milliseconds.
    int step();
    // Whether there is anything to stay for.
    bool needed() const { return m_needed; }
    // How long one that stays may sleep after a round that asked for `wait`:
    // anything that changes what there is to do wakes it sooner.
    int rest(int wait) const;
    // Rounds. One that doesn't stay returns when there has been nothing to
    // stay for, for half a minute.
    int run();
    // Reads the options again after echo-torrent.json has changed, for one that
    // stays.
    std::function<RpcOptions()> reload;

private:
    // What was running on a drive the last time it was there.
    struct Seen {
        QString uuid;
        int id = 0;
        QStringList active;
    };
    struct Filling {
        QString hash;
        QString file; // relative to the torrent's folder
        QString uuid; // of the drive it was opened on
        std::unique_ptr<Prepare::Append> append;
        qint64 rate = 0;
    };
    // A torrent whose files are waiting to be filled.
    struct Candidate {
        QString hash;
        QString folder;
        QList<std::pair<QString, qint64>> files; // still short, with their final size
        qint64 done = 0;
        qint64 total = 0;
        qint64 need = 0;
        QString key; // of what it was made from
    };

    RpcReply call(const QString &method, const QJsonObject &params);
    // Hands the engine what was opened while it couldn't take it (pending.h).
    void deliver();
    void takeHeld();
    void eject();
    // What became of one drive: a phase of Prepare::Eject, and its detail.
    std::pair<QString, QString> ejectDrive(const QString &mount);
    // lateData is set if a web seed may still be answering for one of them.
    bool pauseDrive(const QString &mount, bool &lateData);
    void restartEngine();
    void checkAgain(const QString &mount, const QList<QJsonObject> &torrents);
    void guardDrives(const QJsonArray &torrents);
    bool eligible(const QJsonObject &torrent) const;
    void triage(const Prepare::Job &job, const QJsonObject &torrent, QList<Candidate> *candidates);
    Candidate plan(const Prepare::Job &job, const QJsonObject &torrent) const;
    bool fill(Candidate &candidate);
    void start(const QString &hash);
    void fail(const QString &hash, const QString &why);
    bool mayStart();
    // Renaming finished films (names.h, keepernames.cpp). Answers what was
    // asked, finishes what was cut short, then looks at one more torrent. True
    // if there is another to look at straight away.
    bool names(const QJsonArray &torrents, bool filling);
    // What has to hold for files to change place; the returned hold keeps the
    // updater and the window's moves out meanwhile.
    std::shared_ptr<void> mayRename(const QJsonObject &torrent);
    // True if this one was looked at, whatever came of it.
    bool consider(const QJsonArray &torrents, const QString &hash);
    // What a click asked for; the code of the answer.
    QString request(const QJsonArray &torrents, const Names::Request &request, QString *name);
    // Carries a rename out. True if the files are where it was going.
    bool rename(const Names::Journal &journal);
    // Makes the engine's record agree with the disk, and closes the journal.
    enum class Settled { Done, Back, Later };
    Settled settle(const Names::Journal &journal, bool first);
    void tidyNames(const QJsonArray &torrents);
    bool cut(const char *point) const { return m_options.cutRename && m_options.cutRename(point); }
    void report(const QList<Candidate> &candidates);
    QString driveFor(const QString &folder) const;
    QString planKey(const QJsonObject &torrent) const;

    RpcOptions m_options;
    Prepare::Store m_store;
    RpcClient m_rpc;
    int m_lock = -1;
    bool m_needed = true;
    bool m_hurry = false;    // a magnet's metadata is awaited
    bool m_waiting = false;  // jobs are queued
    bool m_guarding = false; // torrents are running on a drive that can be pulled
    qint64 m_pid = 0;
    qint64 m_checkedPid = 0;
    QSet<QString> m_checked; // torrents already looked at since their drive came
    QHash<QString, Seen> m_seen;
    QHash<QString, QElapsedTimer> m_stopped; // how long a queued torrent has been still
    // What is left to fill, by torrent. Kept from round to round: finding a file
    // on exFAT reads through its folder, so looking at thousands again after
    // every batch takes longer than writing them.
    QHash<QString, Candidate> m_plans;
    Filling m_filling;
    QString m_current; // the torrent being filled
};
