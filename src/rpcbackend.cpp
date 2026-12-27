#include "rpcbackend.h"

#include "safefile.h"
#include "tunnelprobe.h"

#include "held.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QProcess>

#include "enginepolicy.h"
#include "movienames.h"
#include "offthread.h"

namespace {

const QJsonArray sessionFields{"alt_speed_enabled", "peer_port", "lpd_enabled", "port_forwarding_enabled"};
const QJsonArray listFields{"hash_string",    "name",          "status",          "percent_done",
                            "size_when_done", "left_until_done", "rate_download", "rate_upload",
                            "eta",            "error",         "error_string",    "download_dir",
                            "peers_connected", "recheck_progress", "metadata_percent_complete"};
const QJsonArray detailFields{"hash_string",     "name",             "download_dir",
                              "total_size",      "uploaded_ever",    "upload_ratio",
                              "added_date",      "comment",          "creator",
                              "piece_count",     "piece_size",       "is_private",
                              "magnet_link",     "files",            "file_stats",
                              "peers",           "download_limited", "download_limit",
                              "upload_limited",  "upload_limit",     "seed_ratio_mode",
                              "seed_ratio_limit", "sequential_download", "honors_session_limits"};

QJsonArray ids(const QStringList &hashes) {
    return QJsonArray::fromStringList(hashes);
}

bool isHash(const QString &text) {
    if (text.size() != 40)
        return false;
    for (const QChar c : text)
        if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
            return false;
    return true;
}

} // namespace

namespace {

// The engine's magnet link goes to the clipboard, and from there maybe into a
// terminal: only a link, all in one piece.
QString magnetOf(const QJsonValue &value) {
    const QString link = value.toString().left(8192);
    for (const QChar c : link)
        if (c.unicode() <= 0x20 || (c.unicode() >= 0x7f && c.unicode() <= 0x9f) || c.isSpace())
            return {};
    return Engine::isMagnet(link) ? link : QString();
}

} // namespace

QString RpcBackend::plain(const QString &text) {
    QString result;
    result.reserve(std::min<qsizetype>(text.size(), 500));
    for (const QChar c : text) {
        const ushort u = c.unicode();
        if (u == '\n' || u == '\t' || u == '\r')
            result += ' ';
        else if (u >= 0x20 && !(u >= 0x7f && u <= 0x9f) && !(u >= 0x202a && u <= 0x202e)
                 && !(u >= 0x2066 && u <= 0x2069))
            result += c;
        if (result.size() >= 500)
            break;
    }
    return result;
}

Engine::State RpcBackend::judge(const Signs &s, int graceMs) {
    if (!s.alive) {
        if (s.starting)
            return Engine::Starting;
        return s.unitFailed ? Engine::Error : Engine::Stopped;
    }
    if (s.badAnswer)
        return Engine::Error;
    // From here the daemon is running, so it is never "stopped".
    if (s.writing)
        return Engine::Preparing;
    if (s.unreachable && s.ageMs >= 0 && s.ageMs < 30000)
        return Engine::Starting;
    if (s.wasPreparing && (s.diskWait || s.idleMs < graceMs))
        return Engine::Preparing;
    return s.silentMs < graceMs ? Engine::Starting : Engine::Error;
}

RpcBackend::RpcBackend(const RpcOptions &options, QObject *parent)
    : Backend(parent), m_options(options), m_rpc(this), m_vpn(options, this), m_store(options.configDir) {
    connect(&m_mounts, &MountWatcher::changed, this, [this] {
        if (!m_started)
            return;
        checkDrive([this] {
            publish();
            refresh();
        });
    });
    m_pollTimer.setSingleShot(true);
    m_silentTimer.setSingleShot(true);
    m_driveTimer.setSingleShot(true);
    m_driveTimer.setInterval(1000);
    connect(&m_driveTimer, &QTimer::timeout, this, [this] {
        // Still no answer: mounted is known, so go on as if the folder is there.
        if (!m_driveKnown) {
            m_drive.mounted = m_drive.folder = m_options.downloadMount.isEmpty()
                || Probe::mountPoints().contains(m_options.downloadMount);
            m_driveKnown = true;
        }
        releaseDriveWaiters();
    });
    m_lookTimer.setInterval(std::min(1000, options.silentAfterMs));
    connect(&m_pollTimer, &QTimer::timeout, this, &RpcBackend::poll);
    connect(&m_silentTimer, &QTimer::timeout, this, [this] {
        m_silent = true;
        if (!m_silentSince.isValid())
            m_silentSince.start();
        m_lastFailure = RpcReply::Timeout;
        look();
        m_lookTimer.start();
    });
    connect(&m_lookTimer, &QTimer::timeout, this, &RpcBackend::look);
    // A filed film has a new name and folder: the details say so at once.
    connect(this, &Backend::movieMoved, this, [this](const QString &hash, bool ok) {
        if (ok && hash == m_selected)
            refreshDetails();
    });
    connect(&m_vpn, &VpnMonitor::changed, this, [this] {
        m_probed.invalidate();
        publishVpn();
        refresh();
    });
}

void RpcBackend::start() {
    if (m_started)
        return;
    m_started = true;
    m_lock = m_options.readRecord();
    m_options.useLock(m_lock);
    m_vpn.setOptions(m_options);
    publishSetup();
    loadPending();
    readQueue();
    m_vpn.start();
    // The helper guards the drives; started here if login didn't.
    if (!m_options.commandLine)
        startKeeper();
    checkDrive([this] {
        if (m_options.commandLine || m_options.configBroken)
            return poll();
        const RpcOptions options = m_options;
        // A first run writes the settings, even with the drive away: the folder
        // is only named there, never created.
        OffThread::run(this, [options] { return createEngineSettings(options, options.downloadDir); },
                       [this](bool) { poll(); });
    });
}

void RpcBackend::deliver(std::function<void()> done) {
    m_courier = true;
    m_delivered = std::move(done);
    loadPending();
    readQueue();
    checkDrive([this] {
        withSocket([this] {
            const RpcOptions options = m_options;
            OffThread::run(this, [options] {
                return options.findDaemon ? options.findDaemon(options.engineDir)
                                          : Probe::findDaemon(options.engineDir);
            }, [this](qint64 pid) {
                rpc("session_get", {{"fields", sessionFields}}, m_options.requestTimeoutMs,
                    [this, pid](const RpcReply &reply) {
                        if (!reply.ok())
                            return sent();
                        m_sessionPid = pid;
                        m_peerPort = reply.result.value("peer_port").toInt();
                        m_leaky = reply.result.value("lpd_enabled").toBool(true)
                            || reply.result.value("port_forwarding_enabled").toBool(true);
                        m_announcing = reply.result.value("lpd_enabled").toBool()
                            || reply.result.value("port_forwarding_enabled").toBool();
                        ifTied([this] {
                            sendPending();
                            sent();
                        }, [this] { sent(); });
                    });
            });
        });
    });
}

void RpcBackend::setVisible(bool visible) {
    if (visible == m_visible)
        return;
    m_visible = visible;
    if (visible)
        refresh();
}

// The socket's path comes from the engine's settings, so it is read again for
// each poll, off the GUI thread.
void RpcBackend::withSocket(std::function<void()> then) {
    const RpcOptions options = m_options;
    OffThread::run(this, [options] { return engineSocket(options); },
                   [this, then = std::move(then)](const QString &socket) {
                       m_rpc.setSocketPath(socket);
                       then();
                   });
}

void RpcBackend::rpc(const QString &method, const QJsonObject &params, int timeoutMs, RpcClient::Handler handler) {
    m_rpc.call(method, params, timeoutMs, std::move(handler));
}

void RpcBackend::refresh() {
    if (!m_started)
        return;
    if (m_polling) {
        m_again = true;
        return;
    }
    m_pollTimer.start(0);
}

void RpcBackend::schedule() {
    int wait = m_visible ? m_options.pollVisibleMs : m_options.pollHiddenMs;
    // Back off while nothing answers.
    if (m_failures > 0)
        wait = std::max(wait, std::min(15000, m_options.pollVisibleMs << std::min(m_failures - 1, 4)));
    m_pollTimer.start(m_again ? 0 : wait);
    m_again = false;
}

void RpcBackend::poll() {
    if (m_polling)
        return;
    m_polling = true;
    m_pollTimer.stop();
    loadPending();
    checkDrive([] {});
    m_vpn.refresh();
    withSocket([this] {
        // Armed for every poll: a daemon just started can freeze at once.
        m_silentTimer.start(m_options.silentAfterMs);
        // The state of the process before it has had time to go quiet, to
        // compare with when it has.
        if (!m_silent)
            look();
        const RpcOptions options = m_options;
        const qint64 likely = m_pid;
        OffThread::run(this, [options, likely] {
            return options.findDaemon ? options.findDaemon(options.engineDir)
                                      : Probe::findDaemon(options.engineDir, likely);
        }, [this](qint64 pid) {
        m_askedPid = pid;
        rpc("session_get", {{"fields", sessionFields}}, m_options.requestTimeoutMs, [this](const RpcReply &reply) {
            if (!reply.ok())
                return pollFailed(reply);
            m_sessionPid = m_askedPid;
            m_altSpeed = reply.result.value("alt_speed_enabled").toBool();
            m_peerPort = reply.result.value("peer_port").toInt();
            m_leaky = reply.result.value("lpd_enabled").toBool(true)
                || reply.result.value("port_forwarding_enabled").toBool(true);
            m_announcing = reply.result.value("lpd_enabled").toBool()
                || reply.result.value("port_forwarding_enabled").toBool();
            pollTorrents();
        });
        });
    });
}

void RpcBackend::pollTorrents() {
    rpc("torrent_get", {{"fields", listFields}}, m_options.requestTimeoutMs, [this](const RpcReply &reply) {
        if (!reply.ok())
            return pollFailed(reply);
        readTorrents(reply.result.value("torrents").toArray());
        // Also what was already running when first seen.
        stopOnMissingDrive();
        QStringList unknown;
        for (const TorrentData &torrent : std::as_const(m_torrents))
            if (m_known.value(torrent.hash).files.isEmpty())
                unknown << torrent.hash;
        pollFiles(unknown, [this] { pollDetails(); });
    });
}

// The names and sizes of files don't change from one second to the next, so
// they are asked for once per torrent.
void RpcBackend::pollFiles(const QStringList &hashes, std::function<void()> then) {
    if (hashes.isEmpty())
        return then();
    rpc("torrent_get", {{"ids", ids(hashes)}, {"fields", QJsonArray{"hash_string", "files", "magnet_link"}}},
        m_options.requestTimeoutMs, [this, then = std::move(then)](const RpcReply &reply) {
            if (!reply.ok())
                return pollFailed(reply);
            for (const QJsonValue &value : reply.result.value("torrents").toArray()) {
                const QJsonObject t = value.toObject();
                const QString hash = t.value("hash_string").toString().toLower();
                if (!m_known.contains(hash))
                    continue;
                Known &known = m_known[hash];
                known.magnet = magnetOf(t.value("magnet_link"));
                known.files.clear();
                known.lengths.clear();
                for (const QJsonValue &file : t.value("files").toArray()) {
                    known.files << file.toObject().value("name").toString();
                    known.lengths << file.toObject().value("length").toInteger();
                }
                for (TorrentData &torrent : m_torrents)
                    if (torrent.hash == hash) {
                        torrent.magnet = known.magnet;
                        torrent.video = known.video = !videoFile(known).isEmpty();
                    }
            }
            then();
        });
}

void RpcBackend::pollDetails() {
    const QString selected = m_selected;
    if (selected.isEmpty())
        return pollLock();
    rpc("torrent_get", {{"ids", ids({selected})}, {"fields", detailFields}}, m_options.requestTimeoutMs,
        [this, selected](const RpcReply &reply) {
            if (!reply.ok())
                return pollFailed(reply);
            if (selected == m_selected) {
                const QJsonArray found = reply.result.value("torrents").toArray();
                if (found.isEmpty())
                    m_details = {};
                else
                    readDetails(found.first().toObject());
                emit detailsChanged(m_details);
            }
            pollLock();
        });
}

void RpcBackend::refreshDetails() {
    const QString selected = m_selected;
    rpc("torrent_get", {{"ids", ids({selected})}, {"fields", detailFields}}, m_options.requestTimeoutMs,
        [this, selected](const RpcReply &reply) {
            const QJsonArray found = reply.result.value("torrents").toArray();
            if (!reply.ok() || selected != m_selected || found.isEmpty())
                return; // the poll will say
            readDetails(found.first().toObject());
            emit detailsChanged(m_details);
        });
}

// Whether the daemon's traffic is tied to the VPN: read from the sockets it
// really has, since the RPC doesn't report the bind addresses.
void RpcBackend::pollLock() {
    if (m_polls++ % 10 == 0 && driveUsable()) {
        rpc("free_space", {{"path", m_options.downloadDir}}, m_options.requestTimeoutMs, [this](const RpcReply &reply) {
            if (reply.ok())
                m_freeBytes = std::max<qint64>(0, reply.result.value("size_bytes").toInteger());
            publishEngine();
        });
    }
    const RpcOptions options = m_options;
    const int port = m_peerPort;
    const qint64 likely = m_pid;
    const bool recent = m_tie == Probe::Tie::Tied && !m_leaky && m_probed.isValid()
        && !m_probed.hasExpired(options.reprobeMs);
    const qint64 fresh = recent ? m_tiePid : 0;
    // Asking systemd runs a program, so not at every poll.
    const bool askUnit = !m_unitAsked.isValid() || m_unitAsked.hasExpired(options.reprobeMs) || m_unitPid != m_pid;
    OffThread::run(this, [options, port, likely, fresh, askUnit] { return see(options, port, likely, fresh, askUnit); },
                   [this](const Sight &sight) {
                       judgeTie(sight);
                       pollDone();
                   });
}

namespace {

// Anyone may ask systemd this.
RootSide::UnitState askUnits(const RpcOptions &options) {
    if (options.unitState)
        return options.unitState();
    if (options.unit.isEmpty())
        return {};
    QProcess systemctl;
    systemctl.setStandardInputFile(QProcess::nullDevice());
    systemctl.start("systemctl", {"show", "--no-pager", "-p", "Id", "-p", "ActiveState", "-p", "MainPID",
                                  "-p", "InvocationID", "-p", "RestrictNetworkInterfaces", options.unit,
                                  options.watchUnit});
    if (!systemctl.waitForFinished(3000) || systemctl.exitCode() != 0) {
        systemctl.kill();
        systemctl.waitForFinished(1000);
        return {};
    }
    return RootSide::parseUnits(systemctl.readAllStandardOutput(), options.unit, options.watchUnit);
}

} // namespace

RpcBackend::Sight RpcBackend::see(const RpcOptions &given, int peerPort, qint64 likely, qint64 fresh, bool askUnit) {
    Sight sight;
    // The lock first: the rest is judged by what it holds now.
    sight.lock = given.readRecord();
    RpcOptions options = given;
    options.useLock(sight.lock);
    sight.pid = options.findDaemon ? options.findDaemon(options.engineDir)
                                   : Probe::findDaemon(options.engineDir, likely);
    sight.probed = sight.pid > 0 && sight.pid != fresh;
    if (sight.probed)
        sight.sockets = options.probeSockets
            ? options.probeSockets(sight.pid, peerPort)
            : Probe::sockets(sight.pid, peerPort, options.bindV4, options.bindV6);
    sight.settingsTied = engineSettingsTied(options);
    sight.recreated = sight.pid > 0 && vpnRecreated(options);
    if (sight.lock.valid) {
        QByteArray report;
        if (SafeFile::read(QFileInfo(engineSocket(options)).path() + "/" + TunnelProbe::kReportName, 4096, &report))
            sight.probe = TunnelProbe::read(report, sight.lock.ifindex, TunnelProbe::now());
        if (askUnit)
            sight.unit = askUnits(options);
    }
    sight.queue = Prepare::Store(options.configDir).read();
    sight.progress = Prepare::readProgress(options.progressFile);
    sight.names = Names::Store(options.configDir).read();
    return sight;
}

// What the daemon answered about itself counts only for the process it was
// asked of: a restarted one is unknown until it has answered. A daemon that is
// merely silent keeps its verdict, since its sockets are still there to see.
void RpcBackend::judgeTie(const Sight &sight) {
    const bool answered = sight.pid > 0 && sight.pid == m_sessionPid;
    m_queue = sight.queue;
    m_progress = sight.progress;
    m_names = sight.names;
    m_recreated = sight.recreated;
    m_lock = sight.lock;
    m_options.useLock(m_lock);
    m_vpn.setOptions(m_options);
    m_probe = sight.probe;
    if (sight.unit) {
        m_unit = *sight.unit;
        m_unitAsked.start();
        m_unitPid = sight.pid;
    }
    if (sight.probed) {
        m_served = sight.sockets.served;
        m_socketsRead = sight.sockets.read;
    }
    // Not read this time: the verdict for the same process stands.
    if (!sight.probed && sight.pid > 0 && sight.pid == m_tiePid && answered && !m_leaky) {
        m_pid = sight.pid;
        return;
    }
    if (sight.probed)
        m_probed.start();
    Probe::Tie tie = Probe::Tie::Unknown;
    if (sight.pid > 0) {
        if (sight.sockets.tie == Probe::Tie::Exposed || (answered && m_announcing))
            tie = Probe::Tie::Exposed;
        else if (!sight.sockets.read && m_tie == Probe::Tie::Exposed && sight.pid == m_tiePid)
            tie = Probe::Tie::Exposed; // not being able to look clears nothing
        else if (answered && !m_leaky && sight.sockets.tie == Probe::Tie::Tied)
            tie = Probe::Tie::Tied;
    }
    // With the VPN off the engine has no socket on it to judge by; its settings
    // and the absence of any other socket have to do.
    m_mayStart = tie == Probe::Tie::Tied
        || (tie == Probe::Tie::Unknown && answered && !m_leaky && sight.sockets.read && sight.settingsTied);
    // A daemon too busy to answer, seen on the tunnel before, still is as
    // long as its sockets say so.
    if (tie == Probe::Tie::Tied)
        m_provenPid = sight.pid;
    else if (tie == Probe::Tie::Exposed || (sight.probed && sight.sockets.tie != Probe::Tie::Tied))
        m_provenPid = 0;
    m_tie = tie;
    m_tiePid = m_pid = sight.pid;
}

void RpcBackend::ifTied(std::function<void()> then, std::function<void()> otherwise) {
    const RpcOptions options = m_options;
    const int port = m_peerPort;
    const qint64 likely = m_pid;
    OffThread::run(this, [options, port, likely] { return see(options, port, likely); },
                   [this, then = std::move(then), otherwise = std::move(otherwise)](const Sight &sight) {
                       judgeTie(sight);
                       publishVpn();
                       m_mayStart ? then() : otherwise();
                   });
}

void RpcBackend::pollDone() {
    m_polling = false;
    m_silentTimer.stop();
    m_lookTimer.stop();
    m_silent = false;
    m_silentSince.invalidate();
    m_failures = 0;
    m_prepareProgress = -1;
    m_preparingHashes.clear();
    m_startAskedAt = 0;
    m_unitFailed = false;
    m_state = Engine::Ready;
    m_stateText = tr("Ready");
    publish();
    becomeReady();
    schedule();
    prefetchVideo();
    retryRemovals();
    sendPending();
    // It looks after the drives for as long as the engine runs.
    if (!m_options.commandLine && m_pid > 0 && (!m_keeperStarted.isValid() || m_keeperStarted.hasExpired(30000)))
        startKeeper();
}

void RpcBackend::sendPending() {
    // The command line only lists what waits: the window sends it. Nothing
    // goes to an engine that would take it outside the VPN.
    if (m_options.commandLine || !m_mayStart || !driveUsable())
        return;
    const auto ready = [](const Pending &t) { return t.held && !t.sending && t.error.isEmpty(); };
    if (std::none_of(m_pending.cbegin(), m_pending.cend(), ready))
        return;
    // Only one process sends, and reads the list again once it may.
    if (!m_sendClaim)
        m_sendClaim = PendingList::claim(m_options.configDir);
    if (!m_sendClaim)
        return;
    loadPending();
    QList<Pending> waiting;
    for (Pending &torrent : m_pending) {
        if (!ready(torrent))
            continue;
        torrent.sending = true;
        waiting << torrent;
    }
    for (const Pending &torrent : std::as_const(waiting))
        add(torrent);
    if (waiting.isEmpty())
        sent();
}

void RpcBackend::sent() {
    for (const Pending &torrent : std::as_const(m_pending))
        if (torrent.sending)
            return;
    m_sendClaim.reset();
    if (m_delivered)
        std::exchange(m_delivered, {})();
}

PendingList::Entry RpcBackend::entry(const Pending &torrent) {
    return {torrent.hash, torrent.name, torrent.params, torrent.error};
}

void RpcBackend::arriving(const Pending &torrent) {
    if (torrent.hash.isEmpty() || listed(torrent.hash))
        return;
    TorrentData row;
    row.hash = torrent.hash;
    row.name = torrent.name;
    row.state = TorrentState::Queued;
    row.folder = m_options.downloadDir;
    row.pending = true;
    m_arriving.insert(torrent.hash, {row, 0});
}

void RpcBackend::pollFailed(const RpcReply &reply) {
    m_polling = false;
    m_silentTimer.stop();
    ++m_failures;
    m_silent = true;
    m_lastFailure = reply.kind;
    if (!m_silentSince.isValid())
        m_silentSince.start();
    // Nothing listens: whatever was judged is gone. A timeout says nothing.
    if (reply.kind == RpcReply::Unreachable) {
        if (m_tie == Probe::Tie::Tied)
            m_tie = Probe::Tie::Unknown;
        m_mayStart = false;
    }
    look();
    m_lookTimer.start();
    schedule();
    if (!m_options.commandLine && !m_options.unit.isEmpty() && reply.kind == RpcReply::Unreachable) {
        auto *query = new QProcess(this);
        connect(query, &QProcess::finished, this, [this, query](int code) {
            const bool failed = code == 0;
            query->deleteLater();
            if (failed != m_unitFailed) {
                m_unitFailed = failed;
                look();
            }
        });
        connect(query, &QProcess::errorOccurred, query, &QObject::deleteLater);
        query->start("systemctl", {"is-failed", "--quiet", m_options.unit});
    }
}

// ---- Looking at the daemon from outside --------------------------------

void RpcBackend::look() {
    if (m_looking)
        return;
    m_looking = true;
    const RpcOptions options = m_options;
    const qint64 likely = m_pid;
    const int port = m_peerPort;
    const qint64 fresh = m_silent ? 0 : m_pid;
    OffThread::run(this, [options, likely, port, fresh] {
        const Sight sight = see(options, port, likely, fresh);
        return std::make_pair(sight, Probe::sample(sight.pid));
    }, [this](const std::pair<Sight, Probe::ProcessSample> &seen) {
        m_looking = false;
        judged(seen.first, seen.second);
    });
}

void RpcBackend::judged(const Sight &sight, const Probe::ProcessSample &sample) {
    const qint64 pid = sight.pid;
    m_pid = pid;
    const bool wrote = sample.writeBytes >= 0 && pid == m_writePid && m_writeBytes >= 0
        && sample.writeBytes > m_writeBytes;
    const bool writing = wrote || m_filesGrew;
    m_filesGrew = false;
    m_writeBytes = sample.writeBytes;
    m_writePid = pid;
    if (sample.alive)
        lookAtFiles(pid);
    else
        m_fileSizes.clear();
    // While the poll is still in time, this look is only the baseline.
    if (!m_silent) {
        if (writing)
            m_writingSince.start();
        return;
    }
    if (writing)
        m_writingSince.start();
    judgeTie(sight);

    Signs signs;
    signs.alive = sample.alive;
    signs.unreachable = m_lastFailure == RpcReply::Unreachable;
    signs.badAnswer = m_lastFailure == RpcReply::Malformed || m_lastFailure == RpcReply::Refused;
    signs.writing = writing;
    signs.diskWait = sample.diskWait;
    signs.wasPreparing = m_state == Engine::Preparing;
    signs.unitFailed = m_unitFailed;
    signs.starting = m_startAskedAt && QDateTime::currentMSecsSinceEpoch() - m_startAskedAt < 30000;
    signs.silentMs = m_silentSince.isValid() ? m_silentSince.elapsed() : 0;
    signs.idleMs = m_writingSince.isValid() ? m_writingSince.elapsed() : signs.silentMs;
    signs.ageMs = sample.ageMs;
    m_state = judge(signs, m_options.graceMs);

    switch (m_state) {
    case Engine::Stopped:
        m_stateText = tr("The engine is stopped");
        break;
    case Engine::Starting:
        m_stateText = sample.alive && !(signs.unreachable && sample.ageMs < 30000)
            ? tr("Waiting for the engine…") : tr("Starting the engine…");
        break;
    case Engine::Preparing:
        m_stateText = m_prepareProgress < 0
            ? tr("Preparing the drive…")
            : tr("Preparing the drive… %1%").arg(int(m_prepareProgress * 100));
        break;
    case Engine::Error:
        m_stateText = !sample.alive ? tr("The engine stopped unexpectedly")
            : signs.badAnswer ? tr("The engine gave an answer Echo can't read")
                              : tr("The engine isn't answering");
        break;
    case Engine::Ready:
        break;
    }
    if (m_state != Engine::Preparing) {
        m_prepareProgress = -1;
        m_preparingHashes.clear();
    }
    if (!sample.alive) {
        m_tie = Probe::Tie::Unknown;
        m_mayStart = false;
        clearList();
        // With no process there is nothing to watch; polling will find one.
        m_lookTimer.stop();
    }
    publish();
    // A first silent look can't yet tell a blank-fill from a slow answer.
    if (!(m_state == Engine::Starting && sample.alive && signs.silentMs < 500))
        becomeReady();
}

// The files the daemon is writing, for whether they grow and how far along a
// blank-fill is. This touches the drive, so it may itself hang.
void RpcBackend::lookAtFiles(qint64 pid) {
    if (m_lookingAtFiles)
        return;
    m_lookingAtFiles = true;
    QStringList folders{m_options.downloadDir};
    for (const Known &torrent : std::as_const(m_known))
        if (!folders.contains(torrent.folder))
            folders << torrent.folder;
    OffThread::run(this, [pid, folders] {
        QList<Probe::OpenFile> files;
        for (const QString &folder : folders)
            if (!folder.isEmpty())
                files << Probe::writingFiles(pid, folder);
        return files;
    }, [this](const QList<Probe::OpenFile> &files) {
        m_lookingAtFiles = false;
        QHash<QString, qint64> sizes;
        double progress = -1;
        QStringList preparing;
        for (const Probe::OpenFile &file : files) {
            const qint64 now = std::max(file.size, file.allocated);
            const auto before = m_fileSizes.constFind(file.path);
            const bool grew = before != m_fileSizes.constEnd() && now > before.value();
            m_filesGrew = m_filesGrew || grew;
            sizes.insert(file.path, now);
            for (auto it = m_known.constBegin(); it != m_known.constEnd(); ++it) {
                const Known &torrent = it.value();
                for (qsizetype i = 0; i < torrent.files.size(); ++i) {
                    const QString path = torrent.folder + "/" + torrent.files[i];
                    if (file.path != path && file.path != path + ".part")
                        continue;
                    preparing << it.key();
                    // Honest only while a lone file is visibly still growing.
                    if (torrent.files.size() == 1 && torrent.lengths.value(i) > 0
                        && file.size < torrent.lengths[i] && (grew || m_prepareProgress >= 0))
                        progress = double(file.size) / torrent.lengths[i];
                }
            }
        }
        m_fileSizes = sizes;
        if (m_silent) {
            m_prepareProgress = progress;
            m_preparingHashes = preparing;
        }
    });
}

// ---- The drive ----------------------------------------------------------

void RpcBackend::checkDrive(std::function<void()> then) {
    m_driveWaiting << std::move(then);
    if (m_checkingDrive) {
        if (!m_driveTimer.isActive())
            releaseDriveWaiters();
        return;
    }
    m_checkingDrive = true;
    // The mount table never blocks, unlike anything on the drive itself.
    const Drive::Mount drive = Drive::at(m_options.downloadMount, m_options.mountTable);
    const bool mounted = drive.usable;
    const QString uuid = drive.uuid;
    m_driveTimer.start();
    const RpcOptions options = m_options;
    const bool listMovies = !options.commandLine;
    const QStringList previous = m_drive.movies;
    OffThread::run(this, [options, listMovies, previous, mounted, uuid] {
        DriveState state;
        state.mounted = mounted;
        state.uuid = uuid;
        // The folder is not looked for without its mount, and never created.
        state.folder = mounted && QFileInfo(options.downloadDir).isDir();
        state.fill = state.folder && options.needsFill(options.downloadDir);
        state.fixed = mounted && !options.downloadMount.isEmpty()
            && Probe::fixedDisk(options.downloadMount, options.mountTable, options.sysDevices);
        if (listMovies && (options.moviesMount.isEmpty() || Probe::mountPoints().contains(options.moviesMount)))
            state.movies = QDir(options.moviesDir).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
        else
            state.movies = previous;
        return state;
    }, [this](const DriveState &state) {
        m_checkingDrive = false;
        m_driveTimer.stop();
        driveAnswered(state);
    });
}

void RpcBackend::driveAnswered(const DriveState &state) {
    const bool lost = m_driveKnown && driveUsable() && !(state.mounted && state.folder);
    const bool moviesChanged = state.movies != m_drive.movies;
    if (lost)
        m_lostUuid = m_drive.uuid;
    else if (!m_driveKnown && !state.mounted)
        m_lostUuid = m_store.read().known.value(m_options.downloadMount);
    m_drive = state;
    m_driveKnown = true;
    if (!driveUsable()) {
        m_freeBytes = 0;
        m_driveAway = !m_options.downloadMount.isEmpty() && !m_options.configBroken;
    } else if (m_driveAway && (m_lostUuid.isEmpty() || m_lostUuid == m_drive.uuid)) {
        m_driveAway = false;
        emit driveReturned(driveName());
    }
    if (lost)
        driveLost();
    if (moviesChanged)
        for (const TorrentData &torrent : std::as_const(m_torrents))
            if (torrent.finished)
                emit movieSuggestionChanged(torrent.hash);
    releaseDriveWaiters();
}

void RpcBackend::releaseDriveWaiters() {
    const auto waiting = std::exchange(m_driveWaiting, {});
    for (const auto &then : waiting)
        then();
}

// The helper does the work (keeper.h), so it goes on with no window.
void RpcBackend::eject() {
    if (const QString busy = ejectingProblem(); !busy.isEmpty())
        return emit actionFinished("eject", false, busy);
    const qint64 id = Held::askEject(m_options);
    if (!id)
        return emit actionFinished("eject", false, tr("There's no drive to eject"));
    publishEngine();
    startKeeper([this, id] {
        QElapsedTimer since;
        since.start();
        watchEject(id, since);
    });
}

void RpcBackend::watchEject(qint64 id, const QElapsedTimer &since) {
    const Prepare::Eject eject = m_store.read().eject;
    const QString &phase = eject.phase;
    const bool waiting = eject.id == id && (phase == "asked" || phase == "working");
    if (waiting && since.elapsed() < (phase == "asked" ? 30000 : 180000)) {
        QTimer::singleShot(300, this, [this, id, since] { watchEject(id, since); });
        return;
    }
    checkDrive([this, eject, id] {
        publishEngine();
        const QString &drive = eject.drive;
        // What is mounted now decides, not what the helper found a moment ago.
        const QString mount = Held::driveToEject(m_options);
        const bool back = !mount.isEmpty() && QFileInfo(mount).fileName() == drive;
        if (eject.id == id && eject.phase == "done" && !back)
            return emit actionFinished("eject", true, tr("Safe to unplug %1").arg(drive));
        QString why;
        if (eject.id == id && (eject.phase == "done" || eject.phase == "others") && back)
            why = tr("%1 is mounted again, so don't unplug it").arg(drive);
        else if (eject.id == id && eject.phase == "others")
            why = tr("%1 is ejected, but don't unplug it yet: %2 on the same disk is still mounted")
                      .arg(drive, eject.detail);
        else if (eject.id == id && eject.phase == "none")
            why = tr("There's no drive to eject");
        else if (eject.id == id && eject.phase == "busy")
            why = tr("%1 is still using %2, so it wasn't ejected").arg(eject.detail, drive);
        else if (eject.id == id && eject.phase == "stuck")
            why = tr("Echo couldn't let go of %1, so it wasn't ejected").arg(drive);
        else if (eject.id == id && eject.phase == "failed")
            why = tr("%1 wasn't ejected: %2").arg(drive, eject.detail);
        else
            why = tr("Echo's helper didn't answer, so %1 wasn't ejected").arg(drive);
        emit actionFinished("eject", false, why);
    });
}

QString RpcBackend::ejectingProblem() const {
    const Prepare::State state = m_store.read();
    return state.ejecting() ? tr("Echo is ejecting %1").arg(state.eject.drive) : QString();
}

void RpcBackend::driveLost() {
    stopOnMissingDrive();
    publishEngine();
}

void RpcBackend::stopOnMissingDrive() {
    QStringList affected, comeBack;
    for (auto it = m_known.constBegin(); it != m_known.constEnd(); ++it) {
        const Known &torrent = it.value();
        if (torrent.status == 0 || !onMissingDrive(torrent.folder))
            continue;
        affected << it.key();
        // Finished films stay as they are when the drive is back.
        if (!(torrent.finished && (torrent.video || torrent.filed)))
            comeBack << it.key();
    }
    if (affected.isEmpty())
        return;
    // Written down before they are stopped, for the helper to resume.
    if (!m_drive.mounted && !m_options.downloadMount.isEmpty() && !comeBack.isEmpty() && !m_options.commandLine)
        m_store.update([&](Prepare::State &state) {
            Prepare::Lost &lost = state.drives[m_options.downloadMount];
            if (lost.uuid.isEmpty())
                lost.uuid = m_lostUuid.isEmpty() ? state.known.value(m_options.downloadMount) : m_lostUuid;
            for (const QString &hash : std::as_const(comeBack))
                if (!lost.resume.contains(hash))
                    lost.resume << hash;
        });
    rpc("torrent_stop", {{"ids", ids(affected)}}, m_options.actionTimeoutMs, [](const RpcReply &) {});
}

QString RpcBackend::driveName() const {
    const QString &mount = m_options.downloadMount;
    return QFileInfo(mount.isEmpty() ? m_options.downloadDir : mount).fileName();
}

QString RpcBackend::driveProblem() const {
    if (m_options.configBroken) {
        if (!m_options.configBackupName.isEmpty())
            return tr("Echo could not read its settings file, so the broken copy was saved as %1 and defaults are in use")
                .arg(m_options.configBackupName);
        return tr("Echo could not read its settings file, so defaults are in use");
    }
    if (!m_drive.mounted)
        return tr("The drive %1 isn't connected").arg(driveName());
    return tr("The download folder is missing: %1").arg(m_options.downloadDir);
}

bool RpcBackend::onMissingDrive(const QString &folder) const {
    if (!m_driveKnown || (m_drive.mounted && m_drive.folder))
        return false;
    const QString &base = m_options.downloadMount.isEmpty() ? m_options.downloadDir : m_options.downloadMount;
    return folder == base || folder.startsWith(base + "/");
}

// ---- Reading and publishing ---------------------------------------------

void RpcBackend::readTorrents(const QJsonArray &torrents) {
    QList<TorrentData> list;
    QHash<QString, Known> known;
    for (const QJsonValue &value : torrents) {
        const QJsonObject t = value.toObject();
        TorrentData data;
        data.hash = t.value("hash_string").toString().toLower();
        if (!isHash(data.hash) || known.contains(data.hash))
            continue;
        const QString name = t.value("name").toString();
        Known entry = m_known.value(data.hash);
        // A rename changes the paths of the files too.
        if (entry.name != name) {
            entry.files.clear();
            entry.lengths.clear();
        }
        entry.name = name;
        entry.folder = t.value("download_dir").toString();
        entry.status = t.value("status").toInt();

        data.name = plain(name);
        data.sizeBytes = std::max<qint64>(0, t.value("size_when_done").toInteger());
        const qint64 left = qBound<qint64>(0, t.value("left_until_done").toInteger(), data.sizeBytes);
        data.doneBytes = data.sizeBytes - left;
        data.progress = qBound(0.0, t.value("percent_done").toDouble(), 1.0);
        data.finished = left == 0 && data.sizeBytes > 0 && t.value("metadata_percent_complete").toDouble() >= 1;
        data.downRate = t.value("rate_download").toInteger();
        data.upRate = t.value("rate_upload").toInteger();
        data.eta = std::max<qint64>(-1, t.value("eta").toInteger(-1));
        data.peers = t.value("peers_connected").toInt();
        data.folder = entry.folder;
        // A single film shows the folder made for it, so the change can be seen.
        const Names::Record named = m_names.torrents.value(data.hash);
        if (named.single && !renamedTo(data.hash, name, entry.folder).isEmpty())
            data.name = plain(named.to);
        data.magnet = entry.magnet;
        // In the library, not merely downloading into it.
        data.filed = (entry.folder == m_options.moviesDir || entry.folder.startsWith(m_options.moviesDir + "/"))
            && entry.folder != m_options.downloadDir && !entry.folder.startsWith(m_options.downloadDir + "/");
        entry.finished = data.finished;
        entry.whole = t.value("metadata_percent_complete").toDouble() >= 1;
        data.video = !videoFile(entry).isEmpty();
        entry.video = data.video;
        entry.filed = data.filed;

        switch (entry.status) {
        case 0: data.state = TorrentState::Paused; break;
        case 1:
        case 2: data.state = TorrentState::Checking; break;
        case 3:
        case 5: data.state = TorrentState::Queued; break;
        case 4: data.state = TorrentState::Downloading; break;
        default: data.state = TorrentState::Seeding; break;
        }
        if (entry.status == 2)
            data.progress = qBound(0.0, t.value("recheck_progress").toDouble(), 1.0);
        const int error = t.value("error").toInt();
        if (error != 0) {
            const QString rawError = t.value("error_string").toString();
            data.errorText = isDiskFullError(rawError) ? diskFullRowText() : plain(rawError);
        }
        // 1 and 2 are a tracker's complaints; the torrent itself carries on.
        if (error == 3)
            data.state = TorrentState::Error;
        list << data;
        known.insert(data.hash, entry);
    }
    m_torrents = list;
    m_known = known;
    for (auto it = m_announce.begin(); it != m_announce.end();) {
        if (!known.contains(it.key())) {
            ++it;
            continue;
        }
        const QString name = it.value();
        it = m_announce.erase(it);
        finish("add", true, tr("Added %1").arg(name));
    }
    // Gone once listed; a list asked for before the add may not have it yet.
    for (auto it = m_arriving.begin(); it != m_arriving.end();)
        it = known.contains(it.key()) || ++it->polls > 2 ? m_arriving.erase(it) : std::next(it);
}

void RpcBackend::readDetails(const QJsonObject &t) {
    DetailsData d;
    d.hash = t.value("hash_string").toString().toLower();
    const QString name = t.value("name").toString();
    d.info = {{"hash", d.hash},
              {"name", plain(name)},
              {"folder", t.value("download_dir").toString()},
              {"sizeBytes", t.value("total_size").toInteger()},
              {"uploadedBytes", t.value("uploaded_ever").toInteger()},
              {"ratio", std::max(0.0, t.value("upload_ratio").toDouble())},
              {"addedAt", QDateTime::fromSecsSinceEpoch(t.value("added_date").toInteger())},
              {"comment", plain(t.value("comment").toString())},
              {"creator", plain(t.value("creator").toString())},
              {"pieceCount", t.value("piece_count").toInteger()},
              {"pieceSize", t.value("piece_size").toInteger()},
              {"isPrivate", t.value("is_private").toBool()},
              {"magnet", magnetOf(t.value("magnet_link"))}};
    const QJsonArray files = t.value("files").toArray();
    const QJsonArray stats = t.value("file_stats").toArray();
    // Headed by the name the list shows.
    const QString folder = t.value("download_dir").toString();
    const Names::Record named = m_names.torrents.value(d.hash);
    if (named.single && !renamedTo(d.hash, name, folder).isEmpty())
        d.info.insert("name", plain(named.to));
    if (files.size() == 1)
        if (const QString filed = filedName(name, folder, {files.first().toObject().value("name").toString()});
            !filed.isEmpty())
            d.info.insert("name", filed);
    for (qsizetype i = 0; i < files.size(); ++i) {
        const QJsonObject file = files[i].toObject();
        const QJsonObject stat = stats.at(i).toObject();
        FileData data;
        data.index = int(i);
        QString path = file.value("name").toString();
        if (path.startsWith(name + "/"))
            path = path.mid(name.size() + 1);
        data.name = plain(path);
        data.size = file.value("length").toInteger();
        const qint64 done = stat.value("bytes_completed").toInteger();
        data.progress = data.size > 0 ? qBound(0.0, double(done) / data.size, 1.0) : 1.0;
        data.wanted = stat.value("wanted").toBool(true);
        data.priority = qBound(-1, stat.value("priority").toInt(), 1);
        d.files << data;
    }
    QSet<QString> seen;
    for (const QJsonValue &value : t.value("peers").toArray()) {
        const QJsonObject peer = value.toObject();
        PeerData data;
        const QString address = plain(peer.value("address").toString()).left(64);
        data.address = (address.contains(':') ? "[" + address + "]" : address) + ":"
            + QString::number(peer.value("port").toInt());
        if (seen.contains(data.address))
            continue;
        seen.insert(data.address);
        data.client = plain(peer.value("client_name").toString()).left(80);
        data.progress = qBound(0.0, peer.value("progress").toDouble(), 1.0);
        data.downRate = peer.value("rate_to_client").toInteger();
        data.upRate = peer.value("rate_to_peer").toInteger();
        d.peers << data;
    }
    static const char *modes[] = {"global", "custom", "unlimited"};
    d.options = {{"downloadLimited", t.value("download_limited").toBool()},
                 {"downloadLimit", t.value("download_limit").toInteger()},
                 {"uploadLimited", t.value("upload_limited").toBool()},
                 {"uploadLimit", t.value("upload_limit").toInteger()},
                 {"seedRatioMode", QString(modes[qBound(0, t.value("seed_ratio_mode").toInt(), 2)])},
                 {"seedRatioLimit", t.value("seed_ratio_limit").toDouble()},
                 {"sequential", t.value("sequential_download").toBool()},
                 {"honorsSessionLimits", t.value("honors_session_limits").toBool()}};
    m_details = d;
}

QString RpcBackend::filedName(const QString &name, const QString &folder, const QStringList &files) const {
    if (files != QStringList{name} || !MovieNames::isVideo(name)
        || QDir::cleanPath(QFileInfo(folder).path()) != QDir::cleanPath(m_options.moviesDir))
        return {};
    return plain(QFileInfo(folder).fileName());
}

void RpcBackend::publishEngine() {
    EngineStatus status;
    status.state = m_state;
    status.stateText = m_stateText;
    status.driveMounted = m_drive.mounted;
    status.driveName = driveName();
    status.driveRemovable = m_drive.mounted && !m_options.downloadMount.isEmpty() && !m_drive.fixed;
    status.ejecting = m_store.read().ejecting();
    status.freeBytes = m_freeBytes;
    status.altSpeed = m_altSpeed;
    status.prepareProgress = m_state == Engine::Preparing ? m_prepareProgress : -1;
    status.vpnBlocked = m_pid > 0 && m_tie != Probe::Tie::Exposed && (!m_vpn.connected() || cutOff());
    if (m_state == Engine::Ready) {
        for (const TorrentData &torrent : std::as_const(m_torrents)) {
            status.downRate += torrent.downRate;
            status.upRate += torrent.upRate;
        }
        if (m_driveKnown && !driveUsable())
            status.stateText = driveProblem();
    }
    emit engineChanged(status);
}

void RpcBackend::publishTorrents() {
    QList<TorrentData> list = m_torrents;
    for (TorrentData &torrent : list) {
        if (m_state != Engine::Ready) {
            // Old numbers from before the silence would be made up now.
            torrent.downRate = torrent.upRate = 0;
            torrent.eta = -1;
            torrent.peers = 0;
        }
        if (m_state == Engine::Preparing) {
            const bool filling = m_preparingHashes.isEmpty()
                ? torrent.state == TorrentState::Downloading && torrent.doneBytes == 0
                : m_preparingHashes.contains(torrent.hash);
            if (filling)
                torrent.state = TorrentState::Preparing;
        }
        const Known known = m_known.value(torrent.hash);
        // A single film filed into the library goes by the folder made for it.
        if (const QString filed = torrent.filed ? filedName(known.name, known.folder, known.files) : QString();
            !filed.isEmpty())
            torrent.name = filed;
        if (torrent.folder == m_options.stagingDir())
            torrent.folder = m_options.downloadDir;
        if (const Prepare::Job *job = m_queue.find(torrent.hash)) {
            if (!job->error.isEmpty()) {
                torrent.state = TorrentState::Error;
                torrent.errorText = prepareError(job->error);
            } else if (known.whole && torrent.state != TorrentState::Checking) {
                // A magnet still learning what it holds shows as it is.
                torrent.state = TorrentState::Preparing;
                torrent.downRate = torrent.upRate = 0;
                torrent.eta = -1;
                const Prepare::Progress progress = m_progress.value(torrent.hash);
                torrent.preparedBytes = progress.done;
                torrent.prepareTotal = progress.total;
                torrent.prepareRate = progress.rate;
                torrent.prepareEta = progress.eta;
                torrent.prepareAhead = progress.ahead;
                if (torrent.prepareAhead < 0) {
                    torrent.prepareAhead = 0;
                    for (const Prepare::Job &other : std::as_const(m_queue.jobs)) {
                        if (other.hash == torrent.hash)
                            break;
                        torrent.prepareAhead += other.error.isEmpty();
                    }
                }
            }
        }
        if (onMissingDrive(torrent.folder)) {
            torrent.state = TorrentState::Error;
            torrent.errorText = driveProblem();
            torrent.downRate = torrent.upRate = 0;
            torrent.eta = -1;
        }
    }
    for (const Pending &pending : std::as_const(m_pending)) {
        if (!pending.held || listed(pending.key))
            continue;
        TorrentData torrent;
        torrent.hash = pending.key;
        torrent.name = pending.name;
        torrent.state = TorrentState::Queued;
        torrent.folder = m_options.downloadDir;
        torrent.pending = true;
        if (!pending.error.isEmpty()) {
            torrent.state = TorrentState::Error;
            torrent.errorText = plain(pending.error);
        }
        list << torrent;
    }
    for (const Arriving &coming : std::as_const(m_arriving))
        if (!listed(coming.row.hash) && pendingIndex(coming.row.hash) < 0)
            list << coming.row;
    emit torrentsChanged(list);
    publishRenames();
}

bool RpcBackend::cutOff() const {
    const bool deaf = m_tie == Probe::Tie::Unknown && m_socketsRead && !m_served && m_sessionPid == m_pid;
    return m_pid > 0 && m_tie != Probe::Tie::Exposed && (m_recreated || deaf);
}

bool RpcBackend::fills(const QString &folder) const {
    if (folder == m_options.stagingDir())
        return true;
    if (folder == m_options.downloadDir || folder.startsWith(m_options.downloadDir + "/"))
        return m_drive.fill;
    if (m_options.lacksSparse)
        return m_options.lacksSparse(folder);
    return Drive::typeLacksSparse(Drive::at(Drive::mountOf(folder)).type);
}

bool RpcBackend::queued(const QString &hash) const {
    const Prepare::Job *job = m_queue.find(hash);
    return job && job->error.isEmpty();
}

// Whether starting it has to go through the helper: it was stopped by an error
// there, or it still has files to write on a drive without sparse files.
bool RpcBackend::mustQueue(const QString &hash) const {
    const Known torrent = m_known.value(hash);
    return m_queue.find(hash) || (!torrent.finished && fills(torrent.folder));
}

void RpcBackend::readQueue() {
    m_queue = m_store.read();
    m_progress = Prepare::readProgress(m_options.progressFile);
    if (!m_options.configDir.isEmpty())
        m_names = Names::Store(m_options.configDir).read();
}

QString RpcBackend::prepareError(const QString &code) {
    if (code == "space")
        return tr("There isn't enough room on the drive for it");
    if (code == "unsafe")
        return tr("A file of it changed or is a link, so it wasn't written to");
    return tr("The drive couldn't be written to");
}

bool RpcBackend::isDiskFullError(const QString &errorString) {
    return errorString.contains("No space left on device", Qt::CaseInsensitive)
        || errorString.contains("ENOSPC", Qt::CaseInsensitive)
        || errorString.contains("errno 28", Qt::CaseInsensitive);
}

QString RpcBackend::diskFullRowText() {
    return tr("Drive is full — free space, then resume");
}

QString RpcBackend::diskFullBannerText(const QString &driveName) {
    if (!driveName.trimmed().isEmpty())
        return tr("%1 is full, so downloading paused. Free space or pick another folder").arg(driveName.trimmed());
    return tr("Your download drive is full, so downloading paused. Free space or pick another folder");
}

void RpcBackend::startKeeper(std::function<void()> then) {
    m_keeperStarted.start();
    const QStringList command = m_options.keeperCommand;
    const QStringList fallback = m_options.keeperFallback;
    if (command.isEmpty()) {
        if (then)
            then();
        return;
    }
    OffThread::run(this, [command, fallback] {
        // With no fallback the command is the helper itself, which stays.
        if (fallback.isEmpty())
            return QProcess::startDetached(command.first(), command.mid(1));
        if (QProcess::execute(command.first(), command.mid(1)) == 0)
            return true;
        return QProcess::execute(fallback.first(), fallback.mid(1)) == 0;
    }, [then = std::move(then)](bool) {
        if (then)
            then();
    });
}

void RpcBackend::publishVpn() {
    VpnStatus status;
    status.connected = m_vpn.connected();
    status.connecting = m_vpn.connecting();
    status.location = m_vpn.location();
    status.locked = m_tie == Probe::Tie::Tied;
    status.exposed = m_tie == Probe::Tie::Exposed;
    status.lockState = lockState();
    const bool running = m_pid > 0;
    if (status.exposed)
        status.statusText = tr("This engine isn't tied to the VPN, so torrent traffic can go outside it");
    else if (status.connecting)
        status.statusText = tr("Connecting…");
    else if (status.connected && cutOff())
        status.statusText = tr("The VPN is back, but the engine has to be restarted to use it");
    else if (status.lockState == Lock::State::NoTraffic)
        status.statusText = tr("The VPN is connected, but nothing comes back through it");
    else if (status.connected && running && !status.locked)
        status.statusText = tr("The VPN is on, but Echo can't tell yet whether torrents are tied to it");
    // Only "on" may say protected.
    else if (status.lockState == Lock::State::On && !status.location.isEmpty())
        status.statusText = tr("Protected through %1").arg(status.location);
    else if (status.connected && !status.location.isEmpty())
        status.statusText = tr("VPN connected: %1").arg(status.location);
    else if (status.connected)
        status.statusText = tr("VPN connected");
    else if (status.locked || (running && m_mayStart))
        status.statusText = tr("VPN is off, so torrents are held back");
    else if (running)
        status.statusText = tr("VPN is off, and Echo can't tell whether torrents are tied to it");
    else
        status.statusText = tr("VPN is off");
    status.applying = m_applyingLock;
    status.applyMessage = m_applyingLock ? m_applyMessage : QString();
    status.configured = m_lock.valid;
    status.interfaceName = m_lock.interface;
    status.providerName = m_lock.valid ? m_vpn.provider(m_lock.interface) : QString();
    const QList<VpnDetect::Candidate> found = m_vpn.candidates();
    // With nothing locked yet, the one usable tunnel is offered already picked.
    // Nothing is locked by that.
    status.selectedInterface = !m_selectedInterface.isEmpty() || m_lock.valid ? m_selectedInterface
                                                                            : VpnDetect::preselect(found);
    status.connectError = status.connected ? QString() : m_connectError;
    status.canConnect = m_vpn.command(connectTarget(status.selectedInterface)).isValid();
    bool listedLock = false;
    QStringList approved = approvedInterfaces();
    if (m_lock.valid && !approved.contains(m_lock.interface))
        approved << m_lock.interface;
    for (const VpnDetect::Candidate &candidate : found) {
        Tunnel tunnel;
        tunnel.interface = candidate.link.name;
        tunnel.provider = m_vpn.provider(tunnel.interface);
        tunnel.kind = candidate.kind;
        tunnel.connected = candidate.link.up && !candidate.link.v4.isEmpty();
        tunnel.carriesPublicRoute = candidate.carries4;
        tunnel.approved = approved.contains(tunnel.interface);
        listedLock = listedLock || (m_lock.valid && tunnel.interface == m_lock.interface);
        // One approved and merely off is still the one to use.
        const bool away = tunnel.approved
            && (candidate.problem == VpnDetect::Problem::Down || candidate.problem == VpnDetect::Problem::NoAddress);
        tunnel.usable = candidate.problem == VpnDetect::Problem::None || away;
        if (!tunnel.usable)
            tunnel.unusableReason = VpnDetect::problemText(candidate.problem);
        tunnel.onDemand = away;
        tunnel.canConnect = m_vpn.command(tunnel.interface).isValid();
        if (tunnel.approved && status.connected)
            tunnel.location = status.location;
        status.detected << tunnel;
    }
    // Approved and not there at all.
    if (m_lock.valid && !listedLock) {
        Tunnel locked;
        locked.interface = m_lock.interface;
        locked.provider = status.providerName;
        locked.kind = m_lock.kind;
        locked.usable = true;
        locked.approved = true;
        locked.onDemand = true;
        locked.canConnect = m_vpn.command(locked.interface).isValid();
        status.detected.prepend(locked);
    }
    emit vpnChanged(status);
}

// Before anything is locked, Connect is for what is picked.
QString RpcBackend::connectTarget(const QString &selected) const {
    return m_lock.valid ? m_lock.interface : selected;
}

Lock::State RpcBackend::lockState() const {
    Lock::Evidence evidence;
    evidence.configured = m_lock.valid;
    evidence.applying = m_applyingLock;
    if (!evidence.configured)
        return Lock::state(evidence);
    evidence.startFailed = m_unitFailed || m_lock.state == "failed";
    evidence.present = lockPresent();
    evidence.table = m_lock.table;
    evidence.lockedIndex = m_lock.ifindex;
    // Asked now: a tunnel made anew since the last look isn't the one held.
    evidence.currentIndex = QNetworkInterface::interfaceIndexFromName(m_lock.interface);
    evidence.identityMatches = !cutOff();
    // The route and the kind are as detection last saw them, and count only for
    // the very interface that is there now.
    const VpnDetect::Link *link = m_vpn.snapshot().find(m_lock.interface);
    if (m_vpn.snapshot().valid && link && link->index == evidence.currentIndex) {
        // Something else holding the name fails as that, not as unrouted.
        if (VpnDetect::tunnelKind(*link) != m_lock.kind)
            evidence.identityMatches = false;
        else
            evidence.route = VpnDetect::problem(*link, m_vpn.snapshot()) == VpnDetect::Problem::None
                ? Lock::Check::Passed
                : Lock::Check::Failed;
    }
    evidence.probe = m_probe;
    evidence.unit = RootSide::unitProof(m_lock, m_unit, m_pid);
    evidence.engineUp = m_pid > 0;
    evidence.engineTied = m_pid > 0 && m_provenPid == m_pid;
    evidence.exposed = m_tie == Probe::Tie::Exposed;
    return Lock::state(evidence);
}

bool RpcBackend::lockPresent() const {
    return VpnMonitor::interfaceHolds(m_lock.interface, m_lock.v4);
}

void RpcBackend::publishSetup() {
    SetupStatus status;
    const Folders folders = wanted();
    status.needsSetup = needsSetup();
    status.applying = m_applying;
    status.applyMessage = m_applyMessage;
    status.lastError = m_setupError;
    // What the root side stopped or refused the engine for.
    if (status.lastError.isEmpty() && m_pid <= 0 && !m_lock.reason.isEmpty())
        status.lastError = tr("The engine is stopped: %1").arg(plain(m_lock.reason));
    status.downloadDir = folders.downloads;
    status.foldersPendingApply = !status.needsSetup && m_pick && !within(folders);
    status.downloadDirOnRemovable = m_drive.mounted && !m_options.downloadMount.isEmpty() && !m_drive.fixed;
    status.downloadDirNeedsPrealloc = m_drive.fill;
    status.filmsEnabled = folders.filmsOn;
    status.filmsDir = folders.filmsOn ? folders.films : QString();
    // Everything that can change while running.
    const QString told = QStringList{QString::number(status.downloadDirOnRemovable),
                                     QString::number(status.downloadDirNeedsPrealloc), QString::number(status.needsSetup),
                                     QString::number(status.applying), status.applyMessage, status.lastError,
                                     status.downloadDir, QString::number(status.filmsEnabled), status.filmsDir,
                                     QString::number(status.foldersPendingApply)}.join('\n');
    if (told == m_setupSent)
        return;
    m_setupSent = told;
    emit setupChanged(status);
}

void RpcBackend::publish() {
    publishEngine();
    publishVpn();
    publishSetup();
    publishTorrents();
}

void RpcBackend::becomeReady() {
    if (m_ready)
        return;
    m_ready = true;
    emit ready();
}

void RpcBackend::clearList() {
    m_torrents.clear();
    m_known.clear();
    m_videos.clear();
    if (!m_details.hash.isEmpty()) {
        m_details = {};
        emit detailsChanged(m_details);
    }
}

void RpcBackend::selectDetails(const QString &hash) {
    m_selected = hash;
    m_details = {};
    if (!hash.isEmpty())
        refresh();
}

// ---- What waits for the engine ----------------------------------------------

// Kept on disk so that closing the window loses nothing that was opened, and
// shared with the helper, which sends it with no window open.
void RpcBackend::loadPending() {
    if (m_options.configDir.isEmpty())
        return;
    if (!m_options.commandLine)
        PendingList::setAside(m_options.configDir);
    const QList<PendingList::Entry> stored = PendingList::read(m_options.configDir);
    QHash<QString, QString> errors;
    for (const PendingList::Entry &found : stored)
        errors.insert(found.id(), found.error);
    bool changed = false;
    QSet<QString> have;
    QStringList said;
    for (qsizetype i = 0; i < m_pending.size();) {
        Pending &torrent = m_pending[i];
        const QString id = entry(torrent).id();
        const auto found = errors.constFind(id);
        // What is being sent is this process's to settle.
        if (!torrent.sending && found == errors.constEnd()) {
            // The helper sent it, or forgot it.
            const Pending gone = m_pending.takeAt(i);
            if (gone.error.isEmpty()) {
                arriving(gone);
                // It had no window to say so in; here it is said once the
                // engine lists it, or now for one that can't be looked for.
                if (!m_options.commandLine && !m_courier) {
                    if (gone.hash.isEmpty())
                        said << gone.name; // told after the loop
                    else
                        m_announce.insert(gone.hash, gone.name);
                }
            }
            changed = true;
            continue;
        }
        if (!torrent.sending && torrent.error != *found) {
            torrent.error = *found;
            changed = true;
        }
        have.insert(id);
        ++i;
    }
    for (const PendingList::Entry &found : stored) {
        if (have.contains(found.id()))
            continue;
        have.insert(found.id());
        Pending torrent;
        torrent.hash = isHash(found.hash) ? found.hash : QString();
        torrent.name = plain(found.name);
        torrent.params = found.params;
        torrent.error = found.error;
        torrent.key = torrent.hash.isEmpty() ? "pending-" + QString::number(++m_pendingNumber) : torrent.hash;
        torrent.held = true;
        torrent.restored = true;
        m_pending << torrent;
        changed = true;
    }
    if (changed && m_ready)
        publishTorrents();
    for (const QString &name : std::as_const(said))
        finish("add", true, tr("Added %1").arg(name));
}

bool RpcBackend::listedAsFiled(const QString &hash) const {
    for (const TorrentData &torrent : m_torrents)
        if (torrent.hash == hash)
            return torrent.filed;
    return false;
}

// ---- Films ----------------------------------------------------------------

// The largest video file, as a path.
std::function<bool(const QString &folder)> RpcBackend::folderCheck(const QString &hash) const {
    // One of Echo's folders, or where this torrent's files really are: one added
    // before the folders were changed. A folder is only ever shown, so a file of
    // the torrent's lying there, reached through no link, is enough.
    return [options = m_options, files = m_known.value(hash).files](const QString &folder) {
        if (options.ownFolder(folder))
            return true;
        for (const QString &file : files) {
            const Prepare::Found found = Prepare::look(folder, file);
            if (found.whole || found.part)
                return true;
        }
        return false;
    };
}

QString RpcBackend::videoFile(const Known &torrent) const {
    qint64 largest = -1;
    QString found;
    for (qsizetype i = 0; i < torrent.files.size(); ++i) {
        if (MovieNames::isVideo(torrent.files[i]) && torrent.lengths.value(i) > largest) {
            largest = torrent.lengths.value(i);
            found = torrent.folder + "/" + torrent.files[i];
        }
    }
    return found;
}

// Read ahead of time, so a suggestion is complete when it is first asked for.
void RpcBackend::prefetchVideo() {
    if (m_options.commandLine || m_probing || !driveUsable())
        return;
    for (const TorrentData &torrent : std::as_const(m_torrents)) {
        const QString file = videoFile(m_known.value(torrent.hash));
        if (torrent.finished && !file.isEmpty() && m_videos.value(torrent.hash).file != file)
            return probeVideo(torrent.hash);
    }
}

void RpcBackend::probeVideo(const QString &hash) {
    const QString file = videoFile(m_known.value(hash));
    if (m_probing || file.isEmpty())
        return;
    m_probing = true;
    const QStringList roots = m_options.ownRoots();
    OffThread::run(this, [file, roots] {
        // The engine names it: only a plain file of Echo's folders is opened.
        const qsizetype slash = file.lastIndexOf('/');
        const SafeFile::Folder folder = SafeFile::openInside(file.left(slash), roots);
        return SafeFile::kind(folder, QFile::encodeName(file.mid(slash + 1))) == SafeFile::Regular
            ? MovieNames::probe(file)
            : QString();
    }, [this, hash, file](const QString &tags) {
        m_probing = false;
        m_videos.insert(hash, {file, tags});
        emit movieSuggestionChanged(hash);
        prefetchVideo();
    });
}

// ---- Renaming finished films ----------------------------------------------

QString RpcBackend::renamedTo(const QString &hash, const QString &name, const QString &folder) const {
    const Names::Record r = m_names.torrents.value(hash);
    if (r.state != "renamed")
        return {};
    const bool there = r.single ? name == r.from && folder == r.parent + "/" + r.to
                                : name == r.to && folder == r.parent;
    return there ? r.to : QString();
}

void RpcBackend::publishRenames() {
    QList<RenameData> list;
    for (auto it = m_names.torrents.begin(); it != m_names.torrents.end(); ++it) {
        const Names::Record &r = it.value();
        const auto torrent = m_known.constFind(it.key());
        if (torrent == m_known.constEnd() || r.state == "skip" || r.state == "moved")
            continue;
        // Only while there is something to undo, or to do.
        if (r.state == "renamed" && renamedTo(it.key(), torrent->name, torrent->folder).isEmpty())
            continue;
        if (r.state == "offer" && (torrent->name != r.from || torrent->folder != r.parent))
            continue;
        list << RenameData{it.key(), r.state,  plain(r.from), r.to,        r.reason,
                           r.single, r.manual, r.dismissed,   r.at};
    }
    std::sort(list.begin(), list.end(), [](const RenameData &a, const RenameData &b) { return a.hash < b.hash; });
    if (list == m_renames && m_autoRename == m_names.enabled)
        return;
    m_renames = list;
    m_autoRename = m_names.enabled;
    emit renamesChanged(m_renames, m_autoRename);
}

void RpcBackend::setAutoRename(bool on) {
    Names::Store(m_options.configDir).update([on](Names::State &s) {
        // What finished while it was off stays as it is.
        if (on && !s.enabled && s.since)
            s.since = QDateTime::currentSecsSinceEpoch();
        s.enabled = on;
    });
    readQueue();
    publishRenames();
}

void RpcBackend::dismissRename(const QString &hash) {
    Names::Store(m_options.configDir).update([&hash](Names::State &s) {
        if (s.torrents.contains(hash))
            s.torrents[hash].dismissed = true;
    });
    readQueue();
    publishRenames();
}

void RpcBackend::renameTorrent(const QString &hash, const QString &name) {
    askRename("rename", hash, name);
}

void RpcBackend::undoRename(const QString &hash) {
    askRename("undoRename", hash, {});
}

// The helper does it, so that it is finished with or without this window.
void RpcBackend::askRename(const QString &action, const QString &hash, const QString &name) {
    if (!engineThere(action))
        return;
    const qint64 id = m_lastRequest = std::max(m_lastRequest + 1, QDateTime::currentMSecsSinceEpoch());
    const bool kept = Names::Store(m_options.configDir).update([&](Names::State &s) {
        s.requests << Names::Request{id, action == "rename" ? "rename" : "undo", hash, name};
    });
    if (!kept)
        return finish(action, false, tr("The rename didn't work, and nothing was changed"));
    startKeeper([this, id, action] {
        QElapsedTimer since;
        since.start();
        watchRename(id, action, since);
    });
}

void RpcBackend::watchRename(qint64 id, const QString &action, QElapsedTimer since) {
    const Names::State state = Names::Store(m_options.configDir).read();
    for (const Names::Answer &answer : state.answers) {
        if (answer.id != id)
            continue;
        const QString &code = answer.code;
        const QString why = answer.ok
            ? (action == "rename" ? tr("Renamed to %1") : tr("The name is %1 again")).arg(plain(answer.name))
            : code == "busy"  ? tr("Echo is busy with the drive, so try again shortly")
            : code == "clash" ? tr("A folder with this name is already there")
            : code == "name"  ? tr("That folder name can't be used")
            : code == "gone"  ? tr("It has changed since, so nothing was renamed")
                              : tr("The rename didn't work, and nothing was changed");
        readQueue();
        return finish(action, answer.ok, why);
    }
    if (since.elapsed() > 120000) {
        // Not left to happen much later.
        Names::Store(m_options.configDir).update([id](Names::State &s) {
            s.requests.removeIf([id](const Names::Request &r) { return r.id == id; });
        });
        return finish(action, false, tr("Echo's helper didn't answer, so nothing was renamed"));
    }
    QTimer::singleShot(200, this, [this, id, action, since] { watchRename(id, action, since); });
}

MovieSuggestion RpcBackend::suggestMovie(const QString &hash, const QString &folderName) const {
    const auto found = m_known.constFind(hash);
    if (found == m_known.constEnd())
        return {};
    const Known &torrent = found.value();
    const QString video = videoFile(torrent);
    const bool probed = !video.isEmpty() && m_videos.value(hash).file == video;

    MovieSuggestion s;
    s.folderName = folderName.trimmed();
    // A name Echo gave, or one already in that form, is used as it is.
    static const QRegularExpression whole("^.+ \\((?:19|20)\\d\\d\\) \\(\\d{3,4}p\\)(?: \\((?:DV|HDR)\\))?$");
    QString given = renamedTo(hash, torrent.name, torrent.folder);
    if (given.isEmpty() && whole.match(torrent.name).hasMatch())
        given = torrent.name;
    if (s.folderName.isEmpty() && !given.isEmpty()) {
        s.folderName = given;
    } else if (s.folderName.isEmpty()) {
        s.folderName = MovieNames::title(torrent.name);
        if (probed && !m_videos.value(hash).tags.isEmpty())
            s.folderName += " " + m_videos.value(hash).tags;
        // Looking it up changes nothing the caller can see, only what is known.
        if (!probed && torrent.finished)
            QMetaObject::invokeMethod(const_cast<RpcBackend *>(this), [this, hash] {
                const_cast<RpcBackend *>(this)->probeVideo(hash);
            }, Qt::QueuedConnection);
    }
    s.targetPath = m_options.moviesDir + "/" + s.folderName;
    s.exists = !MovieNames::collision(m_drive.movies, s.folderName).isEmpty();

    if (!driveUsable())
        s.note = driveProblem();
    else if (!MovieNames::validFolderName(s.folderName))
        s.note = tr("That folder name can't be used");
    else if (listedAsFiled(hash)) {
        s.note = tr("It's already in the film library");
        s.exists = true;
    } else if (s.exists)
        s.note = tr("A folder with this name is already there");
    else if (!torrent.finished)
        s.note = tr("The download isn't finished yet");
    else if (video.isEmpty())
        s.note = tr("There is no video file in this torrent");
    else if (!given.isEmpty())
        ;
    else if (!probed)
        s.note = tr("Reading the video's resolution…");
    else if (m_videos.value(hash).tags.isEmpty())
        s.note = tr("Couldn't read the video's resolution");
    return s;
}
