// The data that crosses between a Backend and the objects QML sees.
// docs/contract.md says what each field means.
#pragma once

#include <QList>
#include <QString>
#include <QVariantMap>

#include "engine.h"
#include "lockstate.h"

// A tunnel detect() found, one map in Vpn.detected.
struct Tunnel {
    QString interface;
    QString provider; // a recognised name, else empty
    QString kind;     // "wireguard", "ovpn" or "tun"
    bool connected = false;
    bool carriesPublicRoute = false;
    bool usable = false;
    QString unusableReason; // translated, empty when usable
    bool canConnect = false;
    QString location;
    bool approved = false; // switching to it asks for no password
    bool onDemand = false; // may be absent while down
};

struct EngineStatus {
    Engine::State state = Engine::Stopped;
    QString stateText;          // translated, ready to show
    qint64 downRate = 0;        // bytes per second
    qint64 upRate = 0;
    qint64 freeBytes = 0;       // on the download drive
    bool driveMounted = false;
    QString driveName;
    bool altSpeed = false;
    double prepareProgress = -1; // 0 to 1 while Preparing, -1 unknown
    bool vpnBlocked = false;     // running, but with no way out: VPN off or not yet restarted
    bool driveRemovable = false; // there, and can be ejected
    bool ejecting = false;
};

enum class TorrentState { Downloading, Seeding, Paused, Queued, Checking, Preparing, Error };

inline QString torrentStateName(TorrentState state) {
    switch (state) {
    case TorrentState::Downloading: return "downloading";
    case TorrentState::Seeding: return "seeding";
    case TorrentState::Paused: return "paused";
    case TorrentState::Queued: return "queued";
    case TorrentState::Checking: return "checking";
    case TorrentState::Preparing: return "preparing";
    case TorrentState::Error: break;
    }
    return "error";
}

struct TorrentData {
    bool pending = false; // opened, waiting for the engine
    bool filed = false;   // already in the film library
    bool video = false;   // holds something that could be a film
    QString hash;               // lowercase hex info hash
    QString name;
    TorrentState state = TorrentState::Paused;
    double progress = 0;        // 0 to 1
    qint64 sizeBytes = 0;
    qint64 doneBytes = 0;
    qint64 downRate = 0;
    qint64 upRate = 0;
    qint64 eta = -1;            // seconds, -1 unknown
    QString errorText;
    QString folder;             // where the files are
    bool finished = false;
    int peers = 0;
    QString magnet;
    // Blank-filling before it may start (prepare.h), while state is Preparing.
    qint64 preparedBytes = 0;
    qint64 prepareTotal = 0;    // 0 not known yet
    qint64 prepareRate = 0;
    qint64 prepareEta = -1;     // seconds, -1 unknown
    int prepareAhead = -1;      // torrents to be filled first, -1 not waiting
};

struct FileData {
    int index = 0;              // the engine's file index
    QString name;
    qint64 size = 0;
    double progress = 0;
    bool wanted = true;
    int priority = 0;           // -1 low, 0 normal, 1 high
};

struct PeerData {
    QString address;            // "ip:port", unique within a torrent
    QString client;
    double progress = 0;
    qint64 downRate = 0;
    qint64 upRate = 0;
};

// Everything about one torrent. An empty hash means there is nothing to show.
struct DetailsData {
    QString hash;
    QVariantMap info;
    QList<FileData> files;
    QList<PeerData> peers;
    QVariantMap options;
};

struct VpnStatus {
    bool connected = false;
    bool connecting = false;
    QString location;
    bool locked = false;
    bool exposed = false; // the running engine can reach outside the tunnel
    QString statusText;
    Lock::State lockState = Lock::State::None; // only On means protected
    bool applying = false;
    QString applyMessage;
    bool configured = false;
    QString providerName;
    QString interfaceName;     // what the root side holds
    QString selectedInterface; // what was picked; empty: the one held
    bool canConnect = false;
    QString connectError;
    bool scanning = false;
    QList<Tunnel> detected;
};

struct SetupStatus {
    bool needsSetup = false;
    bool applying = false;
    QString applyMessage;
    QString lastError;
    QString downloadDir;
    bool downloadDirOnRemovable = false;
    bool downloadDirNeedsPrealloc = false;
    bool filmsEnabled = false;
    QString filmsDir;
    bool foldersPendingApply = false;
    bool engineRestartNeeded = false;
};

// What Echo did, or offers to do, about one torrent's name (names.h).
struct RenameData {
    QString hash;
    QString state;  // "renamed", "offer" or "undone"
    QString from;
    QString to;
    QString reason; // why it is only offered
    bool single = false;
    bool manual = false;
    bool dismissed = false;
    qint64 at = 0;

    bool operator==(const RenameData &o) const {
        return hash == o.hash && state == o.state && from == o.from && to == o.to && reason == o.reason
            && single == o.single && manual == o.manual && dismissed == o.dismissed && at == o.at;
    }
};

struct MovieSuggestion {

    QString folderName;
    QString targetPath;
    bool exists = false;
    QString note;
};
