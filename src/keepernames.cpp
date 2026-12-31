// The helper's part in renaming finished films (names.h). Nothing here copies
// or deletes: the engine renames its own files, on one drive, and the only
// folders made or removed are a single file's own, while empty.
#include "keeper.h"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QThread>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "movienames.h"
#include "safefile.h"
#include "updater.h"

namespace {

// A change of letter case alone goes through this name.
const QString kBetween = ".echo-torrent-rename";

QStringList entries(const QString &folder) {
    return QDir(folder).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
}

bool under(const QString &folder, const QString &root) {
    return folder == root || folder.startsWith(root + "/");
}

QString hashOf(const QJsonObject &torrent) {
    return torrent.value("hash_string").toString().toLower();
}

QJsonObject find(const QJsonArray &torrents, const QString &hash) {
    for (const QJsonValue &value : torrents)
        if (hashOf(value.toObject()) == hash)
            return value.toObject();
    return {};
}

bool finished(const QJsonObject &t) {
    return t.value("left_until_done").toInteger(1) == 0 && t.value("size_when_done").toInteger() > 0
        && t.value("metadata_percent_complete").toDouble() >= 1;
}

bool oneEntry(const QString &name) {
    return !name.isEmpty() && name != "." && name != ".." && !name.contains('/');
}

// Removes a single file's own folder once nothing is left in it.
void removeEmpty(const QString &parent, const QString &name, const QStringList &roots) {
    const SafeFile::Folder folder = SafeFile::openInside(parent, roots);
    if (folder && oneEntry(name))
        ::unlinkat(folder.fd(), QFile::encodeName(name).constData(), AT_REMOVEDIR); // fails unless empty
}

bool plainFile(const QString &folder, const QString &name, const QStringList &roots) {
    const SafeFile::Folder held = SafeFile::openInside(folder, roots);
    return held && SafeFile::kind(held, QFile::encodeName(name)) == SafeFile::Regular;
}

} // namespace

std::shared_ptr<void> Keeper::mayRename(const QJsonObject &t) {
    const QString folder = t.value("download_dir").toString();
    const QString drive = driveFor(folder);
    const Prepare::State state = m_store.read();
    const int status = t.value("status").toInt();
    // A record naming no drive holds back only the torrents in it.
    const Prepare::Lost lost = state.drives.value(drive);
    const bool away = state.drives.contains(drive) && (!lost.uuid.isEmpty() || lost.resume.contains(hashOf(t)));
    const Drive::Mount at = Drive::at(drive, m_options.mountTable);
    if (state.find(hashOf(t)) || away || status == 1 || status == 2 || !finished(t) || !at.usable
        || at.unread || !m_options.ownFolder(folder))
        return {};
    const std::shared_ptr<void> job = Update::holdForJob(m_options.configDir);
    const std::shared_ptr<void> files = Names::hold(m_options.configDir, false);
    // A torrent that runs is started again afterwards, which the VPN must allow.
    if (!job || !files || (status != 0 && !mayStart()))
        return {};
    return std::make_shared<std::pair<std::shared_ptr<void>, std::shared_ptr<void>>>(job, files);
}

bool Keeper::names(const QJsonArray &torrents, bool filling) {
    const Names::Store store(m_options.configDir);
    Names::State state = store.read();
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (state.since == 0) {
        // The first look: what is finished already is never touched.
        store.update([&](Names::State &s) {
            s.since = now;
            for (const QJsonValue &value : torrents)
                if (finished(value.toObject()))
                    s.old << hashOf(value.toObject());
        });
        return false;
    }

    // What a click asked for is answered at once, one way or the other.
    for (const Names::Request &asked : std::as_const(state.requests)) {
        QString name, code = "busy";
        // The id is when it was clicked: one long waited for is not carried out.
        if (m_options.filmsOff)
            code = "failed";
        else if (now * 1000 - asked.id < 120000 && !filling && store.read().journal.hash.isEmpty())
            code = request(torrents, asked, &name);
        store.update([&](Names::State &s) {
            s.requests.removeIf([&](const Names::Request &r) { return r.id == asked.id; });
            s.answers << Names::Answer{asked.id, code.isEmpty(), code, name};
        });
    }
    if (filling)
        return false;

    state = store.read();
    if (!state.journal.hash.isEmpty()) {
        const Names::Journal journal = state.journal;
        if (find(torrents, journal.hash).isEmpty()) {
            store.update([](Names::State &s) { s.journal = {}; });
        } else {
            const auto files = Names::hold(m_options.configDir, false);
            const auto job = Update::holdForJob(m_options.configDir);
            if (files && job) {
                const Prepare::Store::Writing writing(m_store);
                settle(journal, false);
            }
        }
        return false;
    }

    tidyNames(torrents);
    state = store.read();
    if (!state.enabled || m_options.filmsOff)
        return false;
    bool looked = false;
    for (const QJsonValue &value : torrents) {
        const QJsonObject t = value.toObject();
        const QString hash = hashOf(t);
        if (!finished(t) || t.value("done_date").toInteger() < state.since || state.old.contains(hash)
            || state.torrents.contains(hash))
            continue;
        if (looked)
            return true;
        looked = consider(torrents, hash);
    }
    return false;
}

bool Keeper::consider(const QJsonArray &torrents, const QString &hash) {
    const Names::Store store(m_options.configDir);
    const RpcReply reply = call("torrent_get", {{"ids", QJsonArray{hash}},
                                                {"fields", QJsonArray{"hash_string", "name", "download_dir", "files",
                                                                      "file_stats", "status", "left_until_done",
                                                                      "size_when_done", "metadata_percent_complete"}}});
    const QJsonObject t = reply.result.value("torrents").toArray().at(0).toObject();
    if (!reply.ok() || t.isEmpty())
        return false;
    const QString folder = QDir::cleanPath(t.value("download_dir").toString());
    const QString name = t.value("name").toString();
    const auto remember = [&](const QString &what, const QString &to = {}, const QString &reason = {},
                              bool single = false) {
        store.update([&](Names::State &s) {
            s.torrents.insert(hash, {what, folder, name, to, reason, single, false, false,
                                     QDateTime::currentSecsSinceEpoch()});
        });
        return true;
    };
    // Already filed.
    if (under(folder, m_options.moviesDir) && !under(folder, m_options.downloadDir))
        return remember("skip");
    const std::shared_ptr<void> hold = mayRename(t);
    if (!hold)
        return false;

    QList<Names::File> files;
    for (const QJsonValue &file : t.value("files").toArray())
        files << Names::File{file.toObject().value("name").toString(), file.toObject().value("length").toInteger()};
    const Names::Judgement judged = Names::judge(name, files, QDate::currentDate().year());
    const bool single = files.size() == 1 && files.first().path == name;
    bool whole = oneEntry(name);
    for (const Names::File &file : std::as_const(files))
        whole = whole && (single || file.path.startsWith(name + "/"));
    if (judged.kind == Names::Judgement::Other || !whole)
        return remember("skip");

    // Everything wanted must be there under its final name.
    const QJsonArray stats = t.value("file_stats").toArray();
    for (qsizetype i = 0; i < files.size(); ++i) {
        if (!stats.at(i).toObject().value("wanted").toBool(true))
            continue;
        const Prepare::Found found = Prepare::look(folder, files[i].path, m_options.ownRoots());
        if (!found.whole || found.part)
            return false;
    }

    const QString video = folder + "/" + files[judged.main].path;
    const qsizetype slash = video.lastIndexOf('/');
    if (!plainFile(video.left(slash), video.mid(slash + 1), m_options.ownRoots()))
        return remember("skip");
    const MovieNames::Video seen = MovieNames::inspect(video, m_options.sandbox);
    // A disc's largest piece need not be the film's length.
    if (seen.ok && seen.seconds < Names::kFeatureSeconds && judged.reason != "disc")
        return remember("skip");
    const QString to = seen.tags.isEmpty() ? judged.title : judged.title + " " + seen.tags;
    if (!MovieNames::validFolderName(to) || (single ? QFileInfo(folder).fileName() == to : name == to))
        return remember("skip");
    if (Names::sharesFiles(torrents, hash, folder, name))
        return remember("skip");
    // The name may be taken by a torrent with nothing on the disk yet.
    if (Names::sharesFiles(torrents, hash, folder, to))
        return remember("offer", to, "clash", single);
    if (!seen.ok)
        return remember("offer", to, "probe", single);
    if (judged.kind == Names::Judgement::Doubt)
        return remember("offer", to, judged.reason, single);

    QStringList others = entries(folder);
    if (!single)
        others.removeAll(name);
    if (!MovieNames::collision(others, to).isEmpty())
        return remember("offer", to, "clash", single);

    const Prepare::Store::Writing writing(m_store);
    // A pause or a removal that got in first stands.
    const RpcReply still = call("torrent_get", {{"ids", QJsonArray{hash}}, {"fields", QJsonArray{"name"}}});
    if (!still.ok() || still.result.value("torrents").toArray().at(0).toObject().value("name").toString() != name)
        return false;
    // One that couldn't even be begun is offered, not tried every round.
    if (!rename({hash, folder, name, to, single, false, false, false}) && store.read().journal.hash.isEmpty()
        && !store.read().torrents.contains(hash))
        remember("offer", to, "failed", single);
    return true;

}

QString Keeper::request(const QJsonArray &torrents, const Names::Request &asked, QString *result) {
    const QJsonObject listed = find(torrents, asked.hash);
    if (listed.isEmpty())
        return "gone";
    const RpcReply reply = call("torrent_get", {{"ids", QJsonArray{asked.hash}},
                                                {"fields", QJsonArray{"hash_string", "name", "download_dir", "files",
                                                                      "file_stats", "status", "left_until_done",
                                                                      "size_when_done", "metadata_percent_complete"}}});
    const QJsonObject t = reply.result.value("torrents").toArray().at(0).toObject();
    if (!reply.ok() || t.isEmpty())
        return "busy";
    const std::shared_ptr<void> hold = mayRename(t);
    if (!hold)
        return "busy";
    const Names::Record record = Names::Store(m_options.configDir).read().torrents.value(asked.hash);
    const QString folder = QDir::cleanPath(t.value("download_dir").toString());
    const QString name = t.value("name").toString();
    const Prepare::Store::Writing writing(m_store);

    Names::Journal journal;
    if (asked.action == "undo") {
        const bool there = record.single ? folder == record.parent + "/" + record.to && name == record.from
                                         : folder == record.parent && name == record.to;
        if (record.state != "renamed" || !there)
            return "gone";
        QStringList others = entries(record.parent);
        if (!record.single)
            others.removeAll(record.to);
        if (!MovieNames::collision(others, record.from).isEmpty()
            || Names::sharesFiles(torrents, asked.hash, record.parent, record.from))
            return "clash";
        journal = {asked.hash, record.parent, record.from, record.to, record.single, true, false, true};
        *result = record.from;
    } else if (asked.action == "rename") {
        const QString to = asked.name.trimmed();
        if (!MovieNames::validFolderName(to))
            return "name";
        const QJsonArray files = t.value("files").toArray();
        const bool single = files.size() == 1 && files.at(0).toObject().value("name").toString() == name;
        bool whole = oneEntry(name) && !files.isEmpty();
        for (qsizetype i = 0; i < files.size(); ++i) {
            const QString path = files.at(i).toObject().value("name").toString();
            whole = whole && (single || path.startsWith(name + "/"));
            if (whole && t.value("file_stats").toArray().at(i).toObject().value("wanted").toBool(true)) {
                const Prepare::Found found = Prepare::look(folder, path, m_options.ownRoots());
                whole = found.whole && !found.part;
            }
        }
        if (!whole || Names::sharesFiles(torrents, asked.hash, folder, name)
            || (under(folder, m_options.moviesDir) && !under(folder, m_options.downloadDir)))
            return "failed";
        if (!single && name == to)
            return "name";
        QStringList others = entries(folder);
        if (!single)
            others.removeAll(name);
        if (!MovieNames::collision(others, to).isEmpty() || Names::sharesFiles(torrents, asked.hash, folder, to))
            return "clash";
        journal = {asked.hash, folder, name, to, single, false, false, true};
        *result = to;
    } else {
        return "failed";
    }
    return rename(journal) ? QString() : "failed";
}

bool Keeper::rename(const Names::Journal &journal) {
    const Names::Store store(m_options.configDir);
    Names::Journal written = journal;
    const Drive::Mount at = Drive::at(driveFor(journal.parent), m_options.mountTable);
    if (at.unread)
        return false;
    written.uuid = at.uuid;
    if (!store.update([&](Names::State &s) { s.journal = written; }))
        return false; // nothing is moved that couldn't be written down
    if (cut("journaled"))
        return false;
    const QJsonArray ids{journal.hash};
    const auto wait = [this, &ids](const QString &field, const QString &wanted) {
        QElapsedTimer took;
        took.start();
        while (took.elapsed() < m_options.actionTimeoutMs) {
            const RpcReply reply = call("torrent_get", {{"ids", ids}, {"fields", QJsonArray{field, "error"}}});
            const QJsonObject t = reply.result.value("torrents").toArray().at(0).toObject();
            if (reply.ok() && (t.value(field).toString() == wanted || t.value("error").toInt() == 3))
                return;
            QThread::msleep(100);
        }
    };
    if (!journal.single) {
        const QString from = journal.undo ? journal.to : journal.from;
        const QString to = journal.undo ? journal.from : journal.to;
        QStringList steps{from, to};
        if (from.compare(to, Qt::CaseInsensitive) == 0)
            steps = {from, from + kBetween, to};
        for (qsizetype i = 1; i < steps.size(); ++i) {
            if (call("torrent_rename_path", {{"ids", ids}, {"path", steps[i - 1]}, {"name", steps[i]}}).ok())
                wait("name", steps[i]);
            if (cut("renamed"))
                return false;
        }
    } else {
        const QString own = journal.parent + "/" + journal.to;
        const QString target = journal.undo ? journal.parent : own;
        if (!journal.undo) {
            // Made here: mkdir fails if anything is there.
            const SafeFile::Folder parent = SafeFile::openInside(journal.parent, m_options.ownRoots());
            if (!parent || ::mkdirat(parent.fd(), QFile::encodeName(journal.to).constData(), 0777) != 0) {
                store.update([](Names::State &s) { s.journal = {}; });
                return false;
            }
        }
        if (cut("folder"))
            return false;
        if (call("torrent_set_location", {{"ids", ids}, {"location", target}, {"move", true}}).ok())
            wait("download_dir", target);
        if (cut("renamed"))
            return false;
    }
    return settle(journal, true) == Settled::Done;
}

// The files of a rename under way are all under its old name or its new one,
// and whole, as they were when it was begun.
bool Keeper::renamingFilesThere(const Names::Journal &journal) {
    const RpcReply reply = call("torrent_get", {{"ids", QJsonArray{journal.hash}},
                                                {"fields", QJsonArray{"files", "file_stats"}}});
    if (!reply.ok())
        return false;
    const QJsonObject t = reply.result.value("torrents").toArray().at(0).toObject();
    const QJsonArray files = t.value("files").toArray(), stats = t.value("file_stats").toArray();
    qsizetype found = 0;
    for (qsizetype i = 0; i < files.size(); ++i) {
        if (!stats.at(i).toObject().value("wanted").toBool(true))
            continue;
        const QString name = files[i].toObject().value("name").toString();
        QStringList places;
        if (journal.single) {
            places = {journal.from, journal.to + "/" + journal.from};
        } else {
            for (const QString &top : {journal.from, journal.to, journal.from + kBetween, journal.to + kBetween})
                places << top + name.mid(name.indexOf('/'));
        }
        const qint64 length = files[i].toObject().value("length").toInteger();
        if (std::none_of(places.cbegin(), places.cend(), [&](const QString &place) {
                const Prepare::Found file = Prepare::look(journal.parent, place, m_options.ownRoots());
                return file.whole && QFileInfo(journal.parent + "/" + place).size() == length;
            }))
            return false;
        ++found;
    }
    return found > 0;
}

Keeper::Settled Keeper::settle(const Names::Journal &journal, bool first) {
    const Names::Store store(m_options.configDir);
    const QJsonArray ids{journal.hash};
    const QStringList roots = m_options.ownRoots();
    const auto read = [this, &ids] {
        const RpcReply reply = call("torrent_get", {{"ids", ids}, {"fields", QJsonArray{"name", "download_dir",
                                                                                        "status", "error"}}});
        return reply.ok() ? reply.result.value("torrents").toArray().at(0).toObject() : QJsonObject();
    };
    // A download folder gone from the drive it was on: there is nothing left to
    // finish, and nothing else is kept waiting. An unplugged drive, or another
    // in its place, says nothing about the folder.
    const QString mount = driveFor(journal.parent);
    const Drive::Mount drive = Drive::at(mount, m_options.mountTable);
    if (drive.unread)
        return Settled::Later;
    QString was = store.read().journal.uuid;
    // Begun naming no drive: finished only where its own files are.
    if (!mount.isEmpty() && drive.usable && was.isEmpty() && renamingFilesThere(journal)) {
        was = drive.uuid;
        store.update([&](Names::State &s) { s.journal.uuid = was; });
    }
    // In a home folder there is no drive to tell apart.
    const bool same = mount.isEmpty() || was == drive.uuid;
    struct stat info {};
    if (drive.usable && same
        && ::lstat(QFile::encodeName(journal.parent).constData(), &info) != 0 && errno == ENOENT) {
        store.update([](Names::State &s) { s.journal = {}; });
        return Settled::Back;
    }
    QJsonObject t = read();
    if (t.isEmpty() || !drive.usable || !same || !QFileInfo(journal.parent).isDir() || !m_options.ownFolder(journal.parent))
        return Settled::Later;

    // Where the files really are: the old name's place, or the new one's.
    const QString own = journal.parent + "/" + journal.to;
    bool old = false, renamed = false;
    if (journal.single) {
        old = plainFile(journal.parent, journal.from, roots);
        renamed = !old && plainFile(own, journal.from, roots);
    } else {
        const QString between = (journal.undo ? journal.to : journal.from) + kBetween;
        const SafeFile::Folder parent = SafeFile::openInside(journal.parent, roots);
        if (entries(journal.parent).contains(between)) // half a change of case
            SafeFile::renameNew(parent, QFile::encodeName(between),
                                QFile::encodeName(journal.undo ? journal.to : journal.from));
        const QStringList now = entries(journal.parent);
        old = now.contains(journal.from);
        renamed = !old && now.contains(journal.to);
    }

    // The engine records a new name even if the disk refused it, and may lose
    // one the disk has: it is told what the disk says, which moves nothing.
    bool changed = false;
    if (old || renamed) {
        if (journal.single) {
            const QString place = old ? journal.parent : own;
            const QString recorded = t.value("download_dir").toString();
            if (recorded != place && (recorded == journal.parent || recorded == own)) {
                changed = call("torrent_set_location", {{"ids", ids}, {"location", place}, {"move", false}}).ok();
                if (!changed)
                    return Settled::Later;
            }
        } else {
            const QString place = old ? journal.from : journal.to;
            const QString recorded = t.value("name").toString();
            if (recorded != place) {
                if (!call("torrent_rename_path", {{"ids", ids}, {"path", recorded}, {"name", place}}).ok())
                    return Settled::Later;
                changed = true;
            }
        }
    }
    if (journal.single && old)
        removeEmpty(journal.parent, journal.to, roots);

    // Stopping has the engine write its record down; a crash would lose it
    // otherwise. A paused one is left paused.
    t = read();
    if (t.isEmpty())
        return Settled::Later;
    const bool running = t.value("status").toInt() != 0;
    const bool broken = t.value("error").toInt() == 3;
    // Found missing under the old name, and there under this one: checked again,
    // which leaves a paused one paused. (The engine may go on saying the files
    // were missing until it is resumed, which is left to the user.)
    if (!running && !journal.restart && broken && (old || renamed))
        call("torrent_verify", {{"ids", ids}});
    if (running || journal.restart) {
        if (running) {
            store.update([](Names::State &s) { s.journal.restart = true; });
            if (!call("torrent_stop", {{"ids", ids}}).ok())
                return Settled::Later;
            QElapsedTimer took;
            took.start();
            while (read().value("status").toInt(-1) != 0 && took.elapsed() < m_options.actionTimeoutMs)
                QThread::msleep(100);
            if (cut("stopped"))
                return Settled::Later;
        }
        if (broken || changed)
            call("torrent_verify", {{"ids", ids}});
        if (!mayStart())
            return Settled::Later;
        if (!call("torrent_start", {{"ids", ids}}).ok())
            return Settled::Later;
    }

    const bool done = journal.undo ? old : renamed;
    store.update([&](Names::State &s) {
        s.journal = {};
        Names::Record record{"renamed", journal.parent, journal.from, journal.to, {}, journal.single, false,
                             journal.manual, QDateTime::currentSecsSinceEpoch()};
        if (done && journal.undo) {
            record.state = "undone";
            s.torrents.insert(journal.hash, record);
        } else if (done) {
            s.torrents.insert(journal.hash, record);
        } else if (first && !journal.undo && !journal.manual && (old || renamed)) {
            // Not tried again by itself. One cut short is, later.
            record.state = "offer";
            record.reason = "failed";
            s.torrents.insert(journal.hash, record);
        }
    });
    return done ? Settled::Done : Settled::Back;
}

// Records of torrents that are gone or were filed, and renames the engine
// forgot: it saves what it is told only now and then.
void Keeper::tidyNames(const QJsonArray &torrents) {
    const Names::Store store(m_options.configDir);
    const Names::State state = store.read();
    const QStringList roots = m_options.ownRoots();
    for (auto it = state.torrents.begin(); it != state.torrents.end(); ++it) {
        const Names::Record &record = it.value();
        const QString hash = it.key();
        const QString own = record.parent + "/" + record.to;
        const bool ours = record.single && (record.state == "renamed" || record.state == "moved");
        const QJsonObject t = find(torrents, hash);
        if (!t.isEmpty() && record.state != "renamed" && record.state != "undone")
            continue;
        const QString folder = t.value("download_dir").toString();
        const bool back = record.state == "undone";
        const bool forgot = !t.isEmpty()
            && (record.single ? folder == (back ? own : record.parent)
                              : folder == record.parent && t.value("name").toString() == (back ? record.to : record.from));
        const bool filed = !t.isEmpty() && ours && folder != own && folder != record.parent;
        if (!t.isEmpty() && !forgot && !filed)
            continue;
        const auto files = Names::hold(m_options.configDir, false);
        const Drive::Mount drive = Drive::at(driveFor(record.parent), m_options.mountTable);
        if (!files || !drive.usable || drive.unread)
            continue;
        if (t.isEmpty()) {
            if (ours)
                removeEmpty(record.parent, record.to, roots);
            store.update([&](Names::State &s) { s.torrents.remove(hash); });
        } else if (filed) {
            removeEmpty(record.parent, record.to, roots);
            store.update([&](Names::State &s) { s.torrents[hash].state = "moved"; });
        } else {
            // Only if the disk has what was done, not what the engine says.
            const bool done = record.single
                ? plainFile(back ? record.parent : own, record.from, roots)
                : entries(record.parent).contains(back ? record.from : record.to)
                    && !entries(record.parent).contains(back ? record.to : record.from);
            if (!done)
                continue;
            const Names::Journal journal{hash, record.parent, record.from, record.to, record.single, back, false,
                                         record.manual};
            store.update([&](Names::State &s) { s.journal = journal; });
            const Prepare::Store::Writing writing(m_store);
            settle(journal, false);
            return;
        }
    }
}
