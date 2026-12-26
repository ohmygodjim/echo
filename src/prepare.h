// Readying files on drives without sparse files, and what the window and the
// helper (keeper.h) share about it. On exFAT the first write far into a new
// file makes the kernel zero everything before it, and the engine answers
// nothing until that is done. Writing the zeros first, from a process of our
// own, avoids it.
//
// DATA SAFETY. The only thing ever done to a file is appending zeros to a
// ".part" file, from wherever it ends now up to its final size. It is opened
// with O_APPEND, so the kernel itself puts every write at the end; nothing is
// ever truncated or written below the current size, and a file that exists
// under its final name is left alone.
#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

namespace Prepare {

// One torrent the helper has to look after before it may run.
struct Job {
    QString hash;
    bool verify = false;  // check what is on disk first
    QString error;        // why it stopped: "space", "unsafe" or "write"
    qint64 addedAt = 0;   // seconds; a job for a torrent never added is dropped
};

// A drive that went away, and what was running on it then.
struct Lost {
    QString uuid;
    QStringList resume;
};

// The one eject asked for last (held.h), and what became of it.
struct Eject {
    qint64 id = 0;
    QString phase; // "asked", "working", "done", "others", "busy", "stuck", "failed", "none"
    QString drive; // its name
    QString detail; // who holds it, or why udisks wouldn't
    qint64 at = 0;  // seconds, when the phase was set
};

struct State {
    QList<Job> jobs;             // in the order they are filled
    QHash<QString, QString> made; // .part files the helper has appended to, and for which torrent
    QHash<QString, Lost> drives; // by mount point
    QHash<QString, QString> known; // the filesystem last seen at each mount point
    Eject eject;

    // One is under way. A helper that died in the middle doesn't say so for ever.
    bool ejecting() const;

    Job *find(const QString &hash);
    const Job *find(const QString &hash) const;
    Job &add(const QString &hash); // or the one there, with its error cleared
    void remove(const QString &hash);
    void forget(const QString &hash); // the job, and any wish to resume it
};

// The state on disk, shared by the window, the command line and the helper.
// Every change is made under a file lock and written atomically. It blocks
// for as long as another process takes to write a few kilobytes.
class Store {
public:
    explicit Store(const QString &directory) : m_directory(directory) {}

    State read() const;
    bool update(const std::function<void(State &)> &change) const;
    // Removes the jobs, and returns once the helper can no longer be writing
    // to their files. May block for one batch.
    void cancel(const QStringList &hashes, bool forget = true) const;

    // Held by the helper while it writes or starts a torrent. Whoever removed
    // a job and then got this lock knows the helper will not touch it again.
    class Writing {
    public:
        explicit Writing(const Store &store);
        ~Writing();
        Writing(const Writing &) = delete;

    private:
        int m_fd;
    };

    QString stateFile() const { return m_directory + "/prepare.json"; }

private:
    QString m_directory;
};

struct Progress {
    qint64 done = 0;
    qint64 total = 0;
    qint64 rate = 0;   // bytes per second
    qint64 eta = -1;   // seconds
    int ahead = -1;    // torrents to be filled before this one, -1 not waiting
};

// What the helper says about how far it is. Old news carries no rate.
void writeProgress(const QString &file, const QHash<QString, Progress> &progress);
QHash<QString, Progress> readProgress(const QString &file);

// One ".part" file being appended to. It stays open from the first batch to
// the last, so that the same file is known to be there throughout.
class Append {
public:
    enum Result {
        More,    // a batch written, more to go
        Done,    // at its final size
        Exists,  // there under its final name: not ours to touch
        Unsafe,  // a link, another file than before, or not a plain file
        NoSpace,
        Failed,
    };

    // relative is the file's name below root, without ".part".
    // With within, root itself must really be inside one of those folders.
    Append(const QString &root, const QString &relative, qint64 length, const QStringList &within = {});
    ~Append();
    Append(const Append &) = delete;

    // What one call must write to push it to the drive itself.
    static constexpr qint64 kSyncAlone = 4 << 20;

    // Appends up to batch bytes, in chunks, and pushes them to the drive if
    // they are kSyncAlone or more.
    Result step(qint64 batch, qint64 chunk);
    QString path() const { return m_path; } // of the .part file
    qint64 size() const { return m_size; }
    qint64 written() const { return m_written; } // by the last step
    qint64 length() const { return m_length; }

private:
    Result open();
    Result check() const;
    void close();

    QString m_root, m_relative, m_path;
    QStringList m_within;
    QByteArray m_leaf; // the .part file's name in its folder
    qint64 m_length = 0;
    qint64 m_size = 0;
    qint64 m_written = 0;
    int m_directory = -1;
    int m_file = -1;
};

struct Found {
    qint64 size = 0;     // of the .part file, 0 when there is none
    qint64 modified = 0; // seconds
    bool part = false;
    bool whole = false;  // something is there under the final name
};
Found look(const QString &root, const QString &relative, const QStringList &within = {});

} // namespace Prepare
