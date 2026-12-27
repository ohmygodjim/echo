#include "fakebackend.h"

#include "rootside.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUrlQuery>

namespace {

constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 GiB = 1024 * MiB;
const QString downloads = "/run/media/demo/Library/Downloads";
const QString films = "/run/media/demo/Library/Movies";
const QString internalDownloads = "/home/demo/Downloads";
constexpr int kStep = 600; // how long a pretend action takes

Tunnel tunnelOf(const QString &interface, const QString &provider, bool connected, const QString &location = {},
                bool canConnect = true) {
    Tunnel t;
    t.interface = interface;
    t.provider = provider;
    t.kind = "wireguard";
    t.connected = connected;
    t.carriesPublicRoute = connected;
    t.usable = true;
    t.canConnect = canConnect;
    t.location = location;
    return t;
}

QString hashOf(const QString &text) {
    return QString::fromLatin1(QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha1).toHex());
}

TorrentData torrent(const QString &name, TorrentState state, qint64 size, double progress) {
    TorrentData t;
    t.hash = hashOf(name);
    t.name = name;
    t.state = state;
    t.sizeBytes = size;
    t.progress = progress;
    t.doneBytes = qint64(size * progress);
    t.finished = progress >= 1;
    t.folder = downloads;
    t.magnet = "magnet:?xt=urn:btih:" + t.hash + "&dn=" + QString::fromLatin1(QUrl::toPercentEncoding(name));
    if (state == TorrentState::Downloading) {
        t.downRate = 6 * MiB;
        t.upRate = 400 * 1024;
        t.peers = 24;
        t.eta = (size - t.doneBytes) / t.downRate;
    } else if (state == TorrentState::Seeding) {
        t.upRate = 900 * 1024;
        t.peers = 7;
    }
    return t;
}

} // namespace

QStringList FakeBackend::scenarios() {
    return {"empty", "normal", "preparing", "vpn-down", "drive-missing", "engine-stopped", "error", "exposed", "pending", "many",
            "filling", "drive-returns", "vpn-back", "renamed", "rename-offer",
            "first-run-one", "first-run-many", "first-run-none", "vpn-nord", "vpn-unmanaged", "vpn-pending",
            "vpn-applying", "vpn-mismatch", "vpn-notraffic", "vpn-failed", "vpn-unfiltered", "vpn-cancelled", "only-meshnet",
            "only-tailscale", "folders-pending", "ssd-minimal"};
}

FakeBackend::FakeBackend(const QString &scenario, QObject *parent) : Backend(parent), m_scenario(scenario) {
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &FakeBackend::tick);
}

void FakeBackend::start() {
    load();
    publishEngine();
    publishVpn();
    publishSetup();
    emit torrentsChanged(m_torrents);
    publishRenames();
    m_timer.start();
    emit ready();
}

void FakeBackend::load() {
    m_engine = {};
    m_engine.state = Engine::Ready;
    m_engine.stateText = tr("Ready");
    m_engine.driveMounted = true;
    m_engine.driveName = "Library";
    m_engine.freeBytes = 412 * GiB;
    loadVpn();
    m_setup = {};
    m_setup.downloadDir = downloads;
    m_setup.downloadDirOnRemovable = true;
    m_setup.downloadDirNeedsPrealloc = true;
    m_setup.filmsEnabled = true;
    m_setup.filmsDir = films;
    m_torrents.clear();
    m_details.clear();
    m_renames.clear();

    if (m_scenario == "empty")
        return;
    // Nothing set up yet, and nothing to show.
    if (m_scenario.startsWith("first-run-") || m_scenario.startsWith("only-")) {
        m_engine.state = Engine::Stopped;
        m_engine.stateText = tr("The engine is stopped");
        m_engine.driveName.clear();
        m_setup.needsSetup = true;
        m_setup.downloadDir = internalDownloads;
        m_setup.downloadDirOnRemovable = m_setup.downloadDirNeedsPrealloc = false;
        m_setup.filmsEnabled = false;
        m_setup.filmsDir.clear();
        return;
    }
    // A long list, a third of it moving, to scroll through.
    if (m_scenario == "many") {
        for (int i = 0; i < 300; ++i) {
            const TorrentState state = i % 3 == 0 ? TorrentState::Downloading
                : i % 3 == 1                      ? TorrentState::Seeding
                                                  : TorrentState::Paused;
            m_torrents << torrent(QString("Sample transfer %1.iso").arg(i + 1, 3, 10, QChar('0')), state,
                                  (700 + i) * MiB, state == TorrentState::Seeding ? 1 : (i % 97) / 100.0);
        }
        return;
    }
    if (m_scenario == "pending") {
        m_engine.state = Engine::Stopped;
        m_engine.stateText = tr("The engine is stopped");
        TorrentData waiting = torrent("Arch Linux 2026.12.01 x86_64.iso", TorrentState::Queued, 0, 0);
        waiting.pending = true;
        m_torrents = {waiting};
        return;
    }
    if (m_scenario == "engine-stopped") {
        m_engine.state = Engine::Stopped;
        m_engine.stateText = tr("The engine is stopped");
        return;
    }
    if (m_scenario == "error") {
        m_engine.state = Engine::Error;
        m_engine.stateText = tr("The engine stopped unexpectedly");
        return;
    }
    if (m_scenario == "preparing") {
        m_engine.state = Engine::Preparing;
        m_engine.stateText = tr("Preparing the drive…");
        m_engine.prepareProgress = 0.4;
        m_torrents = {torrent("Arch Linux 2026.12.01 x86_64.iso", TorrentState::Preparing, 1300 * MiB, 0.4),
                      torrent("Debian 13.2.0 amd64 DVD", TorrentState::Preparing, 4 * GiB, 0.1)};
        prepare(m_torrents[0], 520 * MiB, 0);
        prepare(m_torrents[1], 0, 1);
        return;
    }
    // Blank files being made while everything else carries on.
    if (m_scenario == "filling") {
        m_torrents = {torrent("The.Paper.Lighthouse.2019.2160p.WEB", TorrentState::Preparing, 14 * GiB, 0),
                      torrent("Debian 13.2.0 amd64 DVD", TorrentState::Preparing, 4 * GiB, 0),
                      torrent("Arch Linux 2026.12.01 x86_64.iso", TorrentState::Downloading, 1300 * MiB, 0.42)};
        prepare(m_torrents[0], 3 * GiB, 0);
        prepare(m_torrents[1], 0, 1);
        return;
    }

    m_torrents = {
        torrent("Arch Linux 2026.12.01 x86_64.iso", TorrentState::Downloading, 1300 * MiB, 0.42),
        torrent("Debian 13.2.0 amd64 DVD", TorrentState::Downloading, 4 * GiB, 0.08),
        torrent("Fedora Workstation Live 43 x86_64.iso", TorrentState::Seeding, 2500 * MiB, 1),
        torrent("ubuntu-26.04-desktop-amd64.iso", TorrentState::Paused, 6 * GiB, 0.63),
        torrent("NixOS 26.11 graphical installer with every desktop environment, all firmware, offline package "
                "cache and accessibility tools, x86_64 and aarch64, respin number seventeen.iso",
                TorrentState::Queued, 9 * GiB, 0),
        torrent("توزيعة لينكس التجريبية ٢٠٢٦ — نسخة سطح المكتب.iso", TorrentState::Checking, 3 * GiB, 0.77),
        torrent("The.Paper.Lighthouse.2019.1080p.WEB", TorrentState::Seeding, 8 * GiB, 1),
        torrent("הפצת לינוקס לדוגמה — גרסה חיה.iso", TorrentState::Error, 2 * GiB, 0.31),
    };
    m_torrents[m_torrents.size() - 2].video = true;
    m_torrents.last().errorText = tr("A piece failed its check. Verify the files.");

    // The finished film, as Echo leaves or offers it.
    if (m_scenario == "renamed" || m_scenario == "rename-offer") {
        TorrentData &film = m_torrents[m_torrents.size() - 2];
        const QString from = film.name, to = "The Paper Lighthouse (2019) (1080p)";
        const bool done = m_scenario == "renamed";
        if (done)
            film.name = to;
        m_renames = {{film.hash, done ? "renamed" : "offer", from, to, done ? "" : "videos", false, false, false, 1}};
    }

    if (m_scenario == "folders-pending")
        m_setup.foldersPendingApply = true;
    // An internal disk, films off: nothing about drives to show.
    if (m_scenario == "ssd-minimal") {
        m_engine.driveName.clear();
        m_setup = {};
        m_setup.downloadDir = internalDownloads;
        for (TorrentData &t : m_torrents)
            t.folder = internalDownloads;
    }
    // Running, with the lock not holding: nothing moves.
    if (m_scenario == "vpn-unmanaged" || m_scenario == "vpn-mismatch" || m_scenario == "vpn-notraffic"
        || m_scenario == "vpn-failed" || m_scenario == "vpn-applying" || m_scenario == "vpn-unfiltered") {
        m_engine.vpnBlocked = true;
        m_vpn.locked = false;
        for (TorrentData &t : m_torrents) {
            t.downRate = t.upRate = 0;
            t.peers = 0;
            t.eta = -1;
        }
        if (m_scenario == "vpn-failed") {
            m_engine.state = Engine::Error;
            m_engine.stateText = tr("The engine stopped unexpectedly");
            m_engine.vpnBlocked = false;
        } else if (m_scenario == "vpn-applying") {
            m_engine.state = Engine::Starting;
            m_engine.stateText = tr("Starting the engine…");
        }
    }

    if (m_scenario == "vpn-down") {
        m_engine.vpnBlocked = true;

        m_vpn.connected = false;
        m_vpn.location.clear();
        m_vpn.statusText = tr("VPN is off, so torrents are held back");
        for (TorrentData &t : m_torrents) {
            t.downRate = t.upRate = 0;
            t.peers = 0;
            t.eta = -1;
        }
    }
    if (m_scenario == "exposed") {
        m_vpn.locked = false;
        m_vpn.exposed = true;
        m_vpn.statusText = tr("This engine isn't tied to the VPN, so torrent traffic can go outside it");
        // Never "on", and only "on" shows anything moving.
        for (TorrentData &t : m_torrents) {
            t.downRate = t.upRate = 0;
            t.peers = 0;
            t.eta = -1;
        }
    }
    // The tunnel was made anew and the engine hasn't been restarted since.
    if (m_scenario == "vpn-back") {
        m_engine.vpnBlocked = true;
        m_vpn.locked = false;
        m_vpn.statusText = tr("The VPN is back, but the engine has to be restarted to use it");
        for (TorrentData &t : m_torrents) {
            t.downRate = t.upRate = 0;
            t.peers = 0;
            t.eta = -1;
        }
    }
    if (m_scenario == "drive-missing" || m_scenario == "drive-returns") {
        m_engine.driveMounted = false;
        m_engine.freeBytes = 0;
        m_engine.stateText = tr("The drive %1 isn't connected").arg(m_engine.driveName);
        for (TorrentData &t : m_torrents) {
            stop(t);
            t.state = TorrentState::Error;
            t.errorText = m_engine.stateText;
        }
    }
}

void FakeBackend::loadVpn() {
    m_vpn = {};
    m_vpn.configured = true;
    m_vpn.connected = m_vpn.locked = true;
    m_vpn.interfaceName = "surfshark0";
    m_vpn.providerName = "Surfshark";
    m_vpn.location = "Amsterdam";
    m_vpn.canConnect = true;
    Tunnel surfshark = tunnelOf("surfshark0", "Surfshark", true, "Amsterdam");
    surfshark.approved = true;
    m_vpn.detected = {surfshark};
    m_vpn.statusText = tr("Protected through %1").arg(m_vpn.location);

    const Tunnel nord = tunnelOf("nordlynx", "NordVPN", true, "London");
    const auto lockedToNord = [this, nord] {
        Tunnel approved = nord;
        approved.approved = true;
        m_vpn.detected = {approved};
        m_vpn.interfaceName = nord.interface;
        m_vpn.providerName = nord.provider;
        m_vpn.location = nord.location;
        m_vpn.statusText = tr("Protected through %1").arg(m_vpn.location);
    };
    const auto unconfigured = [this](const QList<Tunnel> &detected) {
        m_vpn = {};
        m_vpn.detected = detected;
        m_vpn.statusText = tr("No VPN is set");
    };
    const auto unusable = [](const QString &interface, const QString &provider, const QString &kind,
                             const QString &reason) {
        Tunnel t = tunnelOf(interface, provider, true, {}, false);
        t.kind = kind;
        t.carriesPublicRoute = t.usable = false;
        t.unusableReason = reason;
        return t;
    };

    if (m_scenario == "first-run-one") {
        unconfigured({nord});
    } else if (m_scenario == "first-run-many") {
        Tunnel openVpn = tunnelOf("nordtun", "NordVPN", false);
        openVpn.kind = "ovpn";
        unconfigured({nord, openVpn, tunnelOf("surfshark0", "Surfshark", false),
                      unusable("wg-office", {}, "wireguard",
                               tr("Only some addresses go through it, so it can't carry Echo's traffic"))});
    } else if (m_scenario == "first-run-none") {
        unconfigured({});
    } else if (m_scenario == "only-meshnet") {
        unconfigured({unusable("nordlynx", "NordVPN", "wireguard",
                               tr("Only Meshnet is on, which doesn't carry internet traffic"))});
    } else if (m_scenario == "only-tailscale") {
        unconfigured({unusable("tailscale0", "Tailscale", "tun",
                               tr("Tailscale without an exit node doesn't carry internet traffic"))});
    } else if (m_scenario == "vpn-nord" || m_scenario == "vpn-mismatch" || m_scenario == "vpn-notraffic"
               || m_scenario == "vpn-failed" || m_scenario == "vpn-unfiltered") {
        lockedToNord();
        if (m_scenario == "vpn-mismatch")
            m_vpn.statusText = tr("The VPN lock doesn't match the tunnel, so torrents are stopped");
        else if (m_scenario == "vpn-notraffic")
            m_vpn.statusText = tr("The VPN is connected, but nothing gets through");
        else if (m_scenario == "vpn-failed" || m_scenario == "vpn-unfiltered")
            m_vpn.statusText = tr("The VPN lock failed to start, so nothing can leave");
    } else if (m_scenario == "vpn-unmanaged") {
        Tunnel wg = tunnelOf("wg0", {}, false, {}, false);
        wg.approved = true;
        m_vpn.detected = {wg};
        m_vpn.interfaceName = wg.interface;
        m_vpn.providerName.clear();
        m_vpn.location.clear();
        m_vpn.connected = m_vpn.canConnect = false;
        m_vpn.statusText = tr("VPN is off, so torrents are held back");
    } else if (m_scenario == "vpn-pending" || m_scenario == "vpn-cancelled") {
        m_vpn.detected << nord;
        m_vpn.selectedInterface = nord.interface;
    } else if (m_scenario == "vpn-applying") {
        m_vpn.detected << nord;
        m_vpn.selectedInterface = nord.interface;
        m_vpn.applying = true;
        m_vpn.applyMessage = tr("Locking Echo to %1…").arg(nord.provider);
        m_vpn.statusText = m_vpn.applyMessage;
    }
}

// As the real one decides it (lockstate.h), from invented evidence.
void FakeBackend::publishVpn() {
    Lock::Evidence evidence;
    evidence.configured = m_vpn.configured;
    evidence.applying = m_vpn.applying;
    evidence.startFailed = m_engine.state == Engine::Error;
    evidence.present = m_vpn.connected;
    evidence.lockedIndex = 7;
    evidence.currentIndex = m_scenario == "vpn-mismatch" || m_scenario == "vpn-back" ? 8 : 7;
    evidence.route = Lock::Check::Passed;
    evidence.probe = m_scenario == "vpn-notraffic" ? Lock::Check::Failed : Lock::Check::Passed;
    evidence.table = m_scenario == "vpn-unfiltered" ? Lock::Check::Failed : Lock::Check::Passed;
    evidence.unit = Lock::Check::Passed;
    evidence.engineUp = m_engine.state != Engine::Stopped && m_engine.state != Engine::Error;
    evidence.engineTied = m_vpn.locked && !m_engine.vpnBlocked;
    evidence.exposed = m_vpn.exposed;
    m_vpn.lockState = Lock::state(evidence);
    emit vpnChanged(m_vpn);
}

void FakeBackend::publishSetup() {
    emit setupChanged(m_setup);
}

const Tunnel *FakeBackend::tunnel(const QString &interface) const {
    for (const Tunnel &t : m_vpn.detected)
        if (t.interface == interface)
            return &t;
    return nullptr;
}

void FakeBackend::follow(const QString &interface) {
    const Tunnel *t = tunnel(interface);
    m_vpn.connected = t && t->connected;
    m_vpn.canConnect = t && t->canConnect;
    m_vpn.location = t && t->connected ? t->location : QString();
}

void FakeBackend::lockTo(const QString &interface) {
    const Tunnel *found = tunnel(interface);
    if (!found)
        return;
    m_vpn.providerName = found->provider;
    m_vpn.interfaceName = interface;
    m_vpn.selectedInterface.clear();
    for (Tunnel &t : m_vpn.detected)
        if (t.interface == interface)
            t.approved = true;
    follow(interface);
    m_vpn.configured = true;
    m_vpn.locked = m_vpn.connected;
    m_engine.vpnBlocked = !m_vpn.connected;
    m_engine.state = Engine::Ready;
    m_engine.stateText = tr("Ready");
    m_vpn.statusText = !m_vpn.connected            ? tr("VPN is off, so torrents are held back")
                       : m_vpn.location.isEmpty() ? tr("VPN connected")
                                                  : tr("Protected through %1").arg(m_vpn.location);
}

void FakeBackend::detectVpns() {
    publishVpn();
}

void FakeBackend::selectInterface(const QString &interface) {
    // Before setup the VPN shown is the one picked.
    if (!m_vpn.configured) {
        m_vpn.selectedInterface = interface;
        follow(interface);
    } else {
        m_vpn.selectedInterface = interface == m_vpn.interfaceName ? QString() : interface;
    }
    publishVpn();
}

void FakeBackend::applyLock() {
    const QString wanted = m_vpn.selectedInterface.isEmpty() ? m_vpn.interfaceName : m_vpn.selectedInterface;
    const Tunnel *found = tunnel(wanted);
    if (!found || !found->usable)
        return emit applyFinished(false, tr("That VPN can't be used"));
    const VpnStatus before = m_vpn;
    const EngineStatus engineBefore = m_engine;
    const QString name = found->provider.isEmpty() ? wanted : found->provider;
    m_vpn.applying = true;
    m_vpn.applyMessage = tr("Locking Echo to %1…").arg(name);
    publishVpn();
    QTimer::singleShot(kStep, this, [this, wanted, name, before, engineBefore] {
        if (m_scenario == "vpn-cancelled") {
            m_vpn = before;
            m_engine = engineBefore;
            publishVpn();
            return emit applyFinished(false, tr("Cancelled. Nothing was changed"));
        }
        m_scenario = "normal";
        m_vpn.applying = false;
        m_vpn.applyMessage.clear();
        lockTo(wanted);
        publish();
        publishVpn();
        emit applyFinished(true, tr("Echo is locked to %1").arg(name));
    });
}

void FakeBackend::changeFolders() {
    m_setup.lastError.clear();
    // Before setup nothing is waiting: runSetup takes what it is given.
    if (!m_setup.needsSetup)
        m_setup.foldersPendingApply = true;
    publishSetup();
}

void FakeBackend::setDownloadDir(const QString &path) {
    if (!RootSide::validFolder(path)) {
        m_setup.lastError = tr("That folder can't be used");
        return publishSetup();
    }
    m_setup.downloadDir = path;
    changeFolders();
}

void FakeBackend::setFilmsEnabled(bool on) {
    m_setup.filmsEnabled = on;
    changeFolders();
}

void FakeBackend::setFilmsDir(const QString &path) {
    if (!RootSide::validFolder(path)) {
        m_setup.lastError = tr("That folder can't be used");
        return publishSetup();
    }
    m_setup.filmsDir = path;
    changeFolders();
}

void FakeBackend::browseDownloadDir() {
    QTimer::singleShot(0, this, [this] { emit downloadDirChosen(internalDownloads + "/Torrents"); });
}

void FakeBackend::browseFilmsDir() {
    QTimer::singleShot(0, this, [this] { emit filmsDirChosen(QStringLiteral("/home/demo/Films")); });
}

void FakeBackend::runSetup(const QString &interface, const QString &, const QString &downloadDir, bool filmsEnabled,
                           const QString &filmsDir) {
    const Tunnel *found = tunnel(interface);
    if (!found || !found->usable || RootSide::setupArguments(interface, downloadDir, filmsEnabled, filmsDir).isEmpty()) {
        m_setup.lastError = tr("Choose a VPN and a folder that can be used. No system files were changed");
        publishSetup();
        return emit setupFinished(false, m_setup.lastError);
    }
    m_setup.applying = true;
    m_setup.lastError.clear();
    m_setup.applyMessage = tr("Locking Echo to %1 and starting engine…")
                               .arg(found->provider.isEmpty() ? interface : found->provider);
    publishSetup();
    QTimer::singleShot(kStep, this, [this, interface, downloadDir, filmsEnabled, filmsDir] {
        m_setup.applying = false;
        m_setup.applyMessage.clear();
        if (m_scenario == "vpn-cancelled") {
            m_setup.lastError = tr("Setup was not finished. No system files were changed");
            publishSetup();
            return emit setupFinished(false, m_setup.lastError);
        }
        m_setup.needsSetup = false;
        m_setup.downloadDir = downloadDir;
        m_setup.filmsEnabled = filmsEnabled;
        m_setup.filmsDir = filmsEnabled ? filmsDir : QString();
        m_scenario = "empty";
        lockTo(interface);
        publish();
        publishVpn();
        publishSetup();
        emit setupFinished(true, tr("Echo is set up"));
    });
}

void FakeBackend::applyFolders() {
    QTimer::singleShot(kStep, this, [this] {
        if (m_scenario == "vpn-cancelled")
            return emit foldersFinished(false, tr("Cancelled. Nothing was changed"));
        m_setup.foldersPendingApply = false;
        publishSetup();
        emit foldersFinished(true, tr("The folders are allowed"));
    });
}

void FakeBackend::publishEngine() {

    m_engine.downRate = m_engine.upRate = 0;
    for (const TorrentData &t : std::as_const(m_torrents)) {
        m_engine.downRate += t.downRate;
        m_engine.upRate += t.upRate;
    }
    emit engineChanged(m_engine);
}

void FakeBackend::publish() {
    publishEngine();
    emit torrentsChanged(m_torrents);
    publishRenames();
    publishDetails();
}

void FakeBackend::prepare(TorrentData &t, qint64 done, int ahead) {
    t.state = TorrentState::Preparing;
    t.prepareTotal = t.sizeBytes;
    t.preparedBytes = done;
    t.prepareAhead = ahead;
    t.prepareRate = ahead == 0 ? 110 * MiB : 0;
    t.prepareEta = ahead == 0 ? (t.prepareTotal - done) / t.prepareRate : -1;
}

// The fake drive is plugged back in after a few seconds.
void FakeBackend::returnDrive() {
    m_scenario = "normal";
    load();
    publish();
    publishVpn();
    emit driveReturned(m_engine.driveName);
}

void FakeBackend::fill() {
    TorrentData *first = nullptr;
    for (TorrentData &t : m_torrents) {
        if (t.state != TorrentState::Preparing || t.prepareAhead < 0)
            continue;
        if (t.prepareAhead == 0)
            first = &t;
    }
    if (!first)
        return;
    first->preparedBytes = std::min(first->prepareTotal, first->preparedBytes + first->prepareRate);
    first->prepareEta = (first->prepareTotal - first->preparedBytes) / first->prepareRate;
    if (first->preparedBytes < first->prepareTotal)
        return;
    go(*first);
    for (TorrentData &t : m_torrents)
        if (t.state == TorrentState::Preparing && t.prepareAhead > 0)
            prepare(t, t.preparedBytes, t.prepareAhead - 1);
}

void FakeBackend::tick() {
    ++m_ticks;
    if (m_scenario == "drive-returns" && m_ticks >= 3)
        return returnDrive();
    if (m_engine.state != Engine::Ready || !m_engine.driveMounted || !m_vpn.connected || m_engine.vpnBlocked
        || m_vpn.lockState != Lock::State::On)
        return;
    fill();
    for (int i = 0; i < m_torrents.size(); ++i) {
        TorrentData &t = m_torrents[i];
        // A repeatable wobble between 75% and 125%.
        const int wobble = 75 + (m_ticks * 17 + i * 29) % 51;
        const qint64 limit = m_engine.altSpeed ? 8 : 1;
        if (t.state == TorrentState::Downloading) {
            t.downRate = 6 * MiB * wobble / 100 / limit;
            t.upRate = 400 * 1024 * wobble / 100 / limit;
            t.doneBytes = std::min(t.sizeBytes, t.doneBytes + t.downRate);
            t.progress = double(t.doneBytes) / t.sizeBytes;
            t.eta = (t.sizeBytes - t.doneBytes) / t.downRate;
            if (t.doneBytes == t.sizeBytes) {
                t.finished = true;
                go(t);
            }
        } else if (t.state == TorrentState::Seeding) {
            t.upRate = 900 * 1024 * wobble / 100 / limit;
        }
    }
    publish();
}

TorrentData *FakeBackend::find(const QString &hash) {
    for (TorrentData &t : m_torrents)
        if (t.hash == hash)
            return &t;
    return nullptr;
}

const TorrentData *FakeBackend::find(const QString &hash) const {
    return const_cast<FakeBackend *>(this)->find(hash);
}

void FakeBackend::stop(TorrentData &t) {
    t.state = TorrentState::Paused;
    t.downRate = t.upRate = 0;
    t.eta = -1;
    t.peers = 0;
    t.preparedBytes = t.prepareTotal = t.prepareRate = 0;
    t.prepareEta = -1;
    t.prepareAhead = -1;
}

void FakeBackend::go(TorrentData &t) {
    stop(t);
    t.errorText.clear();
    t.state = t.finished ? TorrentState::Seeding : TorrentState::Downloading;
    if (m_vpn.connected) {
        t.upRate = 400 * 1024;
        t.downRate = t.finished ? 0 : 6 * MiB;
        t.eta = t.finished ? -1 : (t.sizeBytes - t.doneBytes) / t.downRate;
        t.peers = 12;
    }
}

bool FakeBackend::running(const QString &action) {
    if (m_engine.state == Engine::Ready || m_engine.state == Engine::Preparing)
        return true;
    emit actionFinished(action, false, tr("The engine isn't running"));
    return false;
}

void FakeBackend::startEngine() {
    if (m_engine.state != Engine::Stopped && m_engine.state != Engine::Error && m_scenario != "vpn-back")
        return emit actionFinished("startEngine", true, tr("The engine is already running"));
    m_engine.state = Engine::Starting;
    m_engine.stateText = tr("Starting the engine…");
    publishEngine();
    QTimer::singleShot(600, this, [this] {
        m_scenario = "normal";
        load();
        publish();
        publishVpn();
        publishSetup();
        emit actionFinished("startEngine", true, tr("Engine started"));
    });
}

void FakeBackend::stopEngine() {
    if (!running("stopEngine"))
        return;
    m_scenario = "engine-stopped";
    load();
    publish();
    publishVpn();
    publishSetup();
    emit actionFinished("stopEngine", true, tr("Engine stopped"));
}

void FakeBackend::add(const QString &hash, const QString &name, const QString &magnet) {
    if (find(hash))
        return emit actionFinished("add", false, tr("That torrent is already in the list"));
    TorrentData t = torrent(name, TorrentState::Downloading, 700 * MiB, 0);
    t.hash = hash;
    t.magnet = magnet;
    if (!m_vpn.connected) {
        t.downRate = t.upRate = 0;
        t.eta = -1;
        t.peers = 0;
    }
    m_torrents << t;
    publish();
    emit actionFinished("add", true, tr("Added %1").arg(name));
}

void FakeBackend::addMagnet(const QString &magnet) {
    if (!running("add"))
        return;
    const QUrlQuery query{QUrl(magnet)};
    const QString hash = query.queryItemValue("xt").section(':', -1).toLower();
    const QString name = query.queryItemValue("dn", QUrl::FullyDecoded);
    add(hash, name.isEmpty() ? hash : name, magnet);
}

void FakeBackend::addFile(const QUrl &file) {
    if (!running("add"))
        return;
    const QFileInfo info(file.toLocalFile());
    if (!info.isFile() || !info.isReadable())
        return emit actionFinished("add", false, tr("Can't read %1").arg(info.fileName()));
    const QString name = info.completeBaseName();
    add(hashOf(name), name, "magnet:?xt=urn:btih:" + hashOf(name));
}

void FakeBackend::pause(const QString &hash) {
    TorrentData *t = running("pause") ? find(hash) : nullptr;
    if (!t)
        return;
    stop(*t);
    publish();
    emit actionFinished("pause", true, tr("Paused %1").arg(t->name));
}

void FakeBackend::resume(const QString &hash) {
    TorrentData *t = running("resume") ? find(hash) : nullptr;
    if (!t)
        return;
    if (!m_engine.driveMounted)
        return emit actionFinished("resume", false, tr("The drive %1 isn't connected").arg(m_engine.driveName));
    if (t->state == TorrentState::Preparing)
        return emit actionFinished("resume", true, tr("%1 is already being prepared").arg(t->name));
    go(*t);
    publish();
    emit actionFinished("resume", true, tr("Resumed %1").arg(t->name));
}

void FakeBackend::pauseAll() {
    if (!running("pauseAll"))
        return;
    for (TorrentData &t : m_torrents)
        stop(t);
    publish();
    emit actionFinished("pauseAll", true, tr("Paused every torrent"));
}

void FakeBackend::resumeAll() {
    if (!running("resumeAll"))
        return;
    if (!m_engine.driveMounted)
        return emit actionFinished("resumeAll", false,
                                   tr("The drive %1 isn't connected").arg(m_engine.driveName));
    for (TorrentData &t : m_torrents)
        if (t.state != TorrentState::Preparing)
            go(t);
    publish();
    emit actionFinished("resumeAll", true, tr("Resumed every torrent"));
}

void FakeBackend::verify(const QString &hash) {
    TorrentData *t = running("verify") ? find(hash) : nullptr;
    if (!t)
        return;
    if (t->state == TorrentState::Preparing)
        return emit actionFinished("verify", false, tr("%1 is being prepared").arg(t->name));
    stop(*t);
    t->errorText.clear();
    t->state = TorrentState::Checking;
    publish();
    emit actionFinished("verify", true, tr("Checking %1").arg(t->name));
}

void FakeBackend::remove(const QString &hash, bool trashFiles) {
    TorrentData *t = running("remove") ? find(hash) : nullptr;
    if (!t)
        return;
    const QString name = t->name;
    m_torrents.removeIf([&](const TorrentData &other) { return other.hash == hash; });
    m_details.remove(hash);
    publish();
    emit actionFinished("remove", true,
                        trashFiles ? tr("Removed %1 and moved its files to the trash").arg(name)
                                   : tr("Removed %1").arg(name));
}

void FakeBackend::setAltSpeed(bool on) {
    if (!running("altSpeed"))
        return;
    m_engine.altSpeed = on;
    publishEngine();
    emit actionFinished("altSpeed", true, on ? tr("Slow speed limits on") : tr("Slow speed limits off"));
}

DetailsData &FakeBackend::detailsFor(const TorrentData &t) {
    DetailsData &d = m_details[t.hash];
    if (d.hash.isEmpty()) {
        d.hash = t.hash;
        d.info = {{"hash", t.hash},
                  {"name", t.name},
                  {"folder", t.folder},
                  {"sizeBytes", t.sizeBytes},
                  {"uploadedBytes", t.doneBytes / 3},
                  {"ratio", t.doneBytes ? 0.33 : 0.0},
                  {"addedAt", QDateTime(QDate(2026, 12, 1), QTime(9, 30))},
                  {"comment", "Invented data"},
                  {"creator", "Echo fake backend"},
                  {"pieceCount", int(t.sizeBytes / (4 * MiB))},
                  {"pieceSize", 4 * MiB},
                  {"isPrivate", false},
                  {"magnet", t.magnet}};
        d.files = {{0, t.name, t.sizeBytes, t.progress, true, 0},
                   {1, "SHA256SUMS", 4096, 1, true, 1},
                   {2, "extras/release-notes.txt", 18000, 0, false, -1}};
        d.options = {{"downloadLimited", false}, {"downloadLimit", 0},
                     {"uploadLimited", false},   {"uploadLimit", 0},
                     {"seedRatioMode", "global"}, {"seedRatioLimit", 2.0},
                     {"sequential", false},      {"honorsSessionLimits", true}};
    }
    d.files[0].progress = t.progress;
    d.peers.clear();
    static const char *clients[] = {"Transmission 4.1.4", "qBittorrent 5.1", "Deluge 2.2", "rTorrent 0.15"};
    for (int i = 0; i < std::min(t.peers, 4); ++i)
        d.peers << PeerData{QString("198.51.100.%1:%2").arg(10 + i).arg(51413 + i), clients[i], (i + 1) / 5.0,
                            t.downRate / 4, t.upRate / 4};
    return d;
}

void FakeBackend::publishDetails() {
    if (m_selected.isEmpty())
        return;
    const TorrentData *t = find(m_selected);
    emit detailsChanged(t ? detailsFor(*t) : DetailsData{});
}

void FakeBackend::selectDetails(const QString &hash) {
    m_selected = hash;
    publishDetails();
}

void FakeBackend::setFileWanted(const QString &hash, int index, bool wanted) {
    const TorrentData *t = running("file") ? find(hash) : nullptr;
    if (!t)
        return;
    DetailsData &d = detailsFor(*t);
    if (index < 0 || index >= d.files.size())
        return;
    d.files[index].wanted = wanted;
    publishDetails();
    emit actionFinished("file", true,
                        wanted ? tr("Downloading %1").arg(d.files[index].name)
                               : tr("Skipping %1").arg(d.files[index].name));
}

void FakeBackend::setFilePriority(const QString &hash, int index, int priority) {
    const TorrentData *t = running("file") ? find(hash) : nullptr;
    if (!t)
        return;
    DetailsData &d = detailsFor(*t);
    if (index < 0 || index >= d.files.size())
        return;
    d.files[index].priority = priority;
    publishDetails();
    emit actionFinished("file", true, tr("Priority set for %1").arg(d.files[index].name));
}

void FakeBackend::setOption(const QString &hash, const QString &key, const QVariant &value) {
    const TorrentData *t = running("option") ? find(hash) : nullptr;
    if (!t)
        return;
    detailsFor(*t).options.insert(key, value);
    publishDetails();
    emit actionFinished("option", true, tr("Option saved"));
}

void FakeBackend::connectVpn() {
    if (!m_vpn.canConnect) {
        m_vpn.connectError = tr("Echo can't connect this VPN. Connect it yourself");
        publishVpn();
        return emit actionFinished("connectVpn", false, m_vpn.connectError);
    }
    m_vpn.connectError.clear();
    m_vpn.connecting = true;
    m_vpn.statusText = tr("Connecting…");
    publishVpn();
    QTimer::singleShot(600, this, [this] {
        const QString interface = m_vpn.selectedInterface.isEmpty() ? m_vpn.interfaceName : m_vpn.selectedInterface;
        m_vpn.connecting = false;
        m_vpn.connected = true;
        m_vpn.locked = m_vpn.configured;
        m_engine.vpnBlocked = false;
        for (Tunnel &t : m_vpn.detected)
            if (t.interface == interface) {
                t.connected = t.carriesPublicRoute = true;
                if (t.location.isEmpty())
                    t.location = "Amsterdam";
                m_vpn.location = t.location;
            }
        m_vpn.statusText = tr("Protected through %1").arg(m_vpn.location);
        for (TorrentData &t : m_torrents)
            if (t.state == TorrentState::Downloading || t.state == TorrentState::Seeding)
                go(t);
        publish();
        publishVpn();
        emit actionFinished("connectVpn", true, tr("VPN connected"));
    });
}

void FakeBackend::publishRenames() {
    emit renamesChanged(m_renames, m_autoRename);
}

void FakeBackend::renameTorrent(const QString &hash, const QString &name) {
    for (RenameData &r : m_renames) {
        TorrentData *t = find(hash);
        if (r.hash != hash || r.state != "offer" || !t)
            continue;
        r.state = "renamed";
        r.to = name;
        r.manual = true;
        r.dismissed = false;
        t->name = name;
        publish();
        return emit actionFinished("rename", true, tr("Renamed to %1").arg(name));
    }
    emit actionFinished("rename", false, tr("It has changed since, so nothing was renamed"));
}

void FakeBackend::undoRename(const QString &hash) {
    for (RenameData &r : m_renames) {
        TorrentData *t = find(hash);
        if (r.hash != hash || r.state != "renamed" || !t)
            continue;
        r.state = "undone";
        t->name = r.from;
        publish();
        return emit actionFinished("undoRename", true, tr("The name is %1 again").arg(r.from));
    }
    emit actionFinished("undoRename", false, tr("It has changed since, so nothing was renamed"));
}

void FakeBackend::dismissRename(const QString &hash) {
    for (RenameData &r : m_renames)
        if (r.hash == hash)
            r.dismissed = true;
    publishRenames();
}

void FakeBackend::setAutoRename(bool on) {
    m_autoRename = on;
    publishRenames();
}

MovieSuggestion FakeBackend::suggestMovie(const QString &hash, const QString &folderName) const {
    const TorrentData *t = find(hash);
    if (!t)
        return {};
    MovieSuggestion s;
    s.folderName = folderName.trimmed();
    // As the real engine does: a name already in Echo's form is used as it is.
    static const QRegularExpression whole("^.+ \\((?:19|20)\\d\\d\\) \\(\\d{3,4}p\\)(?: \\((?:DV|HDR)\\))?$");
    if (s.folderName.isEmpty() && whole.match(t->name).hasMatch())
        s.folderName = t->name;
    if (s.folderName.isEmpty()) {
        // "The.Paper.Lighthouse.2019.1080p" becomes "The Paper Lighthouse (2019)".
        static const QRegularExpression film("^(.+?)[. _]\\(?((?:19|20)[0-9]{2})\\)?(?:[. _]|$)");
        const auto match = film.match(t->name);
        s.folderName = match.hasMatch()
            ? QString("%1 (%2)").arg(match.captured(1).replace('.', ' ').replace('_', ' '), match.captured(2))
            : t->name.section('.', 0, 0).left(80);
        s.folderName.replace('/', '-');
    }
    s.targetPath = films + "/" + s.folderName;
    s.exists = m_moved.contains(s.folderName);
    if (!m_engine.driveMounted)
        s.note = tr("The drive %1 isn't connected").arg(m_engine.driveName);
    else if (s.exists)
        s.note = tr("A folder with this name is already there");
    else if (!t->finished)
        s.note = tr("The download isn't finished yet");
    return s;
}

void FakeBackend::moveMovie(const QString &hash, const QString &folderName) {
    if (!m_setup.filmsEnabled)
        return emit actionFinished("move", false, tr("Organising films is off"));
    QTimer::singleShot(500, this, [this, hash, folderName] {
        const MovieSuggestion s = suggestMovie(hash, folderName);
        TorrentData *t = find(hash);
        QString problem;
        if (!t)
            problem = tr("That torrent isn't in the list");
        else if (!m_engine.driveMounted || s.exists || !t->finished)
            problem = s.note;
        const QString message = problem.isEmpty() ? tr("Moved to %1").arg(s.targetPath) : problem;
        if (problem.isEmpty()) {
            m_moved << s.folderName;
            t->folder = s.targetPath;
            t->filed = true;
            t->name = s.folderName;
            if (const auto known = m_details.find(hash); known != m_details.end()) {
                known->info.insert("name", t->name);
                known->info.insert("folder", t->folder);
                known->files[0].name = t->name;
            }
            publish();
        }
        emit movieMoved(hash, problem.isEmpty(), problem.isEmpty() ? s.targetPath : QString(), message);
        emit actionFinished("move", problem.isEmpty(), message);
    });
}
