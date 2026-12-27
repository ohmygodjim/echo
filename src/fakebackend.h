// An invented engine for building and testing the window without a daemon.
// It touches no network, no daemon and no files.
#pragma once

#include <QTimer>

#include "backend.h"

class FakeBackend : public Backend {
    Q_OBJECT

public:
    // empty, normal, preparing, vpn-down, drive-missing, engine-stopped, error,
    // exposed, pending, many, filling, drive-returns,
    // vpn-back, renamed, rename-offer, and for 1.0: first-run-one,
    // first-run-many, first-run-none, vpn-nord, vpn-unmanaged, vpn-pending,
    // vpn-applying, vpn-mismatch, vpn-notraffic, vpn-failed, vpn-cancelled,
    // only-meshnet, only-tailscale, folders-pending, ssd-minimal
    static QStringList scenarios();

    explicit FakeBackend(const QString &scenario, QObject *parent = nullptr);

    void start() override;
    void startEngine() override;
    void stopEngine() override;
    void addMagnet(const QString &magnet) override;
    void addFile(const QUrl &file) override;
    void pause(const QString &hash) override;
    void resume(const QString &hash) override;
    void pauseAll() override;
    void resumeAll() override;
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
    void applyLock() override;
    void setDownloadDir(const QString &path) override;
    void setFilmsEnabled(bool on) override;
    void setFilmsDir(const QString &path) override;
    void browseDownloadDir() override;
    void browseFilmsDir() override;
    void runSetup(const QString &interface, const QString &provider, const QString &downloadDir, bool filmsEnabled,
                  const QString &filmsDir) override;
    void applyFolders() override;
    MovieSuggestion suggestMovie(const QString &hash, const QString &folderName) const override;
    void moveMovie(const QString &hash, const QString &folderName) override;
    void renameTorrent(const QString &hash, const QString &name) override;
    void undoRename(const QString &hash) override;
    void dismissRename(const QString &hash) override;
    void setAutoRename(bool on) override;

    // One second of pretend traffic. The timer calls it; so can a test.
    void tick();

private:
    void load();
    void publishRenames();
    void loadVpn();
    void publishVpn();
    void publishSetup();
    const Tunnel *tunnel(const QString &interface) const;
    // Points canConnect, connected and the names at one detected tunnel.
    void follow(const QString &interface);
    void lockTo(const QString &interface);
    void changeFolders();
    void publish();
    void publishEngine();
    void publishDetails();
    void add(const QString &hash, const QString &name, const QString &magnet);
    bool running(const QString &action);
    TorrentData *find(const QString &hash);
    const TorrentData *find(const QString &hash) const;
    void stop(TorrentData &torrent);
    void go(TorrentData &torrent);
    void prepare(TorrentData &torrent, qint64 done, int ahead);
    void fill();
    void returnDrive();
    DetailsData &detailsFor(const TorrentData &torrent);

    QString m_scenario;
    EngineStatus m_engine;
    VpnStatus m_vpn;
    SetupStatus m_setup;
    QList<TorrentData> m_torrents;
    QHash<QString, DetailsData> m_details;
    QStringList m_moved;
    QList<RenameData> m_renames;
    bool m_autoRename = true;
    QString m_selected;
    QTimer m_timer;
    int m_ticks = 0;
};
