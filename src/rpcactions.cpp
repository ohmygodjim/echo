// Everything the user can ask of the real engine. Each action ends in exactly
// one finish(). Nothing is repeated blindly: a request that got no answer may
// still have been carried out, so adds, removes and moves read the daemon's
// state before and after.
#include "rpcbackend.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QUrlQuery>

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "movienames.h"
#include "names.h"
#include "offthread.h"
#include "safefile.h"
#include "torrentfile.h"
#include "trash.h"
#include "updater.h"

struct RpcBackend::Wait {
    QString hash;
    QStringList fields;
    std::function<bool(const QJsonObject &)> test;
    std::function<void(bool, bool, const QJsonObject &)> done;
    int deadlineMs = 0;
    QElapsedTimer elapsed;
};

struct RpcBackend::Move {
    std::shared_ptr<void> job; // no engine swap meanwhile
    std::shared_ptr<void> lock; // and no rename by the helper (names.h)
    QString hash;
    QString folderName; // the film's folder
    QString name;       // the torrent's top file or folder, as it is now
    QString source;     // where it was downloaded
    QString location;   // what torrent_set_location is given
    QString target;     // the film's folder, as a path
    QStringList files;  // relative to source, as they are now
    QStringList present;
    bool single = false;
    bool renamed = false;
    bool leftovers = false;
    bool claimed = false; // the target folder is one we made
    bool running = false; // wasn't paused when the move was asked for
};

namespace {

QJsonArray one(const QString &hash) {
    return {hash};
}

const QStringList wholeFields{"hash_string", "name",        "download_dir",  "files",
                              "status",      "have_valid",  "have_unchecked", "left_until_done",
                              "size_when_done", "metadata_percent_complete", "downloaded_ever", "added_date"};

QJsonObject find(const QJsonArray &torrents, const QString &hash) {
    for (const QJsonValue &value : torrents)
        if (value.toObject().value("hash_string").toString().toLower() == hash)
            return value.toObject();
    return {};
}

QStringList fileNames(const QJsonObject &torrent) {
    QStringList names;
    for (const QJsonValue &file : torrent.value("files").toArray())
        names << file.toObject().value("name").toString();
    return names;
}

QStringList entries(const QString &folder) {
    return QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

// The device of a path, or of its nearest existing parent.
quint64 deviceOf(QString path) {
    struct stat info {};
    while (::stat(QFile::encodeName(path).constData(), &info) != 0) {
        const QString parent = QFileInfo(path).path();
        if (parent == path)
            return 0;
        path = parent;
    }
    return quint64(info.st_dev);
}

// The engine renames a same-named file that doesn't match to .part as soon as
// a torrent is added, before anything is downloaded. Those names go back: only
// when nothing was downloaded, no piece matches, and the file was last written
// before the torrent was added. A blank the helper made in an earlier go is not
// the user's, however old: it keeps its .part.
void restoreNames(const QStringList &roots, const QString &folder, const QStringList &files, qint64 addedAt,
                  const QHash<QString, QString> &made) {
    for (const QString &file : files) {
        if (!Trash::safeRelative(file))
            continue;
        const QString path = folder + "/" + file;
        const SafeFile::Folder parent = SafeFile::openInside(path.left(path.lastIndexOf('/')), roots);
        const QByteArray leaf = QFile::encodeName(path.mid(path.lastIndexOf('/') + 1));
        struct stat part {};
        if (SafeFile::kind(parent, leaf + ".part", &part) == SafeFile::Regular
            && SafeFile::kind(parent, leaf) == SafeFile::Missing && !made.contains(path + ".part")
            && part.st_mtime < addedAt)
            SafeFile::renameNew(parent, leaf + ".part", leaf); // never onto another file
    }
}

} // namespace

void RpcBackend::finish(const QString &action, bool ok, const QString &message) {
    if (action == "startEngine" && std::exchange(m_applyWaits, false))
        emit applyFinished(ok, message);
    emit actionFinished(action, ok, message);
    refresh();
}

void RpcBackend::setBusy(const QString &hash, bool busy) {
    if (busy)
        m_busy.insert(hash);
    else
        m_busy.remove(hash);
    if (m_busy.isEmpty())
        m_stayOpen.reset();
    else if (!m_stayOpen)
        m_stayOpen = std::make_unique<QEventLoopLocker>();
}

bool RpcBackend::engineThere(const QString &action) {
    if (m_state != Engine::Stopped && !(m_state == Engine::Error && m_pid <= 0))
        return true;
    finish(action, false, tr("The engine isn't running"));
    return false;
}

QString RpcBackend::failure(const RpcReply &reply) const {
    switch (reply.kind) {
    case RpcReply::Unreachable:
        return m_pid > 0 ? tr("The engine isn't answering") : tr("The engine isn't running");
    case RpcReply::Refused:
        return tr("The engine refused: %1").arg(plain(reply.message));
    default:
        return tr("The engine didn't answer in time. It may still do this");
    }
}

// Nothing is started on an engine that isn't known to keep to the VPN. Pausing,
// stopping and removing never ask.
void RpcBackend::refuseUntied(const QString &action) {
    finish(action, false, m_tie == Probe::Tie::Exposed
               ? tr("This engine isn't tied to the VPN. Stop it first")
               : tr("Echo can't tell yet whether the engine is tied to the VPN, so nothing was started"));
}

void RpcBackend::sayItWaits(const QString &name) {
    finish("add", false, m_tie == Probe::Tie::Exposed
               ? tr("%1 waits: this engine isn't tied to the VPN").arg(name)
               : tr("%1 waits until Echo can tell that the engine is tied to the VPN").arg(name));
}

void RpcBackend::simple(const QString &action, const QString &method, const QJsonObject &params, const QString &done) {
    withSocket([this, action, method, params, done] {
        rpc(method, params, m_options.actionTimeoutMs, [this, action, done](const RpcReply &reply) {
            finish(action, reply.ok(), reply.ok() ? done : failure(reply));
        });
    });
}

// A torrent the helper has in hand is taken from it first, and the stop sent
// only once it can no longer be writing to its files or about to start it.
void RpcBackend::pause(const QString &hash) {
    if (notAddedYet("pause", hash) || !engineThere("pause"))
        return;
    const auto stop = [this, hash] {
        readQueue();
        simple("pause", "torrent_stop", {{"ids", one(hash)}}, tr("Paused %1").arg(plain(m_known.value(hash).name)));
    };
    const Prepare::Store store = m_store;
    OffThread::run(this, [store, hash] {
        const Prepare::State state = store.read();
        bool held = state.find(hash);
        for (const Prepare::Lost &lost : state.drives)
            held = held || lost.resume.contains(hash);
        if (held)
            store.cancel({hash});
        return held;
    }, [stop](bool) { stop(); });
}

void RpcBackend::resume(const QString &hash) {
    if (notAddedYet("resume", hash) || !engineThere("resume"))
        return;
    checkDrive([this, hash] {
        if (onMissingDrive(m_known.value(hash).folder))
            return finish("resume", false, driveProblem());
        if (const QString busy = ejectingProblem(); !busy.isEmpty())
            return finish("resume", false, busy);
        ifTied([this, hash] {
            const QString name = plain(m_known.value(hash).name);
            if (queued(hash))
                return finish("resume", true, tr("%1 is already being prepared").arg(name));
            if (!mustQueue(hash))
                return simple("resume", "torrent_start", {{"ids", one(hash)}}, tr("Resumed %1").arg(name));
            m_store.update([&](Prepare::State &state) { state.add(hash); });
            readQueue();
            startKeeper([this, name] { finish("resume", true, tr("Resumed %1").arg(name)); });
        }, [this] { refuseUntied("resume"); });
    });
}

void RpcBackend::pauseAll() {
    if (!engineThere("pauseAll"))
        return;
    const Prepare::Store store = m_store;
    OffThread::run(this, [store] {
        const Prepare::State state = store.read();
        QStringList held;
        for (const Prepare::Job &job : state.jobs)
            held << job.hash;
        for (const Prepare::Lost &lost : state.drives)
            held << lost.resume;
        if (!held.isEmpty())
            store.cancel(held);
        return true;
    }, [this](bool) {
        readQueue();
        simple("pauseAll", "torrent_stop", {}, tr("Paused every torrent"));
    });
}

void RpcBackend::resumeAll() {
    if (!engineThere("resumeAll"))
        return;
    checkDrive([this] {
        if (!driveUsable())
            return finish("resumeAll", false, driveProblem());
        if (const QString busy = ejectingProblem(); !busy.isEmpty())
            return finish("resumeAll", false, busy);
        ifTied([this] {
            // Those being prepared are left to it; those that must be go to it.
            QStringList start, queue;
            bool held = false;
            for (auto it = m_known.constBegin(); it != m_known.constEnd(); ++it) {
                if (queued(it.key()))
                    held = true;
                else if (m_queue.find(it.key()) || (it->status == 0 && mustQueue(it.key())))
                    queue << it.key();
                else if (it->status == 0)
                    start << it.key();
            }
            if (!held && queue.isEmpty())
                return simple("resumeAll", "torrent_start", {}, tr("Resumed every torrent"));
            const auto rest = [this, start] {
                // Never with an empty list, which the engine takes as all.
                if (start.isEmpty())
                    return finish("resumeAll", true, tr("Resumed every torrent"));
                simple("resumeAll", "torrent_start", {{"ids", QJsonArray::fromStringList(start)}},
                       tr("Resumed every torrent"));
            };
            if (queue.isEmpty())
                return rest();
            m_store.update([&](Prepare::State &state) {
                for (const QString &hash : queue)
                    state.add(hash);
            });
            readQueue();
            startKeeper(rest);
        }, [this] { refuseUntied("resumeAll"); });
    });
}

void RpcBackend::verify(const QString &hash) {
    if (notAddedYet("verify", hash) || !engineThere("verify"))
        return;
    checkDrive([this, hash] {
        if (onMissingDrive(m_known.value(hash).folder))
            return finish("verify", false, driveProblem());
        if (const QString busy = ejectingProblem(); !busy.isEmpty())
            return finish("verify", false, busy);
        if (queued(hash))
            return finish("verify", false, tr("%1 is being prepared").arg(plain(m_known.value(hash).name)));
        simple("verify", "torrent_verify", {{"ids", one(hash)}},
               tr("Checking %1").arg(plain(m_known.value(hash).name)));
    });
}

void RpcBackend::setAltSpeed(bool on) {
    if (!engineThere("altSpeed"))
        return;
    withSocket([this, on] {
        rpc("session_set", {{"alt_speed_enabled", on}}, m_options.actionTimeoutMs, [this, on](const RpcReply &reply) {
            if (reply.ok()) {
                m_altSpeed = on;
                publishEngine();
            }
            finish("altSpeed", reply.ok(),
                   !reply.ok() ? failure(reply) : on ? tr("Slow speed limits on") : tr("Slow speed limits off"));
        });
    });
}

// ---- Adding ----------------------------------------------------------------

void RpcBackend::addMagnet(const QString &magnet) {
    const QString hash = TorrentFile::hashOfMagnet(magnet);
    // In a magnet's name "+" is a space; a real plus arrives as %2B.
    QString name = plain(QUrl::fromPercentEncoding(
        QUrlQuery{QUrl(magnet)}.queryItemValue("dn", QUrl::FullyEncoded).replace('+', ' ').toUtf8()));
    if (name.isEmpty())
        name = hash.isEmpty() ? plain(magnet).left(60) : hash;
    open({{}, hash, name, {{"filename", magnet}}});
}

void RpcBackend::addFile(const QUrl &file) {
    const QString path = file.toLocalFile();
    // Read at once: a browser's temporary file may not be there later.
    OffThread::run(this, [path] {
        constexpr qint64 limit = 32 * 1024 * 1024;
        // It may be in the download folder: a pipe there is not waited on, and
        // only so much is read.
        QByteArray data;
        const bool read = SafeFile::read(path, limit + 1, &data, true);
        return std::make_pair(read, data.size() > limit ? QByteArray() : data);
    }, [this, path](const std::pair<bool, QByteArray> &read) {
        const QString name = plain(QFileInfo(path).fileName());
        const QString hash = TorrentFile::hashOfMetainfo(read.second);
        if (!read.first)
            return finish("add", false, tr("Can't read %1").arg(name));
        if (hash.isEmpty())
            return finish("add", false, tr("%1 isn't a torrent file Echo can read").arg(name));
        open({{}, hash, name, {{"metainfo", QString::fromLatin1(read.second.toBase64())}}});
    });
}

void RpcBackend::open(Pending torrent) {
    torrent.key = torrent.hash.isEmpty() ? "pending-" + QString::number(++m_pendingNumber) : torrent.hash;
    const bool ready = m_state == Engine::Ready && m_mayStart;
    loadPending();
    // One the engine refused is tried again when opened again.
    if (const qsizetype at = pendingIndex(torrent.key); at >= 0 && !m_pending[at].error.isEmpty())
        m_pending.removeAt(at);
    else if (at >= 0 || (!ready && listed(torrent.hash)))
        return finish("add", false, tr("That torrent is already in the list"));
    // Sent now only if nobody else is sending; if so it waits its turn.
    if (ready && !m_sendClaim)
        m_sendClaim = m_options.configDir.isEmpty() ? std::make_shared<int>() : PendingList::claim(m_options.configDir);
    const bool now = ready && m_sendClaim;
    torrent.held = !now;
    torrent.sending = now;
    m_pending << torrent;
    if (!m_options.commandLine && !m_options.configDir.isEmpty())
        PendingList::update(m_options.configDir, [kept = entry(torrent)](QList<PendingList::Entry> &list) {
            list.removeIf([&kept](const PendingList::Entry &e) { return e.id() == kept.id(); });
            list << kept;
        });
    if (now)
        return add(torrent);
    publishTorrents();
    // With the engine down the list already says what it is waiting for.
    if (m_state == Engine::Ready && !m_mayStart)
        sayItWaits(torrent.name);
}

qsizetype RpcBackend::pendingIndex(const QString &key) const {
    for (qsizetype i = 0; i < m_pending.size(); ++i)
        if (m_pending[i].key == key)
            return i;
    return -1;
}

bool RpcBackend::listed(const QString &hash) const {
    return m_known.contains(hash);
}

void RpcBackend::hold(const Pending &torrent) {
    const qsizetype at = pendingIndex(torrent.key);
    if (at < 0)
        return;
    m_pending[at].sending = false;
    m_pending[at].held = true;
    publishTorrents();
    sent();
    // It never left, so a removal asked for meanwhile has nothing to wait for.
    if (m_toRemove.contains(torrent.key))
        remove(torrent.key, m_toRemove.take(torrent.key));
}

void RpcBackend::added(const Pending &torrent, bool ok, const QString &message, const QString &engineHash) {
    const qsizetype at = pendingIndex(torrent.key);
    if (at >= 0) {
        // With no window to tell, a refusal is kept and shown in the list.
        const bool keep = !ok && m_courier;
        if (keep)
            m_pending[at].error = message;
        Pending taken = m_pending[at];
        if (taken.hash.isEmpty() && engineHash.size() == 40) {
            taken.hash = engineHash;
            m_sentAs.insert(taken.key, engineHash);
        }
        if (ok)
            arriving(taken);
        const Pending done = m_pending[at];
        if (!keep)
            m_pending.removeAt(at);
        else
            m_pending[at].sending = false;
        if (!m_options.commandLine && !m_options.configDir.isEmpty())
            PendingList::update(m_options.configDir, [&done, keep](QList<PendingList::Entry> &list) {
                for (qsizetype i = list.size() - 1; i >= 0; --i) {
                    if (list[i].id() != entry(done).id())
                        continue;
                    if (keep)
                        list[i].error = done.error;
                    else
                        list.removeAt(i);
                }
            });
        // One that was taken keeps its row until the list shows the real one,
        // rather than blinking out of it.
        if (!ok)
            publishTorrents();
    }
    finish("add", ok, message);
    sent();
    if (!m_toRemove.contains(torrent.key))
        return;
    const bool trash = m_toRemove.take(torrent.key);
    if (ok) {
        // Taken: now it can be removed from the engine.
        const QString hash = m_sentAs.value(torrent.key, torrent.hash);
        if (hash.isEmpty())
            return finish("remove", false, tr("It can be removed once it shows in the list"));
        return remove(hash, trash);
    }
    // Refused, so only what was kept of it is left to forget.
    if (pendingIndex(torrent.key) >= 0)
        return remove(torrent.key, trash);
    finish("remove", true, tr("Removed %1").arg(torrent.name));
}

void RpcBackend::retryRemovals() {
    const QStringList wanted = m_toRemove.keys();
    for (const QString &key : wanted) {
        const qsizetype at = pendingIndex(key);
        if (at >= 0 ? !m_pending[at].sending : listed(key)) {
            remove(key, m_toRemove.take(key));
        } else if (at < 0 && key.startsWith("pending-")) {
            // The helper sent it, and there is no telling which one it became.
            m_toRemove.remove(key);
            finish("remove", false, tr("It can be removed once it shows in the list"));
        }
    }
}

bool RpcBackend::notAddedYet(const QString &action, const QString &hash) {
    if (pendingIndex(hash) < 0 || listed(hash))
        return false;
    finish(action, false, tr("It hasn't been added yet"));
    return true;
}

void RpcBackend::add(const Pending &torrent) {
    checkDrive([this, torrent] {
        const QString shut = m_options.notAllowed(m_options.downloadDir);
        if (!shut.isEmpty()) {
            // One already waiting goes on waiting for the installer.
            if (torrent.held)
                return hold(torrent);
            return added(torrent, false, shut);
        }
        if (const QString busy = ejectingProblem(); !busy.isEmpty()) {
            if (torrent.held)
                return hold(torrent);
            return added(torrent, false, busy);
        }
        if (!driveUsable()) {
            // One already waiting goes on waiting for the drive.
            if (torrent.held)
                return hold(torrent);
            return added(torrent, false, driveProblem());
        }
        const QString hash = torrent.hash;
        const QString name = torrent.name;
        QJsonObject request = torrent.params;
        request.insert("download_dir", m_options.downloadDir);
        // On a drive without sparse files the helper fills it before it runs.
        // A .torrent is added paused. A magnet must run to learn what it
        // holds, so it does that in a folder where writing costs nothing.
        const bool fill = m_drive.fill;
        if (fill && request.contains("metainfo"))
            request.insert("paused", true);
        else if (fill && !hash.isEmpty()) {
            QDir().mkpath(m_options.stagingDir());
            request.insert("download_dir", m_options.stagingDir());
        }

        // Nothing that could have added it was sent, so it can safely wait.
        const auto notSent = [](const RpcReply &reply) {
            return reply.kind == RpcReply::Unreachable || reply.kind == RpcReply::Timeout
                || reply.kind == RpcReply::Broken;
        };
        // Reads the list for the torrent; tells whether the daemon answered and
        // whether it has it.
        const auto present = [this, hash](std::function<void(const RpcReply &, bool)> then) {
            rpc("torrent_get", {{"ids", one(hash)}, {"fields", QJsonArray{"hash_string"}}}, m_options.actionTimeoutMs,
                [then = std::move(then)](const RpcReply &reply) {
                    then(reply, !reply.result.value("torrents").toArray().isEmpty());
                });
        };
        const auto transmit = [this, torrent, hash, name, request, present, fill] {
            // Queued first: closing the window just after must not leave it
            // paused for ever.
            const bool queuedNow = fill && !hash.isEmpty() && !m_store.read().find(hash);
            if (queuedNow)
                m_store.update([&](Prepare::State &state) { state.add(hash); });
            readQueue();
            const auto unqueue = [this, hash, queuedNow] {
                if (queuedNow)
                    m_store.update([&](Prepare::State &state) { state.remove(hash); });
                readQueue();
            };
            rpc("torrent_add", request, m_options.actionTimeoutMs,
                [this, torrent, hash, name, present, fill, unqueue](const RpcReply &reply) {
                    if (fill && reply.ok()) {
                        const QJsonObject taken = reply.result.value("torrent_added").toObject();
                        // A link whose hash couldn't be read is queued now.
                        if (hash.isEmpty() && !taken.isEmpty()) {
                            const QString given = taken.value("hash_string").toString().toLower();
                            m_store.update([&](Prepare::State &state) { state.add(given); });
                        } else if (reply.result.contains("torrent_duplicate")) {
                            unqueue();
                        }
                        startKeeper();
                    }
                    if (reply.ok()) {
                        // An earlier run may have sent it just before closing.
                        if (reply.result.contains("torrent_duplicate"))
                            return added(torrent, torrent.restored, torrent.restored
                                             ? tr("Added %1").arg(name)
                                             : tr("That torrent is already in the list"));
                        const QJsonObject taken = reply.result.value("torrent_added").toObject();
                        const QString given = plain(taken.value("name").toString());
                        return added(torrent, true, tr("Added %1").arg(given.isEmpty() ? name : given),
                                     taken.value("hash_string").toString().toLower());
                    }
                    if (reply.kind == RpcReply::Unreachable) {
                        unqueue();
                        return hold(torrent);
                    }
                    if (!reply.uncertain() || hash.isEmpty()) {
                        unqueue();
                        return added(torrent, false, failure(reply));
                    }
                    // It may have been taken: the queue keeps it, and drops it
                    // after a minute if it never appears.
                    if (fill)
                        startKeeper();
                    present([this, torrent, name](const RpcReply &check, bool found) {
                        if (check.ok() && found)
                            return added(torrent, true, tr("Added %1").arg(name));
                        if (check.ok())
                            return added(torrent, false, tr("The engine didn't add it"));
                        added(torrent, false, tr("The engine didn't answer. It may still add the torrent, so look at the list before trying again"));
                    });
                });
        };
        // Judged at the last moment before it leaves.
        const auto send = [this, torrent, name, transmit] {
            ifTied(transmit, [this, torrent, name] {
                hold(torrent);
                if (!torrent.held) // said once, not at every retry
                    sayItWaits(name);
            });
        };
        withSocket([this, torrent, hash, present, send, notSent] {
            if (hash.isEmpty())
                return send();
            present([this, torrent, send, notSent](const RpcReply &check, bool found) {
                if (notSent(check))
                    return hold(torrent);
                if (!check.ok())
                    return added(torrent, false, failure(check));
                if (found)
                    return added(torrent, torrent.restored, torrent.restored
                                     ? tr("Added %1").arg(torrent.name)
                                     : tr("That torrent is already in the list"));
                send();
            });
        });
    });
}

// ---- Waiting for the daemon to show a change --------------------------------

void RpcBackend::waitFor(const QString &hash, const QStringList &fields,
                         std::function<bool(const QJsonObject &)> test,
                         std::function<void(bool, bool, const QJsonObject &)> done, int deadlineMs) {
    auto wait = std::make_shared<Wait>();
    wait->hash = hash;
    wait->fields = fields;
    wait->test = std::move(test);
    wait->done = std::move(done);
    wait->deadlineMs = deadlineMs;
    wait->elapsed.start();
    waitStep(wait);
}

void RpcBackend::waitStep(const std::shared_ptr<Wait> &wait) {
    rpc("torrent_get", {{"ids", one(wait->hash)}, {"fields", QJsonArray::fromStringList(wait->fields)}},
        m_options.actionTimeoutMs, [this, wait](const RpcReply &reply) {
            const bool late = wait->elapsed.elapsed() >= wait->deadlineMs;
            if (reply.ok()) {
                const QJsonObject torrent = reply.result.value("torrents").toArray().at(0).toObject();
                if (torrent.isEmpty())
                    return wait->done(false, true, {});
                if (wait->test(torrent))
                    return wait->done(true, true, torrent);
                if (late)
                    return wait->done(false, true, torrent);
            } else if (late) {
                return wait->done(false, false, {});
            }
            QTimer::singleShot(200, this, [this, wait] { waitStep(wait); });
        });
}

// ---- Removing ---------------------------------------------------------------

void RpcBackend::remove(const QString &wanted, bool trash) {
    // A stand-in key whose torrent the engine has since taken.
    const QString hash = m_sentAs.value(wanted, wanted);
    m_announce.remove(hash);
    // One still waiting is only forgotten: there are no files yet.
    if (const qsizetype at = pendingIndex(hash); at >= 0 && !listed(hash)) {
        const auto claim = m_sendClaim || m_options.configDir.isEmpty() ? m_sendClaim
                                                                        : PendingList::claim(m_options.configDir);
        // On its way, here or in the helper: removed as soon as that is over.
        if (m_pending[at].sending || (!claim && !m_options.configDir.isEmpty())) {
            if (m_toRemove.contains(hash))
                return finish("remove", false, tr("Something is already being done with this torrent"));
            m_toRemove.insert(hash, trash);
            return;
        }
        // Read now that nobody else can send: the helper may just have. Then
        // it is the engine's, and is removed from there, files and all.
        loadPending();
        m_announce.remove(hash); // going, so nothing to say about it
        if (const qsizetype still = pendingIndex(hash); still >= 0) {
            const Pending gone = m_pending.takeAt(still);
            if (!m_options.configDir.isEmpty())
                PendingList::update(m_options.configDir, [&gone](QList<PendingList::Entry> &list) {
                    list.removeIf([&gone](const PendingList::Entry &e) { return e.id() == entry(gone).id(); });
                });
            publishTorrents();
            return finish("remove", true, tr("Removed %1").arg(gone.name));
        }
    }
    if (!engineThere("remove"))
        return;
    if (m_busy.contains(hash))
        return finish("remove", false, tr("Something is already being done with this torrent"));
    setBusy(hash, true);
    const auto lock = std::make_shared<std::shared_ptr<void>>();
    const Done done = [this, hash, lock](bool ok, const QString &message) {
        lock->reset();
        setBusy(hash, false);
        if (ok && m_arriving.remove(hash))
            publishTorrents();
        readQueue();
        finish("remove", ok, message);
    };
    // Before anything is deleted, the helper is made to let go of it.
    const Prepare::Store store = m_store;
    OffThread::run(this, [store, hash, configDir = m_options.configDir] {
        store.cancel({hash});
        return Names::hold(configDir, true);
    }, [this, hash, trash, done, lock](const std::shared_ptr<void> &held) {
    *lock = held;
    withSocket([this, hash, trash, done] {
        // The list as it is now: a remove that got no answer earlier may have
        // happened, and trashing needs to know who else uses the files.
        rpc("torrent_get", {{"fields", QJsonArray::fromStringList(wholeFields)}}, m_options.actionTimeoutMs,
            [this, hash, trash, done](const RpcReply &reply) {
                if (!reply.ok())
                    return done(false, tr("The engine isn't answering, so nothing was removed"));
                const QJsonArray all = reply.result.value("torrents").toArray();
                const QJsonObject torrent = find(all, hash);
                if (torrent.isEmpty())
                    return done(false, tr("That torrent isn't in the list"));
                if (torrent.value("download_dir").toString() == m_options.stagingDir())
                    return removeStaged(hash, torrent, done);
                const bool downloaded = torrent.value("downloaded_ever").toInteger() > 0;
                if (trash && downloaded)
                    return trashFiles(hash, torrent, all, done);
                // Whatever has these names was there before: only the entry
                // goes.
                const QString shown = plain(torrent.value("name").toString());
                const bool none = !downloaded
                    && torrent.value("have_valid").toInteger() + torrent.value("have_unchecked").toInteger() == 0;
                const QString folder = torrent.value("download_dir").toString();
                const QStringList files = fileNames(torrent);
                const qint64 addedAt = torrent.value("added_date").toInteger();
                removeKeepingFiles(hash, shown, [this, hash, trash, downloaded, none, folder, files, addedAt, shown, done](
                                                    bool removed, const QString &message) {
                    const QString said = !removed || !trash || downloaded ? message
                        : none ? tr("Removed %1. It never downloaded anything, so no files were touched").arg(shown)
                               : tr("Removed %1. Its files were there before Echo, so they were kept").arg(shown);
                    if (!removed || onMissingDrive(folder))
                        return done(removed, said);
                    // The user's own names go back first; then what the helper
                    // made blank for it is cleared away.
                    const auto tidy = [this, hash, trash, downloaded, shown, said, done] {
                        if (trash && !downloaded)
                            return trashFilled(hash, shown, said, done);
                        done(true, said);
                    };
                    if (!none)
                        return tidy();
                    const Prepare::Store store = m_store;
                    const RpcOptions options = m_options;
                    OffThread::run(this, [options, folder, files, addedAt, store] {
                        if (options.ownFolder(folder))
                            restoreNames(options.ownRoots(), folder, files, addedAt, store.read().made);
                        return true;
                    }, [tidy](bool) { tidy(); });
                });
            });
    });
    });
}

// One still in the staging folder: whatever is there under its names is the
// engine's own, a few pieces at most.
void RpcBackend::removeStaged(const QString &hash, const QJsonObject &torrent, const Done &done) {
    const QString folder = m_options.stagingDir();
    const QStringList files = fileNames(torrent);
    removeKeepingFiles(hash, plain(torrent.value("name").toString()),
                       [this, folder, files, done](bool removed, const QString &message) {
        if (!removed)
            return done(false, message);
        OffThread::run(this, [folder, files] {
            // The engine makes what is in there, links to the user's folders
            // included: nothing whose real folder is outside it is touched.
            SafeFile::removeBelow(folder, files);
            return true;
        }, [done, message](bool) { done(true, message); });
    });
}

// A torrent that never downloaded anything leaves the user's files alone, but
// the blank ones the helper made for it are Echo's to clear away.
void RpcBackend::trashFilled(const QString &hash, const QString &name, const QString &nothing, const Done &done) {
    const Prepare::Store store = m_store;
    const Trash::Mover mover = m_options.moveToTrash;
    const QStringList roots = m_options.ownRoots();
    OffThread::run(this, [store, hash, mover, roots] {
        const Prepare::State state = store.read();
        QStringList gone;
        bool all = true, moved = false;
        for (auto it = state.made.begin(); it != state.made.end(); ++it) {
            if (it.value() != hash)
                continue;
            const QFileInfo part(it.key());
            QString trashed;
            if (!part.exists() && !part.isSymLink())
                gone << it.key();
            else if (part.isFile() && !part.isSymLink() && Trash::move(it.key(), roots, mover, &trashed)) {
                gone << it.key();
                moved = true;
            } else
                all = false;
        }
        if (!gone.isEmpty())
            store.update([&](Prepare::State &s) {
                for (const QString &path : std::as_const(gone))
                    s.made.remove(path);
            });
        return std::make_pair(moved, all);
    }, [name, nothing, done](const std::pair<bool, bool> &result) {
        if (!result.second)
            return done(true, tr("Removed %1. Some of its blank files couldn't be moved to the trash").arg(name));
        done(true, result.first ? tr("Removed %1 and moved its files to the trash").arg(name) : nothing);
    });
}

void RpcBackend::removeKeepingFiles(const QString &hash, const QString &name, const Done &done) {
    rpc("torrent_remove", {{"ids", one(hash)}, {"delete_local_data", false}}, m_options.actionTimeoutMs,
        [this, hash, name, done](const RpcReply &reply) {
            if (reply.ok())
                return done(true, tr("Removed %1").arg(name));
            if (!reply.uncertain())
                return done(false, failure(reply));
            waitFor(hash, {"hash_string"}, [](const QJsonObject &) { return false; },
                    [name, done](bool, bool answered, const QJsonObject &torrent) {
                        if (answered && torrent.isEmpty())
                            done(true, tr("Removed %1").arg(name));
                        else if (answered)
                            done(false, tr("The engine didn't remove %1").arg(name));
                        else
                            done(false, tr("The engine didn't answer. It may still remove %1").arg(name));
                    }, m_options.actionTimeoutMs);
        });
}

// Transmission's own "delete data" is permanent, so it is never used: the
// torrent is stopped, its files go to the trash, and only then is it removed.
void RpcBackend::trashFiles(const QString &hash, const QJsonObject &torrent, const QJsonArray &all, const Done &done) {
    const QString name = torrent.value("name").toString();
    const QString folder = torrent.value("download_dir").toString();
    const QStringList files = fileNames(torrent);
    const bool running = torrent.value("status").toInt() != 0;
    const bool hasData = torrent.value("have_valid").toInteger() + torrent.value("have_unchecked").toInteger() > 0;
    checkDrive([this, hash, name, folder, files, running, hasData, all, done] {
        if (onMissingDrive(folder))
            return done(false, driveProblem());
        const RpcOptions options = m_options;
        OffThread::run(this, [options, all, hash, folder, name] {
            // 0 is free to go.
            return !options.ownFolder(folder) ? 1 : Names::sharesFiles(all, hash, folder, name) ? 2 : 0;
        }, [this, hash, name, folder, files, running, hasData, done](int kept) {
            if (kept == 1)
                return done(false, tr("The files are outside Echo's folders, so nothing was removed"));
            if (kept == 2)
                return done(false, tr("Another torrent uses these files, so they were kept"));
            rpc("torrent_stop", {{"ids", one(hash)}}, m_options.actionTimeoutMs,
                [this, hash, name, folder, files, running, hasData, done](const RpcReply &) {
                    waitFor(hash, {"status"}, [](const QJsonObject &t) { return t.value("status").toInt(-1) == 0; },
                        [this, hash, name, folder, files, running, hasData, done](bool stopped, bool, const QJsonObject &) {
                            if (!stopped)
                                return done(false, tr("The torrent didn't stop, so nothing was removed"));
                            const Trash::Mover mover = m_options.moveToTrash;
                            const QStringList roots = m_options.ownRoots();
                            OffThread::run(this, [folder, name, files, mover, hasData, roots] {
                                return Trash::files(folder, name, files, mover, hasData, roots);
                            }, [this, hash, name, folder, files, running, done](const Trash::Result &result) {
                                if (!result.ok) {
                                    // Left stopped if the engine can't be
                                    // vouched for any more.
                                    if (running)
                                        ifTied([this, hash] {
                                            rpc("torrent_start", {{"ids", one(hash)}}, m_options.actionTimeoutMs,
                                                [](const RpcReply &) {});
                                        }, [] {});
                                    return done(false, result.message);
                                }
                                const QString shown = plain(name);
                                removeEmptyFilm(hash, folder, name, files, [this, hash, shown, done] {
                                    removeKeepingFiles(hash, shown, [shown, done](bool removed, const QString &) {
                                        done(removed, removed
                                                 ? tr("Removed %1 and moved its files to the trash").arg(shown)
                                                 : tr("The files are in the trash, but %1 is still in the list")
                                                       .arg(shown));
                                    });
                                });
                            });
                        }, m_options.actionTimeoutMs);
                });
        });
    });
}

// ---- Filing a film -----------------------------------------------------------

// The folder a single film was filed into, once the film is in the trash: only
// one Echo made for this torrent and wrote down (a name alone says nothing),
// directly in the library, and only if nothing at all is left in it.
void RpcBackend::removeEmptyFilm(const QString &hash, const QString &folder, const QString &name,
                                 const QStringList &files, std::function<void()> then) {
    if (files != QStringList{name})
        return then();
    const RpcOptions options = m_options;
    OffThread::run(this, [options, hash, folder] {
        const QString film = QDir::cleanPath(folder), library = QDir::cleanPath(options.moviesDir);
        const QString leaf = QFileInfo(film).fileName();
        if (QFileInfo(film).path() != library)
            return false;
        // Never the download folder or a drive, under any spelling of it.
        for (const QString &kept : {options.downloadDir, options.downloadMount, options.moviesMount})
            if (!kept.isEmpty()
                && (QDir::cleanPath(kept) + "/").startsWith(film + "/", Qt::CaseInsensitive))
                return false;
        const Names::Store store(options.configDir);
        if (store.read().made.value(hash) != leaf)
            return false;
        const SafeFile::Folder parent = SafeFile::openInside(library, options.ownRoots());
        // rmdir takes neither a folder with anything in it nor a link.
        const bool gone = parent && ::unlinkat(parent.fd(), QFile::encodeName(leaf).constData(), AT_REMOVEDIR) == 0;
        store.update([&hash](Names::State &s) { s.made.remove(hash); });
        return gone;
    }, [then = std::move(then)](bool) { then(); });
}

void RpcBackend::moveFinished(const std::shared_ptr<Move> &move, bool ok, const QString &message) {
    if (!ok && move->claimed) {
        move->claimed = false;
        // Only if still empty: rmdir takes nothing with it.
        OffThread::run(this, [target = move->target, roots = m_options.ownRoots()] {
            const SafeFile::Folder library = SafeFile::openInside(QFileInfo(target).path(), roots);
            return library
                && ::unlinkat(library.fd(), QFile::encodeName(QFileInfo(target).fileName()).constData(),
                              AT_REMOVEDIR) == 0;
        },
                       [this, move, message](bool) { moveFinished(move, false, message); });
        return;
    }
    // Written down, so that trashing it later may take the folder with it.
    if (ok && move->single)
        Names::Store(m_options.configDir).update([&move](Names::State &s) {
            s.made.insert(move->hash, move->folderName);
        });
    setBusy(move->hash, false);
    m_videos.remove(move->hash);
    emit movieMoved(move->hash, ok, ok ? move->target : QString(), message);
    finish("move", ok, message);
}

void RpcBackend::moveMovie(const QString &hash, const QString &folderName) {
    auto move = std::make_shared<Move>();
    move->hash = hash;
    move->folderName = folderName;
    move->target = m_options.moviesDir + "/" + folderName;
    const auto fail = [this, hash](const QString &message) {
        emit movieMoved(hash, false, {}, message);
        finish("move", false, message);
    };
    if (m_options.filmsOff)
        return fail(tr("Films are switched off in Settings"));
    if (m_state == Engine::Stopped || (m_state == Engine::Error && m_pid <= 0))
        return fail(tr("The engine isn't running"));
    if (m_busy.contains(hash))
        return fail(tr("Something is already being done with this torrent"));
    if (!MovieNames::validFolderName(folderName))
        return fail(tr("That folder name can't be used"));
    if (const QString shut = m_options.notAllowed(m_options.moviesDir); !shut.isEmpty())
        return fail(shut);
    move->job = Update::holdForJob(m_options.configDir);
    if (!move->job)
        return fail(tr("Echo is updating the engine"));
    move->lock = Names::hold(m_options.configDir, false);
    if (!move->lock)
        return fail(tr("Echo is busy with the drive, so try again shortly"));
    setBusy(hash, true);

    withSocket([this, move] {
        rpc("torrent_get", {{"fields", QJsonArray::fromStringList(wholeFields)}}, m_options.actionTimeoutMs,
            [this, move](const RpcReply &reply) {
                if (!reply.ok())
                    return moveFinished(move, false, tr("The engine isn't answering, so nothing was moved"));
                const QJsonArray all = reply.result.value("torrents").toArray();
                const QJsonObject t = find(all, move->hash);
                if (t.isEmpty())
                    return moveFinished(move, false, tr("That torrent isn't in the list"));
                const int status = t.value("status").toInt();
                if (status == 1 || status == 2 || t.value("left_until_done").toInteger(1) != 0
                    || t.value("size_when_done").toInteger() <= 0
                    || t.value("metadata_percent_complete").toDouble() < 1)
                    return moveFinished(move, false, tr("The download isn't finished yet"));
                move->running = status != 0;
                move->name = t.value("name").toString();
                move->source = QDir::cleanPath(t.value("download_dir").toString());
                move->files = fileNames(t);
                checkDrive([this, move, all] {
                    if (!driveUsable())
                        return moveFinished(move, false, driveProblem());
                    const RpcOptions options = m_options;
                    // Every check on the drive, before anything is asked of the
                    // daemon: it would overwrite, or record a name it never used.
                    OffThread::run(this, [options, all, plan = *move]() mutable {
                        const QString &library = options.moviesDir;
                        const auto refuse = [&plan](const QString &why) { return std::make_pair(plan, why); };
                        if (!options.ownFolder(plan.source))
                            return refuse(tr("The files are outside Echo's folders, so nothing was moved"));
                        if (Names::sharesFiles(all, plan.hash, plan.source, plan.name))
                            return refuse(tr("Another torrent uses these files, so they weren't moved"));
                        if (!options.moviesMount.isEmpty() && !Probe::mountPoints().contains(options.moviesMount))
                            return refuse(tr("The film library's drive isn't connected"));
                        if (!Trash::safeRelative(plan.name) || plan.name.contains('/') || plan.files.isEmpty())
                            return refuse(tr("The torrent's files can't be moved safely"));
                        plan.single = plan.files.size() == 1 && plan.files.first() == plan.name;
                        for (const QString &file : std::as_const(plan.files)) {
                            if (!Trash::safeRelative(file) || (!plan.single && !file.startsWith(plan.name + "/")))
                                return refuse(tr("The torrent's files can't be moved safely"));
                            if (QFileInfo::exists(plan.source + "/" + file))
                                plan.present << file;
                        }
                        if (plan.present.isEmpty())
                            return refuse(tr("The files aren't where the torrent says, so nothing was moved"));
                        if (plan.source == library || plan.source.startsWith(library + "/"))
                            return refuse(tr("It's already in the film library"));
                        const QString top = plan.source + "/" + plan.name;
                        if (library.compare(top, Qt::CaseInsensitive) == 0
                            || library.startsWith(top + "/", Qt::CaseInsensitive))
                            return refuse(tr("The film library is inside this torrent's folder, so nothing was moved"));
                        if (deviceOf(top) != deviceOf(library))
                            return refuse(tr("The film library is on another drive, so nothing was moved"));
                        if (!MovieNames::collision(entries(library), plan.folderName).isEmpty())
                            return refuse(tr("A folder with this name is already there"));
                        plan.location = plan.single ? plan.target : library;
                        if (!plan.single && plan.folderName != plan.name) {
                            QStringList others = entries(plan.source);
                            others.removeAll(plan.name);
                            if (!MovieNames::collision(others, plan.folderName).isEmpty())
                                return refuse(tr("The download folder already has something with this name"));
                        }
                        if (!plan.single) {
                            QDirIterator walk(plan.source + "/" + plan.name, QDir::Files | QDir::Hidden,
                                              QDirIterator::Subdirectories);
                            while (walk.hasNext()) {
                                const QString relative = walk.next().mid(plan.source.size() + 1);
                                plan.leftovers = plan.leftovers || !plan.files.contains(relative);
                            }
                        }
                        return refuse({});
                    }, [this, move](const std::pair<Move, QString> &result) {
                        *move = result.first;
                        if (!result.second.isEmpty())
                            return moveFinished(move, false, result.second);
                        if (move->single || move->name == move->folderName)
                            return moveRelocate(move);
                        // A change of case alone needs a name in between.
                        const bool caseOnly = move->name.compare(move->folderName, Qt::CaseInsensitive) == 0;
                        moveRename(move, move->name, caseOnly ? move->name + ".echo-torrent-rename" : move->folderName);
                    });
                });
            });
    });
}

void RpcBackend::moveRename(const std::shared_ptr<Move> &move, const QString &from, const QString &to) {
    rpc("torrent_rename_path", {{"ids", one(move->hash)}, {"path", from}, {"name", to}}, m_options.actionTimeoutMs,
        [this, move, from, to](const RpcReply &reply) {
            if (reply.kind == RpcReply::Refused || reply.kind == RpcReply::Unreachable)
                return moveFinished(move, false, tr("Nothing was moved: %1").arg(failure(reply)));
            waitFor(move->hash, {"name"}, [to](const QJsonObject &t) { return t.value("name").toString() == to; },
                [this, move, from, to](bool renamed, bool answered, const QJsonObject &) {
                    if (!renamed)
                        return moveFinished(move, false, answered
                                                ? tr("The folder couldn't be renamed, so nothing was moved")
                                                : tr("The engine didn't answer. It may still rename the folder; nothing was moved"));
                    const QString source = move->source;
                    OffThread::run(this, [source, from, to] {
                        // The daemon records a new name even if the disk refused it.
                        const QStringList now = entries(source);
                        return now.contains(to) && !now.contains(from);
                    }, [this, move, from, to](bool onDisk) {
                        if (!onDisk) {
                            // Put the recorded name back to match the disk.
                            return rpc("torrent_rename_path", {{"ids", one(move->hash)}, {"path", to}, {"name", from}},
                                       m_options.actionTimeoutMs, [this, move](const RpcReply &) {
                                           moveFinished(move, false, tr("The folder couldn't be renamed, so nothing was moved"));
                                       });
                        }
                        for (QStringList *list : {&move->files, &move->present})
                            for (QString &file : *list)
                                file = to + file.mid(from.size());
                        move->name = to;
                        move->renamed = true;
                        if (to != move->folderName)
                            return moveRename(move, to, move->folderName);
                        moveRelocate(move);
                    });
                }, m_options.actionTimeoutMs);
        });
}

void RpcBackend::moveRelocate(const std::shared_ptr<Move> &move) {
    // Where the files are if this second step doesn't happen.
    const auto stayed = [move](const QString &why) {
        return move->renamed
            ? tr("The folder was renamed to %1 but couldn't be moved, so it is still in %2. %3")
                  .arg(move->name, move->source, why).trimmed()
            : tr("It couldn't be moved and is still in %1. %2").arg(move->source, why).trimmed();
    };
    const RpcOptions options = m_options;
    const QString target = move->target;
    // Looked at once more, then made: mkdir fails if anything is there, so
    // what turns up from now on can't be written over.
    OffThread::run(this, [options, target] {
        if (!options.moviesMount.isEmpty() && !Probe::mountPoints().contains(options.moviesMount))
            return tr("The film library's drive isn't connected");
        const QFileInfo film(target);
        const QString taken = tr("A folder with this name is already there");
        if (!MovieNames::collision(entries(film.path()), film.fileName()).isEmpty())
            return taken;
        QDir().mkpath(film.path());
        const SafeFile::Folder library = SafeFile::openInside(film.path(), options.ownRoots());
        if (!library || ::mkdirat(library.fd(), QFile::encodeName(film.fileName()).constData(), 0777) != 0)
            return library && errno == EEXIST ? taken : tr("The film's folder couldn't be made");
        return QString();
    }, [this, move, stayed](const QString &problem) {
        if (!problem.isEmpty())
            return moveFinished(move, false, stayed(problem));
        move->claimed = true;
        rpc("torrent_set_location", {{"ids", one(move->hash)}, {"location", move->location}, {"move", true}},
            m_options.actionTimeoutMs, [this, move, stayed](const RpcReply &reply) {
                if (reply.kind == RpcReply::Refused || reply.kind == RpcReply::Unreachable)
                    return moveFinished(move, false, stayed(failure(reply)));
                const QString location = move->location;
                waitFor(move->hash, {"download_dir", "error", "error_string"},
                    [location](const QJsonObject &t) {
                        return t.value("download_dir").toString() == location || t.value("error").toInt() == 3;
                    },
                    [this, move, stayed, location](bool met, bool answered, const QJsonObject &t) {
                        if (!answered) {
                            move->claimed = false; // it may yet be moved into
                            return moveFinished(move, false, tr("The engine didn't answer. The move may still happen, so check %1").arg(location));
                        }
                        const bool recorded = met && t.value("download_dir").toString() == location;
                        const QString why = plain(t.value("error_string").toString());
                        OffThread::run(this, [plan = *move] {
                            qsizetype arrived = 0;
                            for (const QString &file : plan.present)
                                arrived += QFileInfo::exists(plan.location + "/" + file) ? 1 : 0;
                            return arrived;
                        }, [this, move, stayed, recorded, why](qsizetype arrived) {
                            if (recorded && arrived == move->present.size()) {
                                return saveMove(move, move->leftovers
                                    ? tr("Moved to %1. Files that aren't part of the torrent stayed in %2")
                                          .arg(move->target, move->source + "/" + move->name)
                                    : tr("Moved to %1").arg(move->target));
                            }
                            if (arrived > 0)
                                return moveFinished(move, false, tr("Only part of the move worked. Check both %1 and %2")
                                                        .arg(move->source, move->location));
                            moveFinished(move, false, stayed(why));
                        });
                    }, m_options.moveDeadlineMs);
            });
    });
}

// The daemon keeps a move in memory until its next save or a stop: after a
// crash it would look for the files where they were. Stopping writes it out. A
// paused torrent is left to the daemon's own periodic save.
void RpcBackend::saveMove(const std::shared_ptr<Move> &move, const QString &message) {
    if (!move->running)
        return moveFinished(move, true, message);
    rpc("torrent_stop", {{"ids", one(move->hash)}}, m_options.actionTimeoutMs,
        [this, move, message](const RpcReply &) {
            // A start sent before the stop has landed is lost.
            waitFor(move->hash, {"status"}, [](const QJsonObject &t) { return t.value("status").toInt(-1) == 0; },
                [this, move, message](bool, bool, const QJsonObject &) {
                    ifTied([this, move, message] {
                        rpc("torrent_start", {{"ids", one(move->hash)}}, m_options.actionTimeoutMs,
                            [this, move, message](const RpcReply &) { moveFinished(move, true, message); });
                    }, [this, move] {
                        moveFinished(move, true,
                                     tr("Moved to %1. It stays paused until the engine is seen to be on the VPN")
                                         .arg(move->target));
                    });
                }, m_options.actionTimeoutMs);
        });
}

// ---- Details -----------------------------------------------------------------

void RpcBackend::setFileWanted(const QString &hash, int index, bool wanted) {
    if (!engineThere("file"))
        return;
    const QString name = m_details.files.value(index).name;
    const auto set = [this, hash, index, wanted, name] {
        simple("file", "torrent_set",
               {{"ids", one(hash)}, {wanted ? "files_wanted" : "files_unwanted", QJsonArray{index}}},
               wanted ? tr("Downloading %1").arg(name) : tr("Skipping %1").arg(name));
    };
    // Picking more of a running torrent would have the engine write far into a
    // new file, so it is stopped and filled first.
    const Known torrent = m_known.value(hash);
    if (!wanted || torrent.status == 0 || queued(hash) || !fills(torrent.folder))
        return set();
    m_store.update([&](Prepare::State &state) { state.add(hash); });
    readQueue();
    withSocket([this, hash, set] {
        rpc("torrent_stop", {{"ids", one(hash)}}, m_options.actionTimeoutMs, [this, set](const RpcReply &) {
            startKeeper(set);
        });
    });
}

void RpcBackend::setFilePriority(const QString &hash, int index, int priority) {
    if (!engineThere("file"))
        return;
    const QString key = priority > 0 ? "priority_high" : priority < 0 ? "priority_low" : "priority_normal";
    simple("file", "torrent_set", {{"ids", one(hash)}, {key, QJsonArray{index}}},
           tr("Priority set for %1").arg(m_details.files.value(index).name));
}

void RpcBackend::setOption(const QString &hash, const QString &key, const QVariant &value) {
    if (!engineThere("option"))
        return;
    QJsonObject params{{"ids", one(hash)}};
    const int number = std::max(0, value.toInt());
    if (key == "downloadLimited")
        params.insert("download_limited", value.toBool());
    else if (key == "downloadLimit")
        params.insert("download_limit", number);
    else if (key == "uploadLimited")
        params.insert("upload_limited", value.toBool());
    else if (key == "uploadLimit")
        params.insert("upload_limit", number);
    else if (key == "seedRatioLimit")
        params.insert("seed_ratio_limit", std::max(0.0, value.toDouble()));
    else if (key == "sequential")
        params.insert("sequential_download", value.toBool());
    else if (key == "honorsSessionLimits")
        params.insert("honors_session_limits", value.toBool());
    else if (key == "seedRatioMode" && QStringList{"global", "custom", "unlimited"}.contains(value.toString()))
        params.insert("seed_ratio_mode", QStringList{"global", "custom", "unlimited"}.indexOf(value.toString()));
    else
        return finish("option", false, tr("There is no such option: %1").arg(key));
    simple("option", "torrent_set", params, tr("Option saved"));
}

// ---- The engine and the VPN ----------------------------------------------------

void RpcBackend::startEngine() {
    const RpcOptions options = m_options;
    if (options.configBroken)
        return finish("startEngine", false, driveProblem());
    OffThread::run(this, [options] {
        const qint64 pid = options.findDaemon ? options.findDaemon(options.engineDir)
                                              : Probe::findDaemon(options.engineDir, 0);
        QString problem, kept;
        if (pid <= 0 && (!createEngineSettings(options, options.downloadDir) || !repairEngineSettings(options, &kept)))
            problem = tr("Couldn't write the engine's settings");
        else if (pid <= 0)
            problem = engineStartProblem(options);
        return std::make_tuple(pid, problem, kept);
    }, [this](const std::tuple<qint64, QString, QString> &result) {
        const auto found = std::make_pair(std::get<0>(result), std::get<1>(result));
        const QString &kept = std::get<2>(result);
        m_repairNote = kept.isEmpty() ? QString()
            : tr("Unsafe engine settings were set right. The old file was kept as %1")
                  .arg(QFileInfo(kept).fileName());
        const bool anew = found.first > 0 && m_vpn.connected() && cutOff() && !m_options.restartCommand.isEmpty();
        if (found.first > 0 && !anew)
            return finish("startEngine", true, tr("The engine is already running"));
        if (!found.second.isEmpty())
            return finish("startEngine", false, found.second);
        const QStringList command = anew ? m_options.restartCommand : m_options.startCommand;
        if (command.isEmpty())
            return finish("startEngine", false, tr("The engine service can't be started for this setup"));
        auto *start = new QProcess(this);
        const auto failed = [this, start] {
            start->deleteLater();
            m_startAskedAt = 0;
            finish("startEngine", false, tr("Couldn't start the engine. Is its service installed?"));
        };
        connect(start, &QProcess::errorOccurred, this, [failed](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart)
                failed();
        });
        connect(start, &QProcess::finished, this, [this, start, failed](int code, QProcess::ExitStatus status) {
            if (status != QProcess::NormalExit || code != 0)
                return failed();
            start->deleteLater();
            m_failures = 0;
            refresh();
            startedEngine(0);
        });
        m_startAskedAt = QDateTime::currentMSecsSinceEpoch();
        m_unitFailed = false;
        m_state = Engine::Starting;
        m_stateText = tr("Starting the engine…");
        publishEngine();
        start->start(command.first(), command.mid(1));
    });
}

void RpcBackend::startedEngine(int attempts) {
    if (m_state == Engine::Ready)
        return finish("startEngine", true,
                      m_repairNote.isEmpty() ? tr("Engine started") : m_repairNote);
    if (attempts >= 60)
        return finish("startEngine", false, tr("The engine didn't start"));
    QTimer::singleShot(500, this, [this, attempts] {
        if (m_state != Engine::Ready && !m_polling)
            refresh();
        startedEngine(attempts + 1);
    });
}

// Asked politely; a daemon that doesn't answer is told to quit. Only ever
// Echo's own: the one serving its engine directory.
void RpcBackend::stopEngine() {
    withSocket([this] {
        rpc("session_close", {}, m_options.actionTimeoutMs, [this](const RpcReply &reply) {
            // The unit would otherwise start it again.
            if (!m_options.unit.isEmpty())
                QProcess::startDetached("systemctl", {"--no-ask-password", "stop", m_options.unit});
            if (!reply.ok()) {
                const QString engineDir = m_options.engineDir;
                OffThread::run(this, [engineDir] {
                    const qint64 pid = Probe::findDaemon(engineDir);
                    return pid > 0 && ::kill(pid_t(pid), SIGTERM) == 0;
                }, [](bool) {});
            }
            awaitStopped(0);
        });
    });
}

void RpcBackend::awaitStopped(int attempts) {
    const RpcOptions options = m_options;
    OffThread::run(this, [options] {
        return options.findDaemon ? options.findDaemon(options.engineDir) : Probe::findDaemon(options.engineDir);
    }, [this, attempts](qint64 pid) {
        if (pid <= 0)
            return finish("stopEngine", true, tr("Engine stopped"));
        if (attempts >= 60)
            return finish("stopEngine", false, tr("The engine didn't stop"));
        QTimer::singleShot(500, this, [this, attempts] { awaitStopped(attempts + 1); });
    });
}

void RpcBackend::detectVpns() {
    m_vpn.refresh();
    m_vpn.detect();
    publishVpn();
}

void RpcBackend::selectInterface(const QString &interface) {
    m_selectedInterface = interface == m_lock.interface ? QString() : interface;
    publishVpn();
}

QString RpcBackend::validateInterface(const QString &interface) const {
    const QString problem = RootSide::interfaceProblem(interface);
    // What it is instead, where that can be said.
    const VpnDetect::Link *link = m_vpn.snapshot().find(interface);
    if (!problem.isEmpty() && link && VpnDetect::tunnelKind(*link).isEmpty())
        return VpnDetect::problemText(VpnDetect::problem(*link, m_vpn.snapshot()));
    return problem;
}

void RpcBackend::connectVpn() {
    const QString target = connectTarget(m_selectedInterface.isEmpty()
                                             ? VpnDetect::preselect(m_vpn.candidates())
                                             : m_selectedInterface);
    const Providers::Command command = m_vpn.command(target);
    if (!command.isValid())
        return finish("connectVpn", false,
                      tr("No VPN connect command is set. Connect your VPN yourself, or set vpnConnectCommand in "
                         "echo-torrent.json"));
    m_connectError.clear();
    m_vpn.connectVpn(command, [this](bool ok, const QString &problem) {
        m_connectError = ok ? QString() : plain(problem);
        finish("connectVpn", ok, ok ? tr("VPN connected") : m_connectError);
    });
    publishVpn();
}
