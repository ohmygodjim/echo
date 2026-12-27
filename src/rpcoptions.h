// Where RpcBackend looks and how long it waits. The defaults are the app's;
// tests point every one of them at throwaway things.
#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <functional>

#include "enginepolicy.h"
#include "probe.h"
#include "providers.h"
#include "rootside.h"
#include "vpndetect.h"

struct RpcOptions {
    QString configDir;   // Echo's own, never Transmission's
    QString engineDir;   // the daemon's -g directory
    QString downloadDir;
    QString moviesDir;
    QString downloadMount; // the mount the folders need, empty for none
    QString moviesMount;
    // echo-torrent.json is there but can't be trusted: nothing is added, since the
    // defaults might put it on the wrong disk.
    bool configBroken = false;
    // Basename of the non-overwriting .broken backup written for a damaged config.
    QString configBackupName;
    // The updater trying a new build: what the unit's check would set right
    // before the engine starts is no reason to refuse the build.
    bool settingsWillBeRepaired = false;
    QString socketPath;    // only for settings not yet written

    QString unit;             // the engine's system unit, empty to leave systemd alone
    QStringList startCommand; // starts the engine
    QString engineBinary;     // checked before a start; empty: not checked
    QStringList restartCommand; // and this one anew, when the tunnel was remade

    // The helper (keeper.h). No command: none is started.
    // Unmounts a drive as you, never by force; the device is appended.
    QStringList unmountCommand{"udisksctl", "unmount", "--no-user-interaction", "--block-device"};
    // Ejecting: how long the engine is given to close its files before it is
    // restarted, and another program to let go before it is named.
    int ejectEngineMs = 6000;
    int ejectOthersMs = 3000;
    QStringList keeperCommand;
    QStringList keeperFallback; // tried if that one fails: the unit isn't installed
    QString progressFile;       // how far it is
    bool keeperStays = false;   // the installed one waits for work rather than leaving
    // Where a magnet waits for its metadata on a drive without sparse files, so
    // that nothing is written there before it has been filled.
    QString stagingDir() const { return configDir + "/staging"; }
    qint64 fillBatch = 64 << 20;       // flushed to the drive this often
    qint64 fillChunk = 8 << 20;
    int settleMs = 1000; // a torrent must stay still this long before filling

    QString vpnInterface = EnginePolicy::kVpnInterface;
    QString bindV4 = EnginePolicy::kBindV4;
    QString bindV6 = EnginePolicy::kBindV6;
    int peerPort = EnginePolicy::kPeerPort;
    // Empty unless set in echo-torrent.json: what Connect runs.
    QStringList vpnConnectCommand;
    // Empty unless set there: {"last": {"location": "..."}}, a name to show and
    // nothing more. Whether the VPN is on is read from the interface alone.
    QString vpnStateFile;
    // The root side's record of the lock (rootside.h); empty for none, and then
    // nothing is configured.
    QString tunnelRecord;
    bool filmsEnabled = false; // when the settings say so, or a 0.1 install's
    bool filmsOff = false;     // switched off: nothing is renamed or moved
    // Who must own the record and its folder: root, but for tests.
    uid_t recordOwner = 0;
    // The unit that keeps the lock up to date (the root side's).
    QString watchUnit;
    // The root side of 1.0 (share/system/echo-lock). approvalsFile is root's list
    // of the VPNs this user approved; empty where that root side isn't used.
    QString approvalsFile;
    QStringList lockCommand; // the helper, through pkexec
    QString useUnit;         // + an approved VPN's id + ".service" switches to it
    QStringList useCommand{"systemctl", "--no-ask-password", "start"}; // takes that name
    // A 0.1 install's engine is here: its lock and names stay, and no setup.
    bool legacy = false;
    // The engine's unit binds in only the folders of allowedFile, so each is a
    // mount of its own there, and a drive that comes or goes is seen by the
    // engine from its next start.
    bool foldersBound = false;
    // The folders and films switch from echo-torrent.json, or their defaults.
    void readConfig();
    Providers::Programs programs; // the providers' clients and nmcli
    // Test seams. Null means the real thing.
    std::function<VpnDetect::Snapshot()> snapshot;
    std::function<RootSide::UnitState()> unitState;

    void useRootSide(const QString &user, uid_t uid);
    // The record, empty unless root wrote it.
    RootSide::TunnelRecord readRecord() const;
    // Goes by what the record holds: the interface, and the address to bind.
    // Without a record the compiled-in ones stay (a 0.1 install's).
    void useLock(const RootSide::TunnelRecord &record);

    bool commandLine = false; // no settings written, no prefetching
    int pollVisibleMs = 1000;
    int pollHiddenMs = 10000;
    int silentAfterMs = 4000;    // then the daemon is looked at from outside
    int requestTimeoutMs = 120000; // for polling, which may sit out a freeze
    int actionTimeoutMs = 15000;
    int graceMs = 60000;         // silent and idle for longer is an error
    // How long a "tied" verdict is shown before the sockets are read again;
    // reading them costs a few milliseconds of kernel time. Starting anything
    // always reads them afresh.
    int reprobeMs = 5000;
    int moveDeadlineMs = 600000;

    // Test seams. Null means the real thing.
    std::function<qint64(const QString &engineDir)> findDaemon;
    std::function<bool(const QString &path, QString *pathInTrash)> moveToTrash;
    std::function<Probe::Sockets(qint64 pid, int peerPort)> probeSockets;
    // Whether a folder is on a filesystem without sparse files.
    std::function<bool(const QString &folder)> lacksSparse;
    // For tests: true at a named point of a rename leaves it there, as a crash
    // would.
    std::function<bool(const QString &point)> cutRename;
    // What shuts ffprobe in (movienames.h).
    QString sandbox = "/usr/bin/bwrap";

    // The folders bin/install-system let the engine into, root's record of
    // them. Empty, or no such file, for an engine that isn't shut in.
    QString allowedFile;
    // Whether the engine's unit lets it into this folder. Reads allowedFile.
    bool engineAllowed(const QString &folder) const;
    // Why it can't, translated, or empty.
    QString notAllowed(const QString &folder) const;
    // The download folder or the film library is one it isn't let into.
    bool foldersShut() const;
    // Whether a folder the engine names is one of Echo's: inside the download
    // folder or drive, the film library or staging. What Echo writes, moves or
    // trashes on the engine's say-so stays in these. Touches the drive.
    bool ownFolder(const QString &folder) const;
    // The folders that is judged by, each one the engine can't replace with a
    // link: a drive's mount point rather than a folder on it, and nothing
    // inside another of them. For safefile.h.
    QStringList ownRoots() const;

    bool needsFill(const QString &folder) const;
    // The mount table drives are told by. Tests write their own.
    QString mountTable = "/proc/self/mountinfo";
    // Where block devices are told apart, to know which share a disk.
    QString sysDevices = "/sys/dev/block";

    // Moves a damaged echo-torrent.json to a non-overwriting .broken backup and returns its basename.
    static QString backupBrokenConfig(const QString &configDir);
    // The app's options: the XDG directories and echo-torrent.json. ECHO_APP_CONFIG_DIR
    // moves Echo's directory, and then systemd is left alone.
    static RpcOptions fromEnvironment(bool commandLine);

    QString settingsFile() const { return engineDir + "/settings.json"; }
};

// The socket the engine's settings name, else the one new settings would.
// Reads a file, so call it off the GUI thread.
QString engineSocket(const RpcOptions &options);
// Writes the settings for the daemon's first run. Existing settings are never
// touched. False only if there are none and they couldn't be written.
bool createEngineSettings(const RpcOptions &options, const QString &downloadDir);
// The setting that makes the settings on disk unsafe (enginepolicy.h), or
// empty; and whether there is none, which keeps the daemon on the VPN. Both
// read a file.
QString unsafeEngineSetting(const RpcOptions &options);
bool engineSettingsTied(const RpcOptions &options);
// Makes unsafe settings safe, keeping the old file beside them and saying where.
// Only for when no daemon runs, which would write its own over them. False if
// they are unsafe and couldn't be replaced.
bool repairEngineSettings(const RpcOptions &options, QString *keptAs = nullptr);
// Why the engine must not be started now, translated, or empty: its settings
// tie it to the VPN and the download drive is mounted. The VPN need not be up:
// the engine's unit keeps it to the tunnel whatever happens.
// Looks at the drive, so call it off the GUI thread.
QString engineStartProblem(const RpcOptions &options);
// The same, asked before the engine is stopped and started again: its unit sets
// unsafe settings right before every start, so those don't stand in the way.
QString engineRestartProblem(RpcOptions options);
// Whether a torrent may be started on the engine that answered session_get
// with this: the same judgement the window makes.
bool engineMayStart(const RpcOptions &options, qint64 pid, const QJsonObject &session);
// For the unit's pre-start check, in its runtime directory: moves the settings'
// socket there if it is elsewhere, and records which interface the tunnel is,
// since the unit's restriction holds for that one only.
bool prepareRuntime(const RpcOptions &options, const QString &directory);
// True if the tunnel is now another interface than the engine was started
// with, so the engine can't reach it until it is restarted.
bool vpnRecreated(const RpcOptions &options);
