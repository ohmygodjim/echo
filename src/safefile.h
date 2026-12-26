// Files in the folders the engine can write. The engine is shut in and the app
// is not, so anything found there may have been planted: a link leading to the
// user's own files, a pipe that never answers, a folder swapped for a link
// between a look and a write. Every such file is reached through here: by a
// handle on its folder, never following a link to the file itself, never
// waiting on it, and reading no more than asked.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <sys/stat.h>

namespace SafeFile {

// A folder held open: what is done through it is done in that folder, whatever
// its path comes to name meanwhile.
class Folder {
public:
    explicit Folder(int fd = -1) : m_fd(fd) {}
    Folder(Folder &&other) noexcept : m_fd(other.m_fd) { other.m_fd = -1; }
    Folder &operator=(Folder &&other) noexcept;
    ~Folder();
    int fd() const { return m_fd; }
    explicit operator bool() const { return m_fd >= 0; }

private:
    int m_fd;
};

// path itself, not a link to another. For a folder whose parent the engine
// can't write.
Folder openOwn(const QString &path);

// Where the handle really is, with no link in the path.
QString realPath(int fd);

// Whether the folder held is really inside one of roots, or is one of them.
bool inside(int fd, const QStringList &roots);

// folder, wherever its path leads, if what was opened is inside one of roots.
Folder openInside(const QString &folder, const QStringList &roots);

enum Kind { Missing, Regular, Other };
Kind kind(const Folder &folder, const QByteArray &name, struct stat *info = nullptr);

// Up to cap bytes of a plain file. False for anything else, a link included.
bool read(const Folder &folder, const QByteArray &name, qint64 cap, QByteArray *data);
// The same by path. followLink for a file the user named.
bool read(const QString &path, qint64 cap, QByteArray *data, bool followLink = false);

// A new file, readable by the user alone; false if the name is taken.
bool create(const Folder &folder, const QByteArray &name, const QByteArray &data);
// Puts data under name in one step, in place of whatever has it. Nothing is
// written through what was there.
bool replace(const Folder &folder, const QByteArray &name, const QByteArray &data);
// Gets rid of anything under name that isn't a plain file. A folder with
// something in it is renamed out of the way.
bool clear(const Folder &folder, const QByteArray &name);
// Renames from one held folder to another, never onto another file.
bool moveNew(const Folder &source, const QByteArray &from, const Folder &target, const QByteArray &to);
// Renames within a folder, never onto another file.
bool renameNew(const Folder &folder, const QByteArray &from, const QByteArray &to);

// Removes each of files (relative to root) and its ".part", then the folders
// on the way that are left empty. Nothing whose real folder is outside root is
// touched.
void removeBelow(const QString &root, const QStringList &files);

// A handle on the socket at path, not on a link to one, and the path that
// reaches it. -1 if there is no socket there.
int openSocket(const QString &path, QString *through);

} // namespace SafeFile
