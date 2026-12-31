// What a torrent engine has to do for the app. FakeBackend and RpcBackend
// implement it; Session wires one to the objects QML sees.
//
// Rules for an implementation (docs/contract.md has the rest):
// - Nothing blocks: answer through the signals.
// - start() is followed by engineChanged, vpnChanged, setupChanged, torrentsChanged and then
//   ready(), exactly once, even when the engine is stopped or unreachable.
//   The command line waits for ready() before it acts.
// - Every action ends in exactly one actionFinished, with a translated message.
// - torrentsChanged and detailsChanged carry the whole current list; the
//   models work out which rows changed.
#pragma once

#include <QObject>
#include <QStringList>
#include <QUrl>
#include <memory>

#include "types.h"

#include <functional>

class Backend : public QObject {
    Q_OBJECT

public:
    using QObject::QObject;

    virtual void start() = 0;
    // Whether a window is showing, which decides how often to look.
    virtual void setVisible(bool) {}
    // Only ever called because the user asked.
    virtual void startEngine() = 0;
    // Only ever called because the user asked.
    virtual void stopEngine() = 0;
    // Whether an add can be handed over before ready(), to be kept until the
    // engine takes it.
    virtual bool holdsEarlyAdds() const { return false; }
    // An older Echo's VPN lock is in place, which setup can replace. Read it
    // again after setupChanged.
    virtual bool lockUpdate() const { return false; }

    // Whether the folder the engine names for this torrent may be opened, to be
    // asked off the GUI thread. Empty when any may.
    virtual std::function<bool(const QString &folder)> folderCheck(const QString &) const { return {}; }

    virtual void addMagnet(const QString &magnet) = 0;
    virtual void addFile(const QUrl &file) = 0;
    virtual void pause(const QString &hash) = 0;
    virtual void resume(const QString &hash) = 0;
    virtual void pauseAll() = 0;
    virtual void resumeAll() = 0;
    virtual void verify(const QString &hash) = 0;
    virtual void remove(const QString &hash, bool trashFiles) = 0;
    virtual void setAltSpeed(bool on) = 0;

    // The torrent to report through detailsChanged; an empty hash stops it.
    virtual void selectDetails(const QString &hash) = 0;
    virtual void setFileWanted(const QString &hash, int index, bool wanted) = 0;
    virtual void setFilePriority(const QString &hash, int index, int priority) = 0;
    virtual void setOption(const QString &hash, const QString &key, const QVariant &value) = 0;

    // Only ever called because the user clicked.
    virtual void connectVpn() = 0;
    // Looks for tunnels again; answers through vpnChanged.
    virtual void detectVpns() = 0;
    virtual void selectInterface(const QString &interface) = 0;
    // Advisory, instant and without a subprocess: why it can't be a tunnel,
    // translated, or empty.
    virtual QString validateInterface(const QString &interface) const;
    // Only ever called because the user clicked. Ends in applyFinished.
    virtual void applyLock() = 0;

    // Setup (setup.h). State is told by setupChanged, which start() sends
    // before ready(). The actions are only ever called because the user asked,
    // and each ends in its own signal.
    virtual void setDownloadDir(const QString &path) = 0;
    virtual void setFilmsEnabled(bool on) = 0;
    virtual void setFilmsDir(const QString &path) = 0;
    virtual void browseDownloadDir() = 0; // downloadDirChosen, if one is picked
    virtual void browseFilmsDir() = 0;    // filmsDirChosen, if one is picked
    virtual void runSetup(const QString &interface, const QString &provider, const QString &downloadDir,
                          bool filmsEnabled, const QString &filmsDir) = 0; // setupFinished
    virtual void applyFolders() = 0; // foldersFinished

    // Renaming finished films: each click ends in actionFinished ("rename" or
    // "undoRename").
    virtual void renameTorrent(const QString &hash, const QString &name) = 0;
    virtual void undoRename(const QString &hash) = 0;
    virtual void dismissRename(const QString &hash) = 0;
    virtual void setAutoRename(bool on) = 0;

    // Quick and read-only: a name to parse and a path to look for. An empty
    // folderName asks for a suggestion; otherwise the name given is checked.
    virtual MovieSuggestion suggestMovie(const QString &hash, const QString &folderName) const = 0;
    // Ends in movieMoved, and in actionFinished like any action.
    virtual void moveMovie(const QString &hash, const QString &folderName) = 0;

signals:
    void ready();
    void engineChanged(const EngineStatus &status);
    void torrentsChanged(const QList<TorrentData> &torrents);
    void detailsChanged(const DetailsData &details);
    void vpnChanged(const VpnStatus &status);
    void actionFinished(const QString &action, bool ok, const QString &message);
    void movieMoved(const QString &hash, bool ok, const QString &targetPath, const QString &message);
    void movieSuggestionChanged(const QString &hash);
    void driveReturned(const QString &driveName);
    void renamesChanged(const QList<RenameData> &renames, bool automatic);
    void applyFinished(bool ok, const QString &message);
    void setupChanged(const SetupStatus &status);
    void setupFinished(bool ok, const QString &message);
    void foldersFinished(bool ok, const QString &message);
    void downloadDirChosen(const QString &path);
    void filmsDirChosen(const QString &path);
};

// The backend the environment asks for: ECHO_APP_FAKE=<scenario> the fake one,
// otherwise the real one, which the command line asks to give up sooner. Null,
// with error set, for a scenario that isn't one.
std::unique_ptr<Backend> createBackend(QString *error, bool commandLine = false);
