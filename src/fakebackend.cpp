#include "fakebackend.h"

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
            "filling", "drive-returns", "vpn-back", "renamed", "rename-offer"};
}

FakeBackend::FakeBackend(const QString &scenario, QObject *parent) : Backend(parent), m_scenario(scenario) {
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &FakeBackend::tick);
}

void FakeBackend::start() {
    load();
    publish();
    emit vpnChanged(m_vpn);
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
    m_vpn = {};
    m_vpn.connected = true;
    m_vpn.locked = true;
    m_vpn.location = "Amsterdam";
    m_vpn.statusText = tr("Protected through %1").arg(m_vpn.location);
    m_torrents.clear();
    m_details.clear();
    m_renames.clear();

    if (m_scenario == "empty")
        return;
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
    }
    // The tunnel was made anew and the engine hasn't been restarted since.
    if (m_scenario == "vpn-back") {
        m_engine.vpnBlocked = true;
        m_vpn.locked = false;
        m_vpn.statusText = tr("The VPN is back, but the engine has to be restarted to use it");
        for (TorrentData &t : m_torrents)
            t.downRate = t.upRate = 0;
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
    if (m_engine.state != Engine::Ready || !m_engine.driveMounted || !m_vpn.connected || m_engine.vpnBlocked)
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
        emit vpnChanged(m_vpn);
        emit actionFinished("startEngine", true, tr("Engine started"));
    });
}

void FakeBackend::stopEngine() {
    if (!running("stopEngine"))
        return;
    m_scenario = "engine-stopped";
    load();
    publish();
    emit vpnChanged(m_vpn);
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
    m_vpn.connecting = true;
    m_vpn.statusText = tr("Connecting…");
    emit vpnChanged(m_vpn);
    QTimer::singleShot(600, this, [this] {
        m_vpn.connecting = false;
        m_vpn.connected = true;
        m_engine.vpnBlocked = false;
        m_vpn.location = "Amsterdam";
        m_vpn.statusText = tr("Protected through %1").arg(m_vpn.location);
        for (TorrentData &t : m_torrents)
            if (t.state == TorrentState::Downloading || t.state == TorrentState::Seeding)
                go(t);
        emit vpnChanged(m_vpn);
        publish();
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
            t->name = s.folderName;
            publish();
        }
        emit movieMoved(hash, problem.isEmpty(), problem.isEmpty() ? s.targetPath : QString(), message);
        emit actionFinished("move", problem.isEmpty(), message);
    });
}
