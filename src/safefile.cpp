#include "safefile.h"

#include <QDateTime>
#include <QFile>

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

#include "trash.h"

namespace SafeFile {

QString realPath(int fd) {
    char buffer[4096];
    const QByteArray self = "/proc/self/fd/" + QByteArray::number(fd);
    const ssize_t length = ::readlink(self.constData(), buffer, sizeof buffer);
    return length > 0 && length < ssize_t(sizeof buffer) ? QFile::decodeName(QByteArray(buffer, length)) : QString();
}

namespace {

QString parentOf(const QString &path) {
    const qsizetype slash = path.lastIndexOf('/');
    return slash > 0 ? path.left(slash) : slash == 0 ? QStringLiteral("/") : QStringLiteral(".");
}

QByteArray leafOf(const QString &path) {
    return QFile::encodeName(path.mid(path.lastIndexOf('/') + 1));
}

// Takes fd, and closes it.
bool readAll(int fd, qint64 cap, QByteArray *data) {
    struct stat info {};
    bool ok = fd >= 0 && ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode);
    data->clear();
    char buffer[65536];
    while (ok && data->size() < cap) {
        const ssize_t got = ::read(fd, buffer, size_t(std::min<qint64>(sizeof buffer, cap - data->size())));
        if (got < 0 && errno == EINTR)
            continue;
        if (got <= 0) {
            ok = got == 0;
            break;
        }
        data->append(buffer, got);
    }
    if (fd >= 0)
        ::close(fd);
    return ok;
}

} // namespace

Folder &Folder::operator=(Folder &&other) noexcept {
    std::swap(m_fd, other.m_fd);
    return *this;
}

Folder::~Folder() {
    if (m_fd >= 0)
        ::close(m_fd);
}

Folder openOwn(const QString &path) {
    return Folder(::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
}

bool inside(int fd, const QStringList &roots) {
    const QString real = realPath(fd);
    if (real.isEmpty())
        return false;
    for (const QString &root : roots) {
        if (root.isEmpty())
            continue;
        const Folder held(::open(QFile::encodeName(root).constData(), O_PATH | O_DIRECTORY | O_CLOEXEC));
        const QString top = held ? realPath(held.fd()) : QString();
        if (!top.isEmpty() && (real == top || real.startsWith(top + "/")))
            return true;
    }
    return false;
}

Folder openInside(const QString &folder, const QStringList &roots) {
    Folder held(::open(QFile::encodeName(folder).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (!held || !inside(held.fd(), roots))
        return Folder();
    return held;
}

Kind kind(const Folder &folder, const QByteArray &name, struct stat *info) {
    struct stat found {};
    if (!folder || ::fstatat(folder.fd(), name.constData(), &found, AT_SYMLINK_NOFOLLOW) != 0)
        return Missing;
    if (info)
        *info = found;
    return S_ISREG(found.st_mode) ? Regular : Other;
}

bool read(const Folder &folder, const QByteArray &name, qint64 cap, QByteArray *data) {
    const int fd = folder ? ::openat(folder.fd(), name.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
                          : -1;
    return readAll(fd, cap, data);
}

bool read(const QString &path, qint64 cap, QByteArray *data, bool followLink) {
    return readAll(::open(QFile::encodeName(path).constData(),
                          O_RDONLY | O_NONBLOCK | O_CLOEXEC | (followLink ? 0 : O_NOFOLLOW)),
                   cap, data);
}

bool create(const Folder &folder, const QByteArray &name, const QByteArray &data) {
    if (!folder)
        return false;
    const int fd = ::openat(folder.fd(), name.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return false;
    qint64 done = 0;
    while (done < data.size()) {
        const ssize_t wrote = ::write(fd, data.constData() + done, size_t(data.size() - done));
        if (wrote < 0 && errno == EINTR)
            continue;
        if (wrote <= 0)
            break;
        done += wrote;
    }
    const bool ok = done == data.size() && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok)
        ::unlinkat(folder.fd(), name.constData(), 0);
    return ok;
}

bool replace(const Folder &folder, const QByteArray &name, const QByteArray &data) {
    const QByteArray fresh = name + ".new-" + QByteArray::number(::getpid()) + "-"
        + QByteArray::number(QDateTime::currentMSecsSinceEpoch());
    if (!create(folder, fresh, data))
        return false;
    // A folder planted under the name is moved away first.
    for (int i = 0; i < 100; ++i) {
        if (::renameat(folder.fd(), fresh.constData(), folder.fd(), name.constData()) == 0)
            return true;
        if ((errno != EISDIR && errno != ENOTEMPTY && errno != EEXIST) || !clear(folder, name))
            break;
    }
    ::unlinkat(folder.fd(), fresh.constData(), 0);
    return false;
}

bool clear(const Folder &folder, const QByteArray &name) {
    if (!folder)
        return false;
    for (int i = 0; i < 100; ++i) {
        struct stat info {};
        if (::fstatat(folder.fd(), name.constData(), &info, AT_SYMLINK_NOFOLLOW) != 0)
            return errno == ENOENT;
        if (S_ISREG(info.st_mode))
            return true;
        if (!S_ISDIR(info.st_mode)) {
            ::unlinkat(folder.fd(), name.constData(), 0);
        } else if (::unlinkat(folder.fd(), name.constData(), AT_REMOVEDIR) != 0) {
            renameNew(folder, name, name + ".set-aside-" + QByteArray::number(QDateTime::currentMSecsSinceEpoch()));
        }
    }
    return false;
}

bool moveNew(const Folder &source, const QByteArray &from, const Folder &target, const QByteArray &to) {
    if (!source || !target)
        return false;
    if (::renameat2(source.fd(), from.constData(), target.fd(), to.constData(), RENAME_NOREPLACE) == 0)
        return true;
    // Some filesystems can't be asked not to replace: looked at first instead.
    if (errno != EINVAL && errno != ENOSYS)
        return false;
    if (kind(target, to) != Missing) {
        errno = EEXIST;
        return false;
    }
    return ::renameat(source.fd(), from.constData(), target.fd(), to.constData()) == 0;
}

bool renameNew(const Folder &folder, const QByteArray &from, const QByteArray &to) {
    return moveNew(folder, from, folder, to);
}

void removeBelow(const QString &root, const QStringList &files) {
    const QStringList roots{root};
    for (const QString &file : files) {
        if (!Trash::safeRelative(file))
            continue;
        const QString path = root + "/" + file;
        if (const Folder folder = openInside(parentOf(path), roots)) {
            for (const char *suffix : {"", ".part"})
                ::unlinkat(folder.fd(), (leafOf(path) + suffix).constData(), 0);
        }
        for (QString up = parentOf(path); up.size() > root.size(); up = parentOf(up)) {
            if (const Folder above = openInside(parentOf(up), roots))
                ::unlinkat(above.fd(), leafOf(up).constData(), AT_REMOVEDIR); // only if empty
        }
    }
}

int openSocket(const QString &path, QString *through) {
    const int fd = ::open(QFile::encodeName(path).constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
    struct stat info {};
    if (fd < 0 || ::fstat(fd, &info) != 0 || !S_ISSOCK(info.st_mode)) {
        if (fd >= 0)
            ::close(fd);
        return -1;
    }
    *through = "/proc/self/fd/" + QString::number(fd);
    return fd;
}

} // namespace SafeFile
