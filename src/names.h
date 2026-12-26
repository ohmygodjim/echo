// Renaming finished films by themselves: what counts as one, and what the
// window and the helper (keeper.h) share about it. The names are movienames.h's.
//
// The helper does every rename, the clicked ones included, so there is one way
// through; the window only leaves requests here.
#pragma once

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

namespace Names {

struct File {
    QString path; // as the torrent names it
    qint64 size = 0;
};

// What a torrent's names and sizes say, before any file is opened.
struct Judgement {
    enum Kind {
        Film,  // one film, to be confirmed by ffprobe
        Doubt, // looks like a film, but not surely enough to act: see reason
        Other, // not a film, or not one film: left alone without a word
    };
    Kind kind = Other;
    QString reason;    // for Doubt: "noyear", "disc", "videos",
    // "episode" or "collection"
    QString title;     // "Title (year)", or the title alone without one
    qsizetype main = -1; // the film's video
};
Judgement judge(const QString &torrentName, const QList<File> &files, int thisYear);

// Another torrent with the same top file or folder, one kept inside it, or one
// it is kept inside. torrents: what torrent_get gave, with hash_string,
// download_dir and name. Links are followed, so blocks.
bool sharesFiles(const QJsonArray &torrents, const QString &hash, const QString &folder, const QString &name);

// The shortest thing taken for a feature.
constexpr double kFeatureSeconds = 50 * 60;

// One rename, done or offered. For a folder torrent `from` and `to` are the
// folder's old and new names; for a single file `from` is the file's name,
// which stays, and `to` the folder made for it.
struct Record {
    // "renamed", "offer", "undone" (never by itself again), "moved" (filed
    // since) or "skip" (not a film: not looked at again).
    QString state;
    QString parent; // the download folder it was in
    QString from;
    QString to;
    QString reason; // why it is only offered
    bool single = false;
    bool dismissed = false;
    bool manual = false; // a click did it
    qint64 at = 0; // seconds
};

// A rename under way, so that one cut short is finished or rolled back.
struct Journal {
    QString hash;
    QString parent, from, to; // as in Record, whichever way it is going
    bool single = false;
    bool undo = false;
    bool restart = false; // stopped by us to have the engine write it down
    bool manual = false;  // a click asked for it
    QString uuid = {};    // the drive's, when it was begun
};

struct Request {
    qint64 id = 0;
    QString action; // "rename" or "undo"
    QString hash;
    QString name;
};

struct Answer {
    qint64 id = 0;
    bool ok = false;
    QString code; // why not: "busy", "clash", "name", "failed", "gone"
    QString name; // the name it now has
};

struct State {
    bool enabled = true; // the setting
    qint64 since = 0;    // only what finishes from here on is renamed
    QSet<QString> old;   // finished before that
    QHash<QString, Record> torrents;
    QHash<QString, QString> made; // by hash, the library folder a film was filed into
    Journal journal; // none while hash is empty
    QList<Request> requests;
    QList<Answer> answers; // the last few
};

// configDir/names.json, changed under a lock and written atomically.
class Store {
public:
    explicit Store(const QString &directory) : m_directory(directory) {}
    State read() const;
    bool update(const std::function<void(State &)> &change) const;
    QString file() const { return m_directory + "/names.json"; }

private:
    QString m_directory;
};

// Held while a torrent's files change place: by the helper while it renames,
// by the window while it moves or removes. Null if it is held elsewhere and
// wait is false.
std::shared_ptr<void> hold(const QString &configDir, bool wait);

} // namespace Names
