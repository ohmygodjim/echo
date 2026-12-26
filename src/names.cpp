#include "names.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

#include "movienames.h"
#include "safefile.h"

namespace Names {

namespace {

QRegularExpression word(const QString &pattern) {
    // Between anything that separates words in a release name.
    return QRegularExpression("(?<![\\p{L}\\p{N}])(?:" + pattern + ")(?![\\p{L}\\p{N}])",
                              QRegularExpression::CaseInsensitiveOption
                                  | QRegularExpression::UseUnicodePropertiesOption);
}

bool matches(const QRegularExpression &pattern, const QString &text) {
    return pattern.match(text).hasMatch();
}

bool episodes(const QString &text) {
    static const QRegularExpression marker = word("s\\d{1,2}[ ._-]?e\\d{1,3}(?:[ ._-]?e\\d{1,3})*|s\\d{1,2}"
                                                  "|\\d{1,2}x\\d{2}|e\\d{2}[ ._]?-[ ._]?e?\\d{2}"
                                                  "|seasons?[ ._-]*\\d{1,2}|complete[ ._-]+(?:series|season)"
                                                  "|mini[ ._-]?series");
    return matches(marker, text);
}

QString extensionOf(const QString &path) {
    const QString leaf = path.mid(path.lastIndexOf('/') + 1);
    const qsizetype dot = leaf.lastIndexOf('.');
    return dot < 0 ? QString() : leaf.mid(dot + 1).toLower();
}

} // namespace

Judgement judge(const QString &torrentName, const QList<File> &files, int thisYear) {
    static const QSet<QString> images{"iso", "img", "bin", "cue", "nrg", "mdf"};
    static const QSet<QString> programs{"exe", "msi", "dmg", "apk", "pkg", "deb", "rpm", "appimage", "scr",
                                        "bat", "cmd", "com", "jar", "ps1", "vbs"};
    static const QSet<QString> soundAndBooks{"mp3", "flac", "m4a", "m4b", "aac", "ogg", "opus", "wav", "wma", "ape",
                                             "alac", "epub", "mobi", "azw3", "pdf", "cbz", "cbr", "djvu"};
    static const QRegularExpression collection = word("trilogy|collection|anthology|duology|quadrilogy"
                                                      "|quadrology|pentalogy|hexalogy|box[ ._-]?set|filmography");
    static const QRegularExpression discs = word("(?:cd|dis[ck])[ ._-]?\\d");
    static const QRegularExpression extras("(?<![\\p{L}])(?:samples?|trailers?|extras|featurettes?|bonus"
                                           "|behind[ ._-]the[ ._-]scenes|deleted[ ._-]scenes|interviews?)(?![\\p{L}])",
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression episode = word("episode[ ._-]*\\d+");
    static const QRegularExpression discFolder("(?:^|/)(?:BDMV|VIDEO_TS)/", QRegularExpression::CaseInsensitiveOption);

    Judgement result;
    if (files.isEmpty() || episodes(torrentName) || matches(discs, torrentName))
        return result;

    qint64 all = 0, other = 0, video = 0, largest = 0;
    bool disc = false;
    for (qsizetype i = 0; i < files.size(); ++i) {
        const File &file = files[i];
        const QString extension = extensionOf(file.path);
        if (images.contains(extension) || programs.contains(extension))
            return result;
        all += file.size;
        if (soundAndBooks.contains(extension))
            other += file.size;
        disc = disc || matches(discFolder, file.path) || extension == "vob";
        if (!MovieNames::isVideo(file.path) && extension != "vob")
            continue;
        video += file.size;
        if (file.size > largest) {
            largest = file.size;
            result.main = i;
        }
    }
    if (result.main < 0 || other * 5 > all)
        return result;

    // Below the torrent's own folder: its name was looked at above.
    for (qsizetype i = 0; i < files.size(); ++i) {
        const QString &path = files[i].path;
        if (!MovieNames::isVideo(path))
            continue;
        const QString inner = path.mid(path.indexOf('/') + 1);
        if (disc)
            continue;
        if (episodes(inner) || matches(discs, inner))
            return result;
        if (i != result.main && files[i].size * 5 >= largest && !matches(extras, inner))
            return result; // more than one film, or episodes
    }

    const MovieNames::Parsed parsed = MovieNames::parse(torrentName, thisYear);
    if (parsed.title.isEmpty() || parsed.range)
        return result;
    result.title = parsed.year ? parsed.title + " (" + QString::number(parsed.year) + ")" : parsed.title;
    result.kind = Judgement::Doubt;
    if (disc)
        result.reason = "disc";
    else if (matches(collection, torrentName))
        result.reason = "collection"; // with one video only: several were left above
    else if (!parsed.year)
        result.reason = "noyear";
    else if (matches(episode, torrentName))
        result.reason = "episode";
    else if (largest * 5 < video * 4)
        result.reason = "videos";
    else
        result.kind = Judgement::Film;
    return result;
}

bool sharesFiles(const QJsonArray &torrents, const QString &hash, const QString &folder, const QString &name) {
    const auto real = [](const QString &path) {
        const QString found = QFileInfo(path).canonicalFilePath();
        return found.isEmpty() ? QDir::cleanPath(path) : found;
    };
    const QString top = real(folder) + "/" + name;
    for (const QJsonValue &value : torrents) {
        const QJsonObject t = value.toObject();
        if (t.value("hash_string").toString().toLower() == hash)
            continue;
        const QString other = real(t.value("download_dir").toString()) + "/" + t.value("name").toString();
        if (other.compare(top, Qt::CaseInsensitive) == 0 || other.startsWith(top + "/", Qt::CaseInsensitive)
            || top.startsWith(other + "/", Qt::CaseInsensitive))
            return true;
    }
    return false;
}

// ---- The shared state ---------------------------------------------------------

namespace {

QByteArray contents(const QString &path) {
    QByteArray data;
    return SafeFile::read(path, 1 << 23, &data) ? data : QByteArray();
}

State parseState(const QByteArray &json) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    State s;
    s.enabled = o.value("enabled").toBool(true);
    s.since = o.value("since").toInteger();
    for (const QJsonValue &hash : o.value("old").toArray())
        s.old << hash.toString();
    const QJsonObject torrents = o.value("torrents").toObject();
    for (auto it = torrents.begin(); it != torrents.end(); ++it) {
        const QJsonObject r = it.value().toObject();
        s.torrents.insert(it.key(), {r.value("state").toString(), r.value("parent").toString(),
                                     r.value("from").toString(), r.value("to").toString(),
                                     r.value("reason").toString(), r.value("single").toBool(),
                                     r.value("dismissed").toBool(), r.value("manual").toBool(),
                                     r.value("at").toInteger()});
    }
    const QJsonObject made = o.value("made").toObject();
    for (auto it = made.begin(); it != made.end(); ++it)
        s.made.insert(it.key(), it.value().toString());
    const QJsonObject j = o.value("journal").toObject();
    s.journal = {j.value("hash").toString(), j.value("parent").toString(), j.value("from").toString(),
                 j.value("to").toString(), j.value("single").toBool(), j.value("undo").toBool(),
                 j.value("restart").toBool(), j.value("manual").toBool(), j.value("uuid").toString()};
    for (const QJsonValue &value : o.value("requests").toArray()) {
        const QJsonObject r = value.toObject();
        s.requests << Request{r.value("id").toInteger(), r.value("action").toString(), r.value("hash").toString(),
                              r.value("name").toString()};
    }
    for (const QJsonValue &value : o.value("answers").toArray()) {
        const QJsonObject a = value.toObject();
        s.answers << Answer{a.value("id").toInteger(), a.value("ok").toBool(), a.value("code").toString(),
                            a.value("name").toString()};
    }
    return s;
}

QByteArray print(const State &s) {
    QStringList old(s.old.begin(), s.old.end());
    old.sort();
    QJsonObject torrents;
    for (auto it = s.torrents.begin(); it != s.torrents.end(); ++it) {
        const Record &r = it.value();
        torrents.insert(it.key(), QJsonObject{{"state", r.state}, {"parent", r.parent}, {"from", r.from},
                                              {"to", r.to}, {"reason", r.reason}, {"single", r.single},
                                              {"dismissed", r.dismissed}, {"manual", r.manual}, {"at", r.at}});
    }
    QJsonArray requests, answers;
    for (const Request &r : s.requests)
        requests << QJsonObject{{"id", r.id}, {"action", r.action}, {"hash", r.hash}, {"name", r.name}};
    for (const Answer &a : s.answers)
        answers << QJsonObject{{"id", a.id}, {"ok", a.ok}, {"code", a.code}, {"name", a.name}};
    QJsonObject o{{"enabled", s.enabled}, {"since", s.since}, {"old", QJsonArray::fromStringList(old)},
                  {"torrents", torrents}, {"requests", requests}, {"answers", answers}};
    if (!s.made.isEmpty()) {
        QJsonObject made;
        for (auto it = s.made.begin(); it != s.made.end(); ++it)
            made.insert(it.key(), it.value());
        o.insert("made", made);
    }
    if (!s.journal.hash.isEmpty())
        o.insert("journal", QJsonObject{{"hash", s.journal.hash}, {"parent", s.journal.parent},
                                        {"from", s.journal.from}, {"to", s.journal.to},
                                        {"single", s.journal.single}, {"undo", s.journal.undo},
                                        {"restart", s.journal.restart}, {"manual", s.journal.manual},
                                        {"uuid", s.journal.uuid}});
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

int lockFile(const QString &path, int operation) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0 && ::flock(fd, operation) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

} // namespace

State Store::read() const {
    return parseState(contents(file())); // replaced atomically, so no lock
}

bool Store::update(const std::function<void(State &)> &change) const {
    QDir().mkpath(m_directory);
    const int held = lockFile(m_directory + "/names.state.lock", LOCK_EX);
    if (held < 0)
        return false;
    const QByteArray before = contents(file());
    State state = parseState(before);
    change(state);
    while (state.answers.size() > 16)
        state.answers.removeFirst();
    const QByteArray after = print(state);
    bool ok = true;
    // Written only on a change: the helper wakes on every write here.
    if (after != before) {
        QSaveFile out(file());
        out.setDirectWriteFallback(false);
        ok = out.open(QIODevice::WriteOnly);
        if (ok) {
            out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
            ok = out.write(after) == after.size() && out.commit();
        }
    }
    ::close(held);
    return ok;
}

std::shared_ptr<void> hold(const QString &configDir, bool wait) {
    QDir().mkpath(configDir);
    const int fd = lockFile(configDir + "/names.lock", wait ? LOCK_EX : LOCK_EX | LOCK_NB);
    if (fd < 0)
        return {};
    // Not a null pointer, which would read as not held.
    return std::shared_ptr<void>(new int(fd), [](void *held) {
        ::close(*static_cast<int *>(held));
        delete static_cast<int *>(held);
    });
}

} // namespace Names
