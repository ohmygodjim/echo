#include "keeper.h"

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileSystemWatcher>
#include <QJsonDocument>
#include <QProcess>
#include <QThread>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "held.h"
#include "holders.h"
#include "movienames.h"
#include "pending.h"
#include "probe.h"
#include "rpcbackend.h"
#include "safefile.h"
#include "updater.h"

namespace {

const QJsonArray listFields{"hash_string",     "status",         "download_dir",
                            "left_until_done", "size_when_done", "metadata_percent_complete", "error", "webseeds",
                            "name",            "done_date"};
const QJsonArray jobFields{"hash_string", "status",         "download_dir", "files",      "file_stats",
                           "have_valid",  "have_unchecked", "added_date",   "metadata_percent_complete",
                           "piece_size"};

bool under(const QString &folder, const QString &mount) {
    return !mount.isEmpty() && (folder == mount || folder.startsWith(mount + "/"));
}

QJsonObject find(const QJsonArray &torrents, const QString &hash) {
    for (const QJsonValue &value : torrents)
        if (value.toObject().value("hash_string").toString().toLower() == hash)
            return value.toObject();
    return {};
}

QString hashOf(const QJsonObject &torrent) {
    return torrent.value("hash_string").toString().toLower();
}

} // namespace

Keeper::Keeper(const RpcOptions &options, QObject *parent)
    : QObject(parent), m_options(options), m_store(options.configDir), m_rpc(this) {}

Keeper::~Keeper() {
    if (m_lock >= 0)
        ::close(m_lock);
}

bool Keeper::lock() {
    QDir().mkpath(m_options.configDir);
    m_lock = ::open(QFile::encodeName(m_options.configDir + "/keeper.lock").constData(), O_RDWR | O_CREAT | O_CLOEXEC,
                    0600);
    return m_lock >= 0 && ::flock(m_lock, LOCK_EX | LOCK_NB) == 0;
}

RpcReply Keeper::call(const QString &method, const QJsonObject &params) {
    QEventLoop loop;
    RpcReply reply;
    m_rpc.setSocketPath(engineSocket(m_options));
    m_rpc.call(method, params, m_options.actionTimeoutMs, [&](const RpcReply &answer) {
        reply = answer;
        loop.quit();
    });
    loop.exec(); // the handler is never called from inside call()
    return reply;
}

int Keeper::step() {
    m_hurry = false;
    m_pid = m_options.findDaemon ? m_options.findDaemon(m_options.engineDir)
                                 : Probe::findDaemon(m_options.engineDir, m_pid);
    eject();
    const Prepare::State state = m_store.read();
    bool waiting = false;
    for (const Prepare::Job &job : state.jobs)
        waiting = waiting || job.error.isEmpty();
    m_waiting = waiting;
    m_needed = m_pid > 0 || waiting;
    if (m_pid <= 0) {
        m_guarding = false;
        m_filling = {};
        report({});
        return 1000;
    }

    deliver();
    const RpcReply list = call("torrent_get", {{"fields", listFields}});
    if (!list.ok()) {
        m_waiting = true; // an engine still starting, or busy: ask again soon
        return 1000;
    }
    const QJsonArray torrents = list.result.value("torrents").toArray();
    takeHeld();
    guardDrives(torrents);

    // Read again: the guard may have queued some.
    const Prepare::State queued = m_store.read();
    QList<Candidate> candidates;
    QSet<QString> present;
    for (const QJsonValue &value : torrents)
        present << hashOf(value.toObject());
    QJsonArray wanted;
    for (const Prepare::Job &job : queued.jobs)
        if (present.contains(job.hash))
            wanted << job.hash;
    QJsonArray details;
    if (!wanted.isEmpty()) {
        const RpcReply reply = call("torrent_get", {{"ids", wanted}, {"fields", jobFields}});
        if (!reply.ok())
            return 1000;
        details = reply.result.value("torrents").toArray();
    }
    for (const Prepare::Job &job : queued.jobs)
        triage(job, find(details, job.hash), &candidates);
    // A plan is only good while its torrent goes on waiting to be filled.
    QSet<QString> waitingStill;
    for (const Candidate &candidate : std::as_const(candidates))
        waitingStill << candidate.hash;
    m_plans.removeIf([&waitingStill](const auto &plan) { return !waitingStill.contains(plan.key()); });

    // What was filled for torrents that are gone is nobody's business any more.
    QStringList stale;
    for (auto it = queued.made.begin(); it != queued.made.end(); ++it)
        if (!present.contains(it.value()) && !queued.find(it.value())
            && Drive::at(driveFor(it.key()), m_options.mountTable).usable && !QFileInfo::exists(it.key()))
            stale << it.key();
    if (!stale.isEmpty())
        m_store.update([&](Prepare::State &s) {
            for (const QString &path : std::as_const(stale))
                s.made.remove(path);
        });

    // One torrent at a time: the one under way, else the first in the queue.
    qsizetype current = -1;
    for (qsizetype i = 0; i < candidates.size(); ++i)
        if (candidates[i].hash == m_current)
            current = i;
    if (current > 0)
        candidates.move(current, 0);
    const bool more = names(torrents, !candidates.isEmpty());
    if (candidates.isEmpty()) {
        m_current.clear();
        m_filling = {};
        report({});
        return m_hurry || more ? 250 : 1000;
    }
    const auto job = Update::holdForJob(m_options.configDir); // no engine swap mid-batch
    if (!job)
        return 1000;
    m_current = candidates.first().hash;
    const bool wrote = fill(candidates.first());
    report(candidates);
    return wrote ? 0 : m_hurry ? 250 : 1000;
}

// What was opened while the engine couldn't take it. The window's own code
// sends it, so that every rule it holds to holds here too.
void Keeper::deliver() {
    if (!PendingList::waiting(m_options.configDir))
        return;
    const auto job = Update::holdForJob(m_options.configDir); // no engine swap meanwhile
    if (!job)
        return;
    RpcOptions options = m_options;
    options.keeperCommand.clear(); // what it queues, this round sees
    options.keeperFallback.clear();
    RpcBackend courier(options);
    QEventLoop loop;
    bool done = false;
    courier.deliver([&] {
        done = true;
        loop.quit();
    });
    if (!done)
        loop.exec();
}

// ---- Drives -------------------------------------------------------------------

QString Keeper::driveFor(const QString &folder) const {
    for (const QString &mount : {m_options.downloadMount, m_options.moviesMount})
        if (under(folder, mount))
            return mount;
    return Probe::requiredMount(folder);
}

// Running, and not a film that is all there: those are what come back.
bool Keeper::eligible(const QJsonObject &t) const {
    if (t.value("status").toInt() == 0)
        return false;
    const bool finished = t.value("left_until_done").toInteger(1) == 0 && t.value("size_when_done").toInteger() > 0
        && t.value("metadata_percent_complete").toDouble() >= 1;
    if (!finished)
        return true;
    const QString folder = t.value("download_dir").toString();
    if (under(folder, m_options.moviesDir))
        return false;
    for (const QJsonValue &file : t.value("files").toArray())
        if (MovieNames::isVideo(file.toObject().value("name").toString()))
            return false;
    return true;
}

// What engine-check paused because its drive was away (held.h) is remembered
// like anything that was running when a drive went.
void Keeper::takeHeld() {
    // In the engine's folder: a pipe or a link planted there is not opened.
    const QString list = Held::listFile(m_options.engineDir);
    QByteArray data;
    if (!SafeFile::read(list, 1 << 22, &data))
        return;
    const QJsonObject all = QJsonDocument::fromJson(data).object();
    static const QRegularExpression hex("^[0-9a-f]{40}$");
    for (auto it = all.begin(); it != all.end(); ++it) {
        const QString mount = it.key();
        if (mount != m_options.downloadMount && mount != m_options.moviesMount
            && mount != Probe::requiredMount(mount))
            continue;
        QJsonArray hashes;
        for (const QJsonValue &hash : it.value().toArray())
            if (hex.match(hash.toString()).hasMatch())
                hashes << hash;
        if (mount.isEmpty() || hashes.isEmpty())
            continue;
        const RpcReply reply = call("torrent_get", {{"ids", hashes},
                                                    {"fields", QJsonArray{"hash_string", "download_dir", "files",
                                                                          "left_until_done", "size_when_done",
                                                                          "metadata_percent_complete"}}});
        if (!reply.ok())
            return; // asked again next round
        m_store.update([&](Prepare::State &s) {
            for (const QJsonValue &value : reply.result.value("torrents").toArray()) {
                QJsonObject t = value.toObject();
                t.insert("status", 1); // running, as it was
                if (!eligible(t))
                    continue;
                Prepare::Lost &lost = s.drives[mount];
                if (lost.uuid.isEmpty())
                    lost.uuid = s.known.value(mount);
                if (!lost.resume.contains(hashOf(t)))
                    lost.resume << hashOf(t);
            }
        });
    }
    QFile::remove(list);
}

void Keeper::guardDrives(const QJsonArray &list) {
    const Prepare::State state = m_store.read();
    QHash<QString, QList<QJsonObject>> on;
    for (const QString &mount : {m_options.downloadMount, m_options.moviesMount})
        if (!mount.isEmpty())
            on[mount];
    for (auto it = state.drives.begin(); it != state.drives.end(); ++it)
        on[it.key()];
    for (const QJsonValue &value : list) {
        const QString mount = driveFor(value.toObject().value("download_dir").toString());
        if (!mount.isEmpty())
            on[mount] << value.toObject();
    }

    // Whether a finished torrent is a film is told by its files.
    QJsonArray finished;
    for (const auto &torrents : std::as_const(on))
        for (const QJsonObject &t : torrents)
            if (t.value("status").toInt() != 0 && t.value("left_until_done").toInteger(1) == 0)
                finished << t.value("hash_string");
    QJsonArray files;
    if (!finished.isEmpty()) {
        const RpcReply reply = call("torrent_get", {{"ids", finished}, {"fields", QJsonArray{"hash_string", "files"}}});
        if (!reply.ok())
            return;
        files = reply.result.value("torrents").toArray();
    }

    m_guarding = false;
    for (auto it = on.begin(); it != on.end(); ++it) {
        const QString &mount = it.key();
        QStringList active;
        QJsonArray running;
        for (QJsonObject t : std::as_const(it.value())) {
            if (t.value("status").toInt() == 0)
                continue;
            running << t.value("hash_string");
            t.insert("files", find(files, hashOf(t)).value("files"));
            if (eligible(t))
                active << hashOf(t);
        }
        m_guarding = m_guarding || (!mount.isEmpty() && !running.isEmpty());
        // Looked at after the list was read: if the drive is there now, the
        // list is what was running while it was.
        const Drive::Mount drive = Drive::at(mount, m_options.mountTable);
        const bool remounted = drive.usable && m_seen.contains(mount) && m_seen[mount].id != drive.id;
        const bool recorded = state.drives.contains(mount);

        if (!drive.usable) {
            for (const QJsonObject &t : std::as_const(it.value()))
                m_checked.remove(hashOf(t));
        } else if (!remounted) {
            checkAgain(mount, it.value());
        }

        if (drive.usable && !remounted) {
            const QString lostUuid = state.drives.value(mount).uuid;
            if (!recorded) {
                m_seen[mount] = {drive.uuid, drive.id, active};
                // Kept, in case the drive is already gone when next started.
                if (!mount.isEmpty() && state.known.value(mount) != drive.uuid)
                    m_store.update([&](Prepare::State &s) { s.known.insert(mount, drive.uuid); });
            } else if (lostUuid.isEmpty() || lostUuid == drive.uuid) {
                // Its unit binds folders in as they are at a start.
                if (m_options.foldersBound && !m_seen.contains(mount))
                    restartEngine();
                // Back: checked first, then filled if need be, then started.
                m_store.update([&](Prepare::State &s) {
                    const QStringList resume = s.drives.value(mount).resume;
                    for (const QJsonObject &t : std::as_const(it.value()))
                        if (resume.contains(hashOf(t)) || s.find(hashOf(t))) {
                            Prepare::Job &job = s.add(hashOf(t));
                            job.verify = true;
                        }
                    s.drives.remove(mount);
                });
            }
            // Another filesystem at the same place: what was lost stays lost.
            continue;
        }

        if (m_seen.contains(mount))
            for (const QString &hash : std::as_const(m_seen[mount].active))
                if (!active.contains(hash))
                    active << hash;
        const QString uuid = m_seen.contains(mount) ? m_seen[mount].uuid : state.known.value(mount);
        if (!active.isEmpty() || recorded)
            m_store.update([&](Prepare::State &s) {
                Prepare::Lost &lost = s.drives[mount];
                if (lost.uuid.isEmpty())
                    lost.uuid = uuid;
                for (const QString &hash : std::as_const(active))
                    if (!lost.resume.contains(hash))
                        lost.resume << hash;
            });
        m_seen.remove(mount);
        if (!running.isEmpty()) {
            const Prepare::Store::Writing hold(m_store);
            call("torrent_stop", {{"ids", running}});
        }
    }
}

// A torrent that found its files gone keeps saying so once they are back,
// unless it is resumed. One whose files are all there is checked again.
void Keeper::checkAgain(const QString &mount, const QList<QJsonObject> &torrents) {
    if (m_checkedPid != m_pid)
        m_checked.clear();
    m_checkedPid = m_pid;
    const Prepare::State state = m_store.read();
    for (const QJsonObject &t : torrents) {
        const QString hash = hashOf(t);
        if (t.value("status").toInt() != 0 || t.value("error").toInt() != 3 || m_checked.contains(hash)
            || state.drives.value(mount).resume.contains(hash) || state.find(hash))
            continue;
        const QString folder = t.value("download_dir").toString();
        const RpcReply reply = call("torrent_get", {{"ids", QJsonArray{hash}},
                                                    {"fields", QJsonArray{"hash_string", "files"}}});
        if (!reply.ok())
            return;
        const QJsonArray files = reply.result.value("torrents").toArray().at(0).toObject().value("files").toArray();
        bool there = !files.isEmpty() && m_options.ownFolder(folder);
        for (const QJsonValue &file : files) {
            const Prepare::Found found = there ? Prepare::look(folder, file.toObject().value("name").toString(),
                                                               m_options.ownRoots())
                                               : Prepare::Found();
            there = there && (found.whole || found.part);
        }
        m_checked.insert(hash);
        if (there)
            call("torrent_verify", {{"ids", QJsonArray{hash}}});
    }
}

// ---- Ejecting -----------------------------------------------------------------

// Stops what runs or waits on the drive, and remembers it for its return.
bool Keeper::pauseDrive(const QString &mount, bool &lateData) {
    if (m_pid <= 0)
        return true;
    const RpcReply list = call("torrent_get", {{"fields", listFields}});
    if (!list.ok())
        return false;
    const Prepare::Store::Writing hold(m_store);
    QJsonArray running;
    m_store.update([&](Prepare::State &s) {
        Prepare::Lost &lost = s.drives[mount];
        for (const QJsonValue &value : list.result.value("torrents").toArray()) {
            const QJsonObject t = value.toObject();
            const QString hash = hashOf(t);
            // A magnet still staged waits there for the drive it is meant for.
            if (driveFor(t.value("download_dir").toString()) != mount)
                continue;
            if (!t.value("webseeds").toArray().isEmpty() && t.value("left_until_done").toInteger() > 0)
                lateData = true;
            if (t.value("status").toInt() != 0)
                running << hash;
            if ((t.value("status").toInt() != 0 || s.find(hash)) && !lost.resume.contains(hash))
                lost.resume << hash;
            s.remove(hash);
        }
    });
    return running.isEmpty() || call("torrent_stop", {{"ids", running}}).ok();
}

// The engine sometimes keeps a stopped torrent's file open for good.
void Keeper::restartEngine() {
    if (m_options.restartCommand.isEmpty())
        return;
    const qint64 before = m_pid;
    QProcess::execute(m_options.restartCommand.first(), m_options.restartCommand.mid(1));
    QElapsedTimer took;
    took.start();
    while (took.elapsed() < 60000) {
        m_pid = m_options.findDaemon ? m_options.findDaemon(m_options.engineDir)
                                     : Probe::findDaemon(m_options.engineDir, 0);
        if (m_pid > 0 && m_pid != before && call("torrent_get", {{"fields", QJsonArray{"hash_string"}}}).ok())
            return;
        if (m_pid > 0 && took.elapsed() > 5000 && m_pid == before)
            return; // it wasn't restarted
        QThread::msleep(200);
    }
}

std::pair<QString, QString> Keeper::ejectDrive(const QString &mount) {
    const Drive::Mount drive = Drive::at(mount, m_options.mountTable);
    const Prepare::State had = m_store.read();
    if (!drive.usable)
        return {"done", {}};
    m_store.update([&](Prepare::State &s) {
        Prepare::Lost &lost = s.drives[mount];
        // What an earlier departure left is this drive's only if it is that one.
        if (!had.drives.value(mount).uuid.isEmpty() && had.drives.value(mount).uuid != drive.uuid)
            lost.resume.clear();
        lost.uuid = drive.uuid;
    });
    m_seen.remove(mount);

    QElapsedTimer took, others;
    took.start();
    bool restarted = false;
    QStringList names;
    while (took.elapsed() < m_options.ejectEngineMs + 30000) {
        bool lateData = false;
        const bool paused = pauseDrive(mount, lateData);
        bool engine = false, self = false;
        names.clear();
        for (const Holders::Holder &holder : Holders::of(drive.device, mount)) {
            if (holder.pid == m_pid)
                engine = true;
            else if (holder.pid == ::getpid())
                self = true;
            else if (!names.contains(holder.name))
                names << holder.name;
        }
        if (names.isEmpty())
            others.invalidate();
        else if (!others.isValid())
            others.start();
        // A stopped torrent's web seed requests go on, and what they bring is
        // written wherever its folder then is: only a new engine has none.
        if (paused && lateData && !restarted && names.isEmpty()) {
            restartEngine();
            restarted = true;
            continue;
        }
        if (paused && !engine && !self) {
            if (names.isEmpty()) {
                QProcess unmount;
                unmount.setProcessChannelMode(QProcess::MergedChannels);
                unmount.start(m_options.unmountCommand.first(), m_options.unmountCommand.mid(1) << drive.source);
                const bool ran = unmount.waitForFinished(120000) && unmount.exitStatus() == QProcess::NormalExit;
                const QString said = QString::fromUtf8(unmount.readAll()).simplified().left(200);
                if (ran && unmount.exitCode() == 0) {
                    // Looked at: a filesystem still mounted anywhere isn't flushed.
                    for (int i = 0; i < 25; ++i) {
                        const QList<Holders::Holder> left = Holders::mounting(drive.device);
                        // The engine's unit still has its folder bound in: a
                        // new start of it doesn't.
                        if (m_options.foldersBound && !restarted
                            && std::any_of(left.cbegin(), left.cend(),
                                           [this](const Holders::Holder &h) { return h.pid == m_pid; })) {
                            restartEngine();
                            restarted = true;
                        }
                        if (left.isEmpty()) {
                            // The whole disk is unplugged, not one filesystem.
                            const QStringList others =
                                Holders::sameDisk(drive.device, m_options.mountTable, m_options.sysDevices);
                            if (!others.isEmpty())
                                return {"others", others.join(", ")};
                            return {"done", {}};
                        }
                        names = {left.first().name};
                        QThread::msleep(200);
                    }
                    return {"busy", names.first()};
                }
                if (!said.contains("busy", Qt::CaseInsensitive))
                    return {"failed", said.isEmpty() ? unmount.errorString() : said};
                if (!others.isValid())
                    others.start(); // held by one that can't be looked into
            }
            if (others.isValid() && others.elapsed() >= m_options.ejectOthersMs)
                return {"busy", names.join(", ")};
        }
        if (engine && !restarted && took.elapsed() >= m_options.ejectEngineMs) {
            restartEngine();
            restarted = true;
        }
        QThread::msleep(200);
    }
    return names.isEmpty() ? std::make_pair(QString("stuck"), QString()) : std::make_pair(QString("busy"), names.join(", "));
}

// Asked for by the window or the command line (Held::askEject); done here so
// that it goes on with neither.
void Keeper::eject() {
    const Prepare::State state = m_store.read();
    if (!state.ejecting())
        return;
    const qint64 id = state.eject.id;
    const auto say = [&](const QString &phase, const QString &drive, const QString &detail) {
        m_store.update([&](Prepare::State &s) {
            if (s.eject.id == id)
                s.eject = {id, phase, drive, detail, QDateTime::currentSecsSinceEpoch()};
        });
    };
    m_filling = {};
    m_plans.clear();
    report({});
    const QString mount = Held::driveToEject(m_options);
    if (mount.isEmpty())
        return say("none", {}, {});
    const QString name = QFileInfo(mount).fileName();
    say("working", name, {});
    const auto [phase, detail] = ejectDrive(mount);
    // "others" is unmounted too: what ran waits for the drive's return.
    if (phase != "done" && phase != "others") {
        // Still here: what was running goes on as it was.
        m_store.update([&](Prepare::State &s) {
            for (const QString &hash : s.drives.value(mount).resume)
                s.add(hash);
            s.drives.remove(mount);
        });
    }
    say(phase, name, detail);
}

// ---- The queue ----------------------------------------------------------------

bool Keeper::mayStart() {
    const RpcReply session = call("session_get", {{"fields", QJsonArray{"lpd_enabled", "port_forwarding_enabled",
                                                                       "peer_port"}}});
    return session.ok() && engineMayStart(m_options, m_pid, session.result);
}

// Under the write lock, so that a pause or a removal that got in first stands.
void Keeper::start(const QString &hash) {
    const Prepare::Store::Writing hold(m_store);
    const Prepare::Job *job = nullptr;
    const Prepare::State state = m_store.read();
    job = state.find(hash);
    if (!job || !job->error.isEmpty() || !mayStart())
        return;
    if (call("torrent_start", {{"ids", QJsonArray{hash}}}).ok())
        m_store.update([&](Prepare::State &s) { s.remove(hash); });
}

void Keeper::fail(const QString &hash, const QString &why) {
    m_filling = {};
    m_plans.remove(hash);
    m_store.update([&](Prepare::State &s) {
        if (Prepare::Job *job = s.find(hash))
            job->error = why;
    });
}

void Keeper::triage(const Prepare::Job &job, const QJsonObject &t, QList<Candidate> *candidates) {
    if (t.isEmpty()) {
        // Queued just before it is added; after a minute it never was.
        if (QDateTime::currentSecsSinceEpoch() - job.addedAt > 60)
            m_store.update([&](Prepare::State &s) { s.remove(job.hash); });
        return;
    }
    if (!job.error.isEmpty())
        return;
    const int status = t.value("status").toInt();
    if (t.value("metadata_percent_complete").toDouble() < 1) {
        // A magnet has to run to learn what it holds. It waits in the staging
        // folder, or has been checked before.
        m_hurry = true;
        if (status == 0) {
            const Prepare::Store::Writing hold(m_store);
            if (m_store.read().find(job.hash) && mayStart())
                call("torrent_start", {{"ids", QJsonArray{job.hash}}});
        }
        return;
    }
    const QString folder = t.value("download_dir").toString();
    const bool staged = folder == m_options.stagingDir();
    const QString target = staged ? m_options.downloadDir : folder;
    // Nothing is done for a drive that isn't there.
    if (!Drive::at(driveFor(target), m_options.mountTable).usable || !QFileInfo(target).isDir()) {
        m_stopped.remove(job.hash);
        return;
    }
    // The engine names the folder, and this writes without its restrictions.
    if (!m_options.ownFolder(target))
        return fail(job.hash, "unsafe");
    if (status == 1 || status == 2) { // being checked
        m_stopped.remove(job.hash);
        return;
    }
    if (status != 0) {
        m_stopped.remove(job.hash);
        const Prepare::Store::Writing hold(m_store);
        if (m_store.read().find(job.hash))
            call("torrent_stop", {{"ids", QJsonArray{job.hash}}});
        return;
    }
    if (staged) {
        m_stopped.remove(job.hash);
        const Prepare::Store::Writing hold(m_store);
        if (m_store.read().find(job.hash)
            && call("torrent_set_location", {{"ids", QJsonArray{job.hash}}, {"location", target}, {"move", false}}).ok())
            m_store.update([&](Prepare::State &s) {
                if (Prepare::Job *queued = s.find(job.hash))
                    queued->verify = true;
            });
        return;
    }
    if (job.verify) {
        m_stopped.remove(job.hash);
        if (call("torrent_verify", {{"ids", QJsonArray{job.hash}}}).ok())
            m_store.update([&](Prepare::State &s) {
                if (Prepare::Job *queued = s.find(job.hash))
                    queued->verify = false;
            });
        return;
    }
    // The daemon may not have begun the check it is about to make.
    QElapsedTimer &still = m_stopped[job.hash];
    if (!still.isValid())
        still.start();
    if (still.elapsed() < m_options.settleMs)
        return;
    const QString key = planKey(t);
    Candidate candidate = m_plans.value(job.hash);
    // Looked at anew once everything it named is written, before starting.
    if (candidate.key != key || candidate.files.isEmpty()) {
        candidate = plan(job, t);
        candidate.key = key;
    }
    if (candidate.files.isEmpty()) {
        start(job.hash);
    } else {
        m_plans.insert(job.hash, candidate);
        candidates->append(candidate);
    }
}

// Where the files are, on which drive, and which are wanted.
QString Keeper::planKey(const QJsonObject &t) const {
    const QString folder = t.value("download_dir").toString();
    const Drive::Mount drive = Drive::at(driveFor(folder), m_options.mountTable);
    QString key = folder + '\n' + drive.uuid + '\n' + QString::number(drive.id) + '\n';
    for (const QJsonValue &file : t.value("file_stats").toArray())
        key += file.toObject().value("wanted").toBool(true) ? '1' : '0';
    return key;
}

Keeper::Candidate Keeper::plan(const Prepare::Job &job, const QJsonObject &t) const {
    Candidate candidate;
    candidate.hash = job.hash;
    candidate.folder = t.value("download_dir").toString();
    if (!m_options.needsFill(candidate.folder))
        return candidate;
    const Prepare::State state = m_store.read();
    const bool empty = t.value("have_valid").toInteger() + t.value("have_unchecked").toInteger() == 0;
    const qint64 added = t.value("added_date").toInteger();
    const QJsonArray files = t.value("files").toArray();
    const QJsonArray stats = t.value("file_stats").toArray();
    // Every file, however small: the daemon's one thread zero-fills what it
    // skips in a new file and answers nothing meanwhile, and it skips through
    // one file after another and torrent after torrent before it does. On a
    // busy 100 MB/s exFAT drive, eight torrents of 60 MB each kept it silent
    // for 10 s and one of forty 25 MB files for 2.2 s, so no size is small
    // enough to leave. Filling a small one takes as little as it is small.
    //
    // The files the daemon will write to: the wanted ones, and a skipped one
    // whose last piece runs into a wanted one, since the daemon writes that
    // piece's beginning at the skipped file's far end.
    QList<qsizetype> written;
    const qint64 piece = t.value("piece_size").toInteger();
    qint64 start = 0;
    // The engine's word for them: kept where their sum can't overflow.
    const auto lengthOf = [](const QJsonValue &file) {
        return qBound<qint64>(0, file.toObject().value("length").toInteger(), qint64(1) << 42);
    };
    for (const QJsonValue &file : files)
        start += lengthOf(file);
    qint64 nextWanted = -1; // where the nearest wanted file after this one begins
    for (qsizetype i = files.size() - 1; i >= 0; --i) {
        const qint64 length = lengthOf(files[i]);
        start -= length;
        const bool wanted = stats.at(i).toObject().value("wanted").toBool(true);
        const bool shared = piece > 0 && length > 0 && nextWanted >= 0
            && nextWanted / piece == (start + length - 1) / piece;
        if (length > 0 && (wanted || shared))
            written.prepend(i);
        if (wanted && length > 0)
            nextWanted = start;
    }
    for (const qsizetype i : std::as_const(written)) {
        const QJsonObject file = files[i].toObject();
        const QString name = file.value("name").toString();
        const qint64 length = lengthOf(files[i]);
        const Prepare::Found found = Prepare::look(candidate.folder, name, m_options.ownRoots());
        if (found.whole)
            continue;
        // Older than the torrent, and nothing of it matched: someone's own file
        // that the engine renamed. It is not ours to lengthen.
        if (found.part && empty && found.modified < added && !state.made.contains(candidate.folder + "/" + name + ".part"))
            continue;
        candidate.total += length;
        candidate.done += std::min(found.size, length);
        if (found.size >= length)
            continue;
        candidate.need += length - found.size;
        candidate.files << std::make_pair(name, length);
    }
    return candidate;
}

// One batch: a part of a large file, or as many small ones as it holds. True if
// something was done, so that the next round follows at once.
bool Keeper::fill(Candidate &candidate) {
    const Drive::Mount drive = Drive::at(driveFor(candidate.folder), m_options.mountTable);
    // Asked before writing, rather than filling the drive to the brim.
    struct statvfs space {};
    if (::statvfs(QFile::encodeName(candidate.folder).constData(), &space) == 0
        && qint64(space.f_bavail) * qint64(space.f_frsize) < candidate.need + (16 << 20)) {
        fail(candidate.hash, "space");
        return false;
    }

    const Prepare::Store::Writing hold(m_store);
    const Prepare::State state = m_store.read();
    const Prepare::Job *job = state.find(candidate.hash);
    const RpcReply now = call("torrent_get", {{"ids", QJsonArray{candidate.hash}}, {"fields", QJsonArray{"status"}}});
    if (!job || !job->error.isEmpty() || !drive.usable || !now.ok()
        || now.result.value("torrents").toArray().at(0).toObject().value("status").toInt(-1) != 0) {
        m_filling = {};
        return false;
    }
    // Recorded first, so a helper that dies here knows the files as its own.
    QStringList unrecorded;
    for (const auto &[name, length] : candidate.files) {
        const QString path = candidate.folder + "/" + name + ".part";
        if (!state.made.contains(path))
            unrecorded << path;
    }
    if (!unrecorded.isEmpty())
        m_store.update([&](Prepare::State &s) {
            for (const QString &path : std::as_const(unrecorded))
                s.made.insert(path, candidate.hash);
        });

    // The lock is let go after a moment, so a pause or removal isn't kept waiting.
    QElapsedTimer took;
    took.start();
    qint64 written = 0;
    bool unsynced = false;
    while (!candidate.files.isEmpty()) {
        const QString name = candidate.files.first().first;
        const qint64 length = candidate.files.first().second;
        if (!m_filling.append || m_filling.hash != candidate.hash || m_filling.file != name
            || m_filling.uuid != drive.uuid) {
            m_filling = {candidate.hash, name, drive.uuid,
                         std::make_unique<Prepare::Append>(candidate.folder, name, length, m_options.ownRoots()),
                         m_filling.rate};
        }
        const Prepare::Append::Result result =
            m_filling.append->step(m_options.fillBatch - written, m_options.fillChunk);
        const qint64 wrote = m_filling.append->written();
        written += wrote;
        unsynced = unsynced || (wrote > 0 && wrote < Prepare::Append::kSyncAlone);
        switch (result) {
        case Prepare::Append::More:
            break;
        case Prepare::Append::Done:
        case Prepare::Append::Exists: // the next look leaves it out
            m_filling.append.reset();
            candidate.files.removeFirst();
            break;
        case Prepare::Append::NoSpace:
            fail(candidate.hash, "space");
            return false;
        case Prepare::Append::Unsafe:
            fail(candidate.hash, "unsafe");
            return false;
        case Prepare::Append::Failed:
            fail(candidate.hash, "write");
            return false;
        }
        if (result == Prepare::Append::More || written >= m_options.fillBatch || took.elapsed() > 500)
            break;
    }
    if (unsynced) {
        const int folder = ::open(QFile::encodeName(candidate.folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        const bool synced = folder >= 0 && ::syncfs(folder) == 0;
        if (folder >= 0)
            ::close(folder);
        if (!synced) {
            fail(candidate.hash, "write");
            return false;
        }
    }
    candidate.done = std::min(candidate.done + written, candidate.total);
    candidate.need = std::max<qint64>(0, candidate.need - written);
    m_plans.insert(candidate.hash, candidate);
    const qint64 rate = written * 1000 / std::max<qint64>(1, took.elapsed());
    m_filling.rate = m_filling.rate > 0 ? (m_filling.rate * 3 + rate) / 4 : rate;
    return true;
}

void Keeper::report(const QList<Candidate> &candidates) {
    QHash<QString, Prepare::Progress> progress;
    for (qsizetype i = 0; i < candidates.size(); ++i) {
        const Candidate &c = candidates[i];
        Prepare::Progress p;
        p.total = c.total;
        p.done = c.done;
        p.ahead = int(i);
        if (i == 0) {
            p.rate = m_filling.rate;
            p.eta = p.rate > 0 ? (p.total - p.done) / p.rate : -1;
        }
        progress.insert(c.hash, p);
    }
    Prepare::writeProgress(m_options.progressFile, progress);
}

int Keeper::rest(int wait) const {
    // No engine and nothing queued: its folder appearing wakes this. While the
    // folder is there the engine is starting or stopping, so look again soon.
    if (!m_needed)
        return QFileInfo::exists(QFileInfo(engineSocket(m_options)).path()) ? 2000 : 60000;
    // An idle engine is only asked often enough to know what was running on a
    // drive when it is pulled.
    if (m_pid > 0 && !m_waiting && !m_hurry && wait >= 1000)
        return m_guarding ? 3000 : 15000;
    return wait;
}

int Keeper::run() {
    MountWatcher mounts;
    QFileSystemWatcher files;
    // Set by anything that happens, also during a round's own calls, so that
    // nothing is slept through.
    bool woken = false;
    QEventLoop loop;
    const auto wake = [&woken, &loop] {
        woken = true;
        loop.quit();
    };
    connect(&mounts, &MountWatcher::changed, &loop, wake);
    connect(&files, &QFileSystemWatcher::directoryChanged, &loop, wake);
    QTimer timer;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);

    const QString settings = m_options.configDir + "/echo-torrent.json";
    QDateTime read = QFileInfo(settings).lastModified();
    QElapsedTimer idle;
    for (;;) {
        if (m_options.keeperStays) {
            if (reload && QFileInfo(settings).lastModified() != read) {
                read = QFileInfo(settings).lastModified();
                m_options = reload();
                m_seen.clear();
                m_filling = {};
            }
            // The jobs, and the folder the engine's own is made in.
            for (const QString &folder : {m_options.configDir,
                                          QFileInfo(QFileInfo(engineSocket(m_options)).path()).path()})
                if (!files.directories().contains(folder) && QFileInfo(folder).isDir())
                    files.addPath(folder);
        }
        woken = false;
        int wait = step();
        if (m_options.keeperStays) {
            wait = rest(wait);
        } else {
            if (m_needed)
                idle.invalidate();
            else if (!idle.isValid())
                idle.start();
            else if (idle.elapsed() > 30000)
                return 0;
        }
        // Woken already: once more, but not in a spin.
        timer.start(woken ? std::min(wait, 100) : wait);
        loop.exec();
    }
}
