// The real engine: transmission-daemon over its RPC (rpcclient.h). Nothing here
// blocks; whatever touches a drive runs off the GUI thread (offthread.h).
//
// rpcbackend.cpp polls, works out the state and publishes; rpcactions.cpp is
// what the user can ask for.
#pragma once

#include <QElapsedTimer>
#include <QEventLoopLocker>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QTimer>
#include <functional>
#include <memory>
#include <optional>

#include "backend.h"
#include "drive.h"
#include "pending.h"
#include "prepare.h"
#include "names.h"
#include "probe.h"
#include "rootside.h"
#include "rpcclient.h"
#include "rpcoptions.h"
#include "vpnmonitor.h"

class FilePicker;

class RpcBackend : public Backend {
    Q_OBJECT

public:
    static bool isDiskFullError(const QString &errorString);
    static QString diskFullRowText();
    static QString diskFullBannerText(const QString &driveName);
    explicit RpcBackend(const RpcOptions &options, QObject *parent = nullptr);

    void start() override;
    // For the helper, in place of start(): hands what waits to the running
    // engine, under the same rules as a window, then calls done.
    void deliver(std::function<void()> done);
    void setVisible(bool visible) override;
    void startEngine() override;
    void stopEngine() override;
    bool holdsEarlyAdds() const override { return m_started; }
    void addMagnet(const QString &magnet) override;
    void addFile(const QUrl &file) override;
    void pause(const QString &hash) override;
    void resume(const QString &hash) override;
    void pauseAll() override;
    void eject() override;
    void resumeAll() override;
    std::function<bool(const QString &folder)> folderCheck(const QString &hash) const override;
    void verify(const QString &hash) override;
    void remove(const QString &hash, bool trashFiles) override;
    void setAltSpeed(bool on) override;
    void selectDetails(const QString &hash) override;
    void setFileWanted(const QString &hash, int index, bool wanted) override;
    void setFilePriority(const QString &hash, int index, int priority) override;
    void setOption(const QString &hash, const QString &key, const QVariant &value) override;
    void connectVpn() override;
    void detectVpns() override;
    void selectInterface(const QString &interface) override;
    QString validateInterface(const QString &interface) const override;
    void applyLock() override;
    void setDownloadDir(const QString &path) override;
    void setFilmsEnabled(bool on) override;
    void setFilmsDir(const QString &path) override;
    void browseDownloadDir() override;
    void browseFilmsDir() override;
    void runSetup(const QString &interface, const QString &provider, const QString &downloadDir, bool filmsEnabled,
                  const QString &filmsDir) override;
    void applyFolders() override;
    void renameTorrent(const QString &hash, const QString &name) override;
    void undoRename(const QString &hash) override;
    void dismissRename(const QString &hash) override;
    void setAutoRename(bool on) override;
    MovieSuggestion suggestMovie(const QString &hash, const QString &folderName) const override;
    void moveMovie(const QString &hash, const QString &folderName) override;

    // Text from torrents and trackers, fit to show: one line, no control or
    // direction-override characters.
    static QString plain(const QString &text);

    // What the outside of a daemon that isn't answering says about it.
    struct Signs {
        bool alive = false;
        bool unreachable = false;  // nothing took the connection
        bool badAnswer = false;    // it answered, but not properly
        bool writing = false;      // written to disk since the last look
        bool diskWait = false;
        bool wasPreparing = false;
        bool unitFailed = false;
        bool starting = false;     // we asked for it to start a moment ago
        qint64 silentMs = 0;
        qint64 idleMs = 0;         // since it was last seen writing
        qint64 ageMs = -1;
    };
    static Engine::State judge(const Signs &signs, int graceMs);

private:
    // What is remembered about one torrent between polls.
    struct Known {
        QString name;
        QString folder;
        QString magnet;
        QStringList files; // relative to folder
        QList<qint64> lengths;
        int status = 0;
        bool finished = false;
        bool whole = false; // its metadata is all there
        bool video = false;
        bool filed = false;
    };
    struct VideoTags {
        QString file;
        QString tags;
    };
    // Something opened that the daemon hasn't taken yet.
    struct Pending {
        QString key; // the info hash, or a stand-in when the link has none
        QString hash;
        QString name;
        QJsonObject params; // for torrent_add
        bool sending = false;
        bool held = false;     // shown as waiting, and kept for when it can go
        bool restored = false; // kept by an earlier run, which may have sent it
        QString error = {};    // refused when the helper sent it
    };
    // Taken by the daemon, but in no list it has answered with yet.
    struct Arriving {
        TorrentData row;
        int polls = 0;
    };
    static PendingList::Entry entry(const Pending &torrent);
    void arriving(const Pending &torrent);
    // Lets other processes send again once nothing of ours is under way.
    void sent();
    // One look at the engine's sockets, and at the settings it would start
    // from.
    struct Sight {
        qint64 pid = 0;
        Probe::Sockets sockets;
        bool probed = false; // the sockets were read this time
        bool settingsTied = false;
        bool recreated = false; // the tunnel is another interface than at start
        RootSide::TunnelRecord lock;
        Lock::Check probe = Lock::Check::Unknown; // traffic through the tunnel
        std::optional<RootSide::UnitState> unit;  // asked this time
        Prepare::State queue;
        QHash<QString, Prepare::Progress> progress;
        Names::State names;
    };
    // Blocks. The sockets of the process `fresh` are not read again.
    static Sight see(const RpcOptions &options, int peerPort, qint64 likely, qint64 fresh = 0, bool askUnit = true);
    void judgeTie(const Sight &sight);
    // Looks again now, since the engine may have been restarted since the last
    // poll, and calls then if something may be started on it.
    void ifTied(std::function<void()> then, std::function<void()> otherwise);
    void refuseUntied(const QString &action);
    void sayItWaits(const QString &name);
    struct DriveState {
        bool mounted = false;
        bool folder = false;
        QStringList movies; // the film library's entries
        bool fixed = false; // on a disk that can't be taken out
        QString uuid;       // of the download drive's filesystem
        bool fill = false;  // it has no sparse files
    };

    // rpcbackend.cpp
    void rpc(const QString &method, const QJsonObject &params, int timeoutMs, RpcClient::Handler handler);
    void withSocket(std::function<void()> then);
    void poll();
    void pollTorrents();
    void pollFiles(const QStringList &hashes, std::function<void()> then);
    void pollDetails();
    // Asks about the selected torrent now, not at the next poll.
    void refreshDetails();
    void pollLock();
    void pollDone();
    void pollFailed(const RpcReply &reply);
    void schedule();
    void refresh();
    void look();
    void judged(const Sight &sight, const Probe::ProcessSample &sample);
    void lookAtFiles(qint64 pid);
    void checkDrive(std::function<void()> then);
    void driveAnswered(const DriveState &state);
    void releaseDriveWaiters();
    // Waits for the helper's answer to one eject, and says it.
    void watchEject(qint64 id, const QElapsedTimer &since);
    // Why nothing may start on a drive just now, or nothing.
    QString ejectingProblem() const;
    void driveLost();
    void stopOnMissingDrive();
    void sendPending();
    // Takes over what another process added to, or took from, the list.
    void loadPending();
    bool listedAsFiled(const QString &hash) const;
    void removeEmptyFilm(const QString &hash, const QString &folder, const QString &name, const QStringList &files,
                         std::function<void()> then);
    void setBusy(const QString &hash, bool busy);
    void awaitStopped(int attempts);
    void readTorrents(const QJsonArray &torrents);
    void readDetails(const QJsonObject &torrent);
    // The name a film filed as a single file goes by: the folder made for it.
    // Empty for anything else.
    QString filedName(const QString &name, const QString &folder, const QStringList &files) const;
    // What was asked to be removed while it was being sent, once it can be.
    void retryRemovals();
    void publish();
    void publishEngine();
    void publishTorrents();
    void publishVpn();
    void publishSetup();
    Lock::State lockState() const;
    QString connectTarget(const QString &selected) const;
    bool lockPresent() const;
    // Setup and folders (rpcsetup.cpp). What needs a password goes to the root
    // helper; nothing is written until it has succeeded.
    void refuseSetup(const QString &why);
    struct Folders {
        QString downloads;
        QString films;
        bool filmsOn = false;
    };
    Folders current() const;
    Folders wanted() const { return m_pick.value_or(current()); }
    QString foldersProblem(const Folders &folders) const;
    // Inside what the engine is already let into: no password needed.
    bool within(const Folders &folders) const;
    bool saveFolders(const Folders &folders);
    void choose(const Folders &folders);
    void browse(bool films);
    void runRoot(const QStringList &command, const QString &message,
                 std::function<void(bool ok, const QString &problem)> done);
    // The id of an approved VPN with that interface, else empty.
    QString approvedId(const QString &interface) const;
    QStringList approvedInterfaces() const;
    // Said after a change to a VPN that has no identity to check.
    QString identityNote() const;
    bool needsSetup() const;
    std::optional<Folders> m_pick; // chosen in the window, not yet allowed
    FilePicker *m_picker = nullptr;
    bool m_pickingFilms = false;
    bool m_applying = false;
    QString m_applyMessage;
    bool m_applyingLock = false; // of those, a change of VPN
    void becomeReady();
    void clearList();
    bool driveUsable() const { return !m_options.configBroken && m_drive.mounted && m_drive.folder; }
    QString driveName() const;
    QString driveProblem() const;
    // Whether files there must be blank-filled before the engine writes them.
    bool fills(const QString &folder) const;
    bool queued(const QString &hash) const; // and not stopped by an error
    bool mustQueue(const QString &hash) const;
    // Running, but unable to use the tunnel until it is restarted.
    bool cutOff() const;
    void readQueue();
    // Starts the helper if it may not be running, then calls then.
    void startKeeper(std::function<void()> then = {});
    static QString prepareError(const QString &code);
    bool onMissingDrive(const QString &folder) const;
    void prefetchVideo();
    void probeVideo(const QString &hash);
    // The names state (names.h) as the window shows it, told when it changes.
    void publishRenames();
    void askRename(const QString &action, const QString &hash, const QString &name);
    void watchRename(qint64 id, const QString &action, QElapsedTimer since);
    // The name Echo gave this torrent, while it still has it.
    QString renamedTo(const QString &hash, const QString &name, const QString &folder) const;
    QString videoFile(const Known &torrent) const;

    // rpcactions.cpp
    using Done = std::function<void(bool ok, const QString &message)>;
    void finish(const QString &action, bool ok, const QString &message);
    bool engineThere(const QString &action);
    void simple(const QString &action, const QString &method, const QJsonObject &params, const QString &done);
    void open(Pending torrent);
    void add(const Pending &torrent);
    // Keeps it for when the engine is ready, shown in the list meanwhile.
    void hold(const Pending &torrent);
    // engineHash: what the engine calls it, for a link whose own can't be read.
    void added(const Pending &torrent, bool ok, const QString &message, const QString &engineHash = {});
    qsizetype pendingIndex(const QString &key) const;
    bool listed(const QString &hash) const;
    // True, and said so, for something not yet in the daemon.
    bool notAddedYet(const QString &action, const QString &hash);
    // Calls torrent_get until test accepts the torrent, or it is gone (an empty
    // object), or time runs out. answered is false if the daemon never said.
    void waitFor(const QString &hash, const QStringList &fields, std::function<bool(const QJsonObject &)> test,
                 std::function<void(bool met, bool answered, const QJsonObject &torrent)> done, int deadlineMs);
    void removeKeepingFiles(const QString &hash, const QString &name, const Done &done);
    void trashFiles(const QString &hash, const QJsonObject &torrent, const QJsonArray &all, const Done &done);
    void removeStaged(const QString &hash, const QJsonObject &torrent, const Done &done);
    void trashFilled(const QString &hash, const QString &name, const QString &nothing, const Done &done);
    struct Wait;
    void waitStep(const std::shared_ptr<Wait> &wait);
    QString failure(const RpcReply &reply) const;
    void startedEngine(int attempts);
    struct Move;
    void moveRename(const std::shared_ptr<Move> &move, const QString &from, const QString &to);
    void moveRelocate(const std::shared_ptr<Move> &move);
    void saveMove(const std::shared_ptr<Move> &move, const QString &message);
    void moveFinished(const std::shared_ptr<Move> &move, bool ok, const QString &message);

    RpcOptions m_options;
    RpcClient m_rpc;
    VpnMonitor m_vpn;

    QTimer m_pollTimer;
    QTimer m_silentTimer; // the poll has gone quiet
    QTimer m_lookTimer;   // looking from outside until it answers
    bool m_visible = true;
    bool m_started = false;
    bool m_ready = false;
    bool m_polling = false;
    bool m_again = false;
    int m_polls = 0;
    int m_failures = 0;

    Engine::State m_state = Engine::Stopped;
    QString m_stateText;
    double m_prepareProgress = -1;
    bool m_silent = false;
    RpcReply::Kind m_lastFailure = RpcReply::Unreachable;
    QElapsedTimer m_silentSince;
    QElapsedTimer m_writingSince;
    bool m_looking = false;
    bool m_lookingAtFiles = false;
    qint64 m_pid = 0;
    qint64 m_writeBytes = -1;
    qint64 m_writePid = 0;
    bool m_filesGrew = false;
    QHash<QString, qint64> m_fileSizes; // of files held open for writing
    QStringList m_preparingHashes;
    bool m_unitFailed = false;
    qint64 m_startAskedAt = 0; // QDateTime msecs, 0 when not starting
    QString m_repairNote; // said once the engine has started

    bool m_altSpeed = false;
    int m_peerPort = 0;
    bool m_leaky = true; // LPD or port forwarding is on
    Probe::Tie m_tie = Probe::Tie::Unknown;
    bool m_mayStart = false;   // tied, or no socket to see and tied settings
    bool m_announcing = false; // LPD or port forwarding is known to be on
    qint64 m_freeBytes = 0;

    DriveState m_drive;
    bool m_driveKnown = false;
    bool m_checkingDrive = false;
    QTimer m_driveTimer; // gives up waiting for a drive that hangs
    QList<std::function<void()>> m_driveWaiting;

    QList<TorrentData> m_torrents;
    QList<Pending> m_pending;
    int m_pendingNumber = 0;
    QHash<QString, Arriving> m_arriving;
    QHash<QString, QString> m_announce; // names of what the helper sent, by hash
    QHash<QString, bool> m_toRemove;    // by key; the value: trash the files too
    QHash<QString, QString> m_sentAs;   // a stand-in key's hash in the engine
    std::shared_ptr<void> m_sendClaim; // held while something of ours is sent
    bool m_courier = false;            // the helper's: see deliver()
    std::function<void()> m_delivered;
    qint64 m_tiePid = 0;     // whose sockets m_tie speaks for
    Names::State m_names;
    QList<RenameData> m_renames;
    bool m_autoRename = true;
    qint64 m_lastRequest = 0;
    QElapsedTimer m_probed;  // since they were last read
    qint64 m_askedPid = 0;   // the engine the running poll is asking
    qint64 m_sessionPid = 0; // the engine peer_port, LPD and so on were read from
    QHash<QString, Known> m_known;
    QString m_selected;
    DetailsData m_details;

    QHash<QString, VideoTags> m_videos;
    bool m_probing = false;
    QSet<QString> m_busy; // hashes being removed or moved

    Prepare::Store m_store;
    Prepare::State m_queue; // as last read
    QHash<QString, Prepare::Progress> m_progress;
    MountWatcher m_mounts;
    QElapsedTimer m_keeperStarted;
    bool m_served = false;      // the peer port is open on the tunnel
    bool m_socketsRead = false;
    bool m_recreated = false;
    RootSide::TunnelRecord m_lock; // as last read
    Lock::Check m_probe = Lock::Check::Unknown;
    RootSide::UnitState m_unit;      // what systemd last said
    QElapsedTimer m_unitAsked;
    qint64 m_unitPid = 0;            // the engine it was asked about
    qint64 m_provenPid = 0; // whose sockets were last seen all on the tunnel
    QString m_selectedInterface;
    QString m_connectError;
    QString m_setupError;
    QString m_setupSent; // what setupChanged last said, to say it once
    bool m_applyWaits = false; // applyLock() is waiting for the engine to start
    bool m_driveAway = false;   // gone, or missing since the window opened
    QString m_lostUuid;
    // Closing the window mustn't leave one of those half done.
    std::unique_ptr<QEventLoopLocker> m_stayOpen;
};
