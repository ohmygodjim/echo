#include "prepare.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "safefile.h"
#include "trash.h"

namespace Prepare {

bool State::ejecting() const {
    return (eject.phase == "asked" || eject.phase == "working")
        && QDateTime::currentSecsSinceEpoch() - eject.at < 180;
}

Job *State::find(const QString &hash) {
    for (Job &job : jobs)
        if (job.hash == hash)
            return &job;
    return nullptr;
}

const Job *State::find(const QString &hash) const {
    return const_cast<State *>(this)->find(hash);
}

Job &State::add(const QString &hash) {
    if (Job *job = find(hash)) {
        job->error.clear();
        return *job;
    }
    jobs << Job{hash, false, {}, QDateTime::currentSecsSinceEpoch()};
    return jobs.last();
}

void State::remove(const QString &hash) {
    jobs.removeIf([&hash](const Job &job) { return job.hash == hash; });
}

void State::forget(const QString &hash) {
    remove(hash);
    for (Lost &lost : drives)
        lost.resume.removeAll(hash);
}

// ---- On disk ----------------------------------------------------------------

namespace {

// flock is let go by the kernel when its holder dies, so a crash leaves no
// lock behind.
int lock(const QString &path) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0)
        while (::flock(fd, LOCK_EX) != 0 && errno == EINTR) {
        }
    return fd;
}

State parse(const QByteArray &json) {
    State state;
    const QJsonObject all = QJsonDocument::fromJson(json).object();
    for (const QJsonValue &value : all.value("jobs").toArray()) {
        const QJsonObject o = value.toObject();
        const QString hash = o.value("hash").toString();
        if (!hash.isEmpty() && !state.find(hash))
            state.jobs << Job{hash, o.value("verify").toBool(), o.value("error").toString(),
                              o.value("addedAt").toInteger()};
    }
    const QJsonObject made = all.value("made").toObject();
    for (auto it = made.begin(); it != made.end(); ++it)
        state.made.insert(it.key(), it.value().toString());
    const QJsonObject known = all.value("known").toObject();
    for (auto it = known.begin(); it != known.end(); ++it)
        state.known.insert(it.key(), it.value().toString());
    const QJsonObject drives = all.value("drives").toObject();
    for (auto it = drives.begin(); it != drives.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        Lost lost{o.value("uuid").toString(), {}};
        for (const QJsonValue &hash : o.value("resume").toArray())
            lost.resume << hash.toString();
        state.drives.insert(it.key(), lost);
    }
    const QJsonObject eject = all.value("eject").toObject();
    state.eject = {eject.value("id").toInteger(), eject.value("phase").toString(), eject.value("drive").toString(),
                   eject.value("detail").toString(), eject.value("at").toInteger()};
    return state;
}

QByteArray print(const State &state) {
    QJsonArray jobs;
    for (const Job &job : state.jobs)
        jobs << QJsonObject{{"hash", job.hash}, {"verify", job.verify}, {"error", job.error}, {"addedAt", job.addedAt}};
    QJsonObject made;
    for (auto it = state.made.begin(); it != state.made.end(); ++it)
        made.insert(it.key(), it.value());
    QJsonObject drives;
    for (auto it = state.drives.begin(); it != state.drives.end(); ++it)
        drives.insert(it.key(), QJsonObject{{"uuid", it->uuid}, {"resume", QJsonArray::fromStringList(it->resume)}});
    QJsonObject known;
    for (auto it = state.known.begin(); it != state.known.end(); ++it)
        known.insert(it.key(), it.value());
    const Eject &e = state.eject;
    const QJsonObject eject{{"id", e.id}, {"phase", e.phase}, {"drive", e.drive}, {"detail", e.detail}, {"at", e.at}};
    return QJsonDocument(QJsonObject{{"jobs", jobs}, {"made", made}, {"drives", drives}, {"known", known},
                                     {"eject", eject}}).toJson();
}

QByteArray contents(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(16 << 20) : QByteArray();
}

bool save(const QString &path, const QByteArray &bytes) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    return file.write(bytes) == bytes.size() && file.commit();
}

} // namespace

State Store::read() const {
    return parse(contents(stateFile())); // replaced atomically, so no lock
}

bool Store::update(const std::function<void(State &)> &change) const {
    QDir().mkpath(m_directory);
    const int held = lock(m_directory + "/prepare.lock");
    if (held < 0)
        return false;
    const QByteArray before = contents(stateFile());
    State state = parse(before);
    change(state);
    const QByteArray after = print(state);
    // Nothing is written when nothing changed: this runs every second.
    const bool empty = state.jobs.isEmpty() && state.made.isEmpty() && state.drives.isEmpty()
        && state.known.isEmpty() && !state.eject.id;
    const bool ok = after == before || (empty && before.isEmpty()) || save(stateFile(), after);
    ::close(held);
    return ok;
}

void Store::cancel(const QStringList &hashes, bool forget) const {
    update([&](State &state) {
        for (const QString &hash : hashes)
            forget ? state.forget(hash) : state.remove(hash);
    });
    const Writing wait(*this);
}

Store::Writing::Writing(const Store &store) {
    QDir().mkpath(store.m_directory);
    m_fd = lock(store.m_directory + "/prepare.write.lock");
}

Store::Writing::~Writing() {
    if (m_fd >= 0)
        ::close(m_fd);
}

void writeProgress(const QString &file, const QHash<QString, Progress> &progress) {
    if (file.isEmpty())
        return;
    if (progress.isEmpty()) {
        QFile::remove(file);
        return;
    }
    QJsonObject all;
    for (auto it = progress.begin(); it != progress.end(); ++it)
        all.insert(it.key(), QJsonObject{{"done", it->done}, {"total", it->total}, {"rate", it->rate},
                                         {"eta", it->eta}, {"ahead", it->ahead}});
    QDir().mkpath(QFileInfo(file).path());
    save(file, QJsonDocument(all).toJson(QJsonDocument::Compact));
}

QHash<QString, Progress> readProgress(const QString &file) {
    QHash<QString, Progress> progress;
    if (file.isEmpty())
        return progress;
    const bool stale = QFileInfo(file).lastModified().msecsTo(QDateTime::currentDateTime()) > 10000;
    const QJsonObject all = QJsonDocument::fromJson(contents(file)).object();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const QJsonObject o = it.value().toObject();
        progress.insert(it.key(), {o.value("done").toInteger(), o.value("total").toInteger(),
                                   stale ? 0 : o.value("rate").toInteger(),
                                   stale ? -1 : o.value("eta").toInteger(-1), o.value("ahead").toInt(-1)});
    }
    return progress;
}

// ---- Appending --------------------------------------------------------------

namespace {

// The folder that holds relative's file, reached from root one folder at a
// time without ever following a link. Missing folders are made if asked, never
// root itself.
int folderOf(const QString &root, const QString &relative, bool make, const QStringList &within) {
    if (!Trash::safeRelative(relative))
        return -1;
    int at = ::open(QFile::encodeName(root).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (at >= 0 && !within.isEmpty() && !SafeFile::inside(at, within)) {
        ::close(at);
        errno = ELOOP;
        return -1;
    }
    const QStringList parts = relative.split('/');
    for (qsizetype i = 0; at >= 0 && i + 1 < parts.size(); ++i) {
        const QByteArray name = QFile::encodeName(parts[i]);
        constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
        int next = ::openat(at, name.constData(), flags);
        if (next < 0 && errno == ENOENT && make && (::mkdirat(at, name.constData(), 0755) == 0 || errno == EEXIST))
            next = ::openat(at, name.constData(), flags);
        const int why = errno;
        ::close(at);
        errno = why;
        at = next;
    }
    return at;
}

QByteArray leafOf(const QString &relative) {
    return QFile::encodeName(relative.section('/', -1));
}

bool there(int folder, const QByteArray &name, struct stat *info) {
    return ::fstatat(folder, name.constData(), info, AT_SYMLINK_NOFOLLOW) == 0;
}

Append::Result failure(int error) {
    if (error == ENOSPC || error == EDQUOT)
        return Append::NoSpace;
    return error == ELOOP || error == ENOTDIR ? Append::Unsafe : Append::Failed;
}

} // namespace

Found look(const QString &root, const QString &relative, const QStringList &within) {
    Found found;
    const int folder = folderOf(root, relative, false, within);
    if (folder < 0)
        return found;
    struct stat info {};
    found.whole = there(folder, leafOf(relative), &info);
    if (there(folder, leafOf(relative) + ".part", &info)) {
        found.part = true;
        found.size = info.st_size;
        found.modified = info.st_mtime;
    }
    ::close(folder);
    return found;
}

Append::Append(const QString &root, const QString &relative, qint64 length, const QStringList &within)
    : m_root(root), m_relative(relative), m_path(root + "/" + relative + ".part"), m_within(within),
      m_leaf(leafOf(relative) + ".part"), m_length(length) {}

Append::~Append() {
    close();
}

void Append::close() {
    if (m_file >= 0)
        ::close(m_file);
    if (m_directory >= 0)
        ::close(m_directory);
    m_file = m_directory = -1;
}

Append::Result Append::open() {
    m_directory = folderOf(m_root, m_relative, true, m_within);
    if (m_directory < 0)
        return failure(errno);
    struct stat info {};
    if (there(m_directory, leafOf(m_relative), &info))
        return Exists;
    if (there(m_directory, m_leaf, &info) && !S_ISREG(info.st_mode))
        return Unsafe;
    m_file = ::openat(m_directory, m_leaf.constData(),
                      O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0644);
    if (m_file < 0)
        return failure(errno);
    return More;
}

// The open file must still be the one under that name, and nobody else's.
Append::Result Append::check() const {
    struct stat open {}, named {};
    if (::fstat(m_file, &open) != 0)
        return Failed;
    if (there(m_directory, leafOf(m_relative), &named))
        return Exists;
    if (!there(m_directory, m_leaf, &named) || !S_ISREG(open.st_mode) || open.st_nlink != 1
        || named.st_dev != open.st_dev || named.st_ino != open.st_ino)
        return Unsafe;
    // The folder itself may have been moved or replaced meanwhile.
    const int folder = folderOf(m_root, m_relative, false, m_within);
    if (folder < 0)
        return Unsafe;
    const bool same = there(folder, m_leaf, &named) && named.st_dev == open.st_dev && named.st_ino == open.st_ino;
    ::close(folder);
    return same ? More : Unsafe;
}

Append::Result Append::step(qint64 batch, qint64 chunk) {
    m_written = 0;
    if (m_file < 0) {
        const Result opened = open();
        if (opened != More) {
            close();
            return opened;
        }
    }
    Result result = check();
    if (result != More) {
        close();
        return result;
    }
    static const QByteArray zeros(8 << 20, '\0');
    chunk = std::min<qint64>(chunk, zeros.size());
    qint64 written = 0;
    qint64 start = -1;
    int error = 0;
    while (written < batch) {
        struct stat info {};
        if (::fstat(m_file, &info) != 0) {
            error = errno;
            break;
        }
        m_size = info.st_size;
        if (start < 0)
            start = m_size;
        const qint64 wanted = std::min({chunk, m_length - m_size, batch - written});
        if (wanted <= 0)
            break;
        const ssize_t done = ::write(m_file, zeros.constData(), size_t(wanted));
        if (done < 0 && errno == EINTR)
            continue;
        if (done <= 0) {
            error = done < 0 ? errno : ENOSPC;
            break;
        }
        written += done;
        m_size += done;
    }
    m_written = written;
    // A sync for each small file would take far longer than writing it: one on
    // exFAT costs tens of milliseconds. Whoever writes many syncs the drive once.
    if (written >= kSyncAlone && ::fdatasync(m_file) != 0 && !error)
        error = errno;
    // Gigabytes of zeros are of no use to anyone in memory.
    ::posix_fadvise(m_file, start, written, POSIX_FADV_DONTNEED);
    if (error) {
        close();
        return failure(error);
    }
    if (m_size < m_length)
        return More;
    close();
    return Done;
}

} // namespace Prepare
