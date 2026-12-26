#include "trash.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrl>

#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>
#include <memory>
#include <vector>

#include "drive.h"
#include "safefile.h"

namespace {

// The record the trash keeps beside <trash>/files/<entry>.
QString infoFile(const QString &pathInTrash) {
    const QFileInfo entry(pathInTrash);
    QDir root = entry.dir();
    if (root.dirName() != "files" || !root.cdUp())
        return {};
    return root.filePath("info/" + entry.fileName() + ".trashinfo");
}

// The folder called name in folder, made if need be, never a link: a drive's
// trash is on the drive, which the engine can write.
SafeFile::Folder subfolder(const SafeFile::Folder &folder, const QByteArray &name) {
    if (!folder)
        return SafeFile::Folder();
    ::mkdirat(folder.fd(), name.constData(), 0700);
    return SafeFile::Folder(::openat(folder.fd(), name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
}

SafeFile::Folder openFolder(const QString &path) {
    return SafeFile::Folder(::open(QFile::encodeName(path).constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

// Whether the folder held is this user's and no one else's to get into. Where
// the filesystem keeps no permissions of its own (exFAT, FAT, NTFS), whose it
// is is all there is to ask.
bool usersAlone(const SafeFile::Folder &folder) {
    struct stat info {};
    struct statfs filesystem {};
    if (!folder || ::fstat(folder.fd(), &info) != 0 || info.st_uid != ::getuid())
        return false;
    if (!(info.st_mode & 077))
        return true;
    if (::fstatfs(folder.fd(), &filesystem) != 0)
        return false;
    switch (static_cast<unsigned long>(filesystem.f_type)) {
    case 0x2011BAB0: // exFAT
    case 0x4d44:     // FAT
    case 0x7366746e: // ntfs3
    case 0x65735546: // FUSE, as ntfs-3g is
        return true;
    }
    return false;
}

using Held = std::shared_ptr<const SafeFile::Folder>;

// What went to the trash, held by the folders it is in so that it can be taken
// out again whatever the paths lead to by then.
struct Moved {
    QString from, pathInTrash;
    Held files, records;
    QByteArray name; // empty: where it went isn't known
    struct stat item {}, parent {};
};

// One handle for each folder, however many files go into it.
struct Handles {
    std::vector<Held> held;
    Held keep(SafeFile::Folder folder) {
        struct stat mine {}, theirs {};
        if (!folder || ::fstat(folder.fd(), &mine) != 0)
            return {};
        for (const Held &other : held)
            if (::fstat(other->fd(), &theirs) == 0 && theirs.st_dev == mine.st_dev && theirs.st_ino == mine.st_ino)
                return other;
        held.push_back(std::make_shared<const SafeFile::Folder>(std::move(folder)));
        return held.back();
    }
};

// The files and info folders of the trash held, if all three are the user's.
bool usable(const SafeFile::Folder &trash, Handles &handles, Moved *moved) {
    if (!usersAlone(trash))
        return false;
    SafeFile::Folder files = subfolder(trash, "files"), records = subfolder(trash, "info");
    if (!usersAlone(files) || !usersAlone(records))
        return false;
    moved->files = handles.keep(std::move(files));
    moved->records = handles.keep(std::move(records));
    return moved->files && moved->records;
}

// The trash of the FreeDesktop specification, moved into from parent's handle:
// the user's own for what is on the same filesystem as it, else the one at the
// top of the drive.
bool toTrash(const SafeFile::Folder &parent, const QByteArray &leaf, Handles &handles, Moved *moved) {
    struct stat info {};
    const QString real = SafeFile::realPath(parent.fd());
    if (real.isEmpty())
        return false;
    const QString mount = Drive::mountOf(real);
    const QString data = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    QDir().mkpath(data);
    QString recorded = (real == "/" ? QString() : real) + "/" + QFile::decodeName(leaf);
    const SafeFile::Folder home = openFolder(data);
    if (home && ::fstat(home.fd(), &info) == 0 && info.st_dev == moved->parent.st_dev
        && Drive::mountOf(SafeFile::realPath(home.fd())) == mount) {
        if (!usable(subfolder(home, "Trash"), handles, moved))
            return false;
    } else {
        const SafeFile::Folder top = openFolder(mount);
        if (!top || ::fstat(top.fd(), &info) != 0 || info.st_dev != moved->parent.st_dev)
            return false;
        const QByteArray uid = QByteArray::number(::getuid());
        const SafeFile::Folder shared(::openat(top.fd(), ".Trash", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        const bool inShared = shared && ::fstat(shared.fd(), &info) == 0 && (info.st_mode & S_ISVTX)
            && usable(subfolder(shared, uid), handles, moved);
        if (!inShared && !usable(subfolder(top, ".Trash-" + uid), handles, moved))
            return false;
        recorded = recorded.mid(mount.endsWith('/') ? mount.size() : mount.size() + 1);
    }
    const QByteArray record = "[Trash Info]\nPath=" + QUrl::toPercentEncoding(recorded, "/")
        + "\nDeletionDate=" + QDateTime::currentDateTime().toString("yyyy-MM-ddThh:mm:ss").toLatin1() + "\n";
    for (int i = 1; i < 10000; ++i) {
        // Room left for ".trashinfo" within the 255 bytes a name may have.
        const QByteArray name = leaf.left(230) + (i > 1 ? "." + QByteArray::number(i) : QByteArray());
        // The record first, which is what claims the name.
        if (!SafeFile::create(*moved->records, name + ".trashinfo", record)) {
            if (errno == EEXIST)
                continue;
            return false;
        }
        if (SafeFile::moveNew(parent, leaf, *moved->files, name)) {
            if (::fstatat(moved->files->fd(), name.constData(), &moved->item, AT_SYMLINK_NOFOLLOW) == 0)
                moved->name = name;
            moved->pathInTrash = SafeFile::realPath(moved->files->fd()) + "/" + QFile::decodeName(name);
            return true;
        }
        const bool taken = errno == EEXIST || errno == ENOTEMPTY;
        ::unlinkat(moved->records->fd(), (name + ".trashinfo").constData(), 0);
        if (!taken)
            return false;
    }
    return false;
}

// Whether what is at moved's place in the trash is still what was put there.
bool stillThere(const Moved &moved) {
    struct stat now {};
    return !moved.name.isEmpty() && ::fstatat(moved.files->fd(), moved.name.constData(), &now, AT_SYMLINK_NOFOLLOW) == 0
        && now.st_dev == moved.item.st_dev && now.st_ino == moved.item.st_ino;
}

void forget(const Moved &moved) {
    if (moved.records)
        ::unlinkat(moved.records->fd(), (moved.name + ".trashinfo").constData(), 0);
}

bool moveOne(const QString &path, const QStringList &roots, const Trash::Mover &mover, Handles &handles,
             Moved *moved) {
    const qsizetype slash = path.lastIndexOf('/');
    const SafeFile::Folder parent = SafeFile::openInside(path.left(std::max<qsizetype>(slash, 1)), roots);
    if (!parent || ::fstat(parent.fd(), &moved->parent) != 0)
        return false;
    const QByteArray leaf = QFile::encodeName(path.mid(slash + 1));
    moved->from = path;
    if (!mover)
        return toTrash(parent, leaf, handles, moved);
    // A mover takes a path: a test's. Held until compared, so its number can't
    // be another's.
    const SafeFile::Folder item(::openat(parent.fd(), leaf.constData(), O_PATH | O_NOFOLLOW | O_CLOEXEC));
    QString &trashed = moved->pathInTrash;
    if (!item || ::fstat(item.fd(), &moved->item) != 0 || !mover(path, &trashed))
        return false;
    if (trashed.isEmpty())
        return true;
    const QString record = infoFile(trashed);
    moved->files = handles.keep(openFolder(trashed.left(trashed.lastIndexOf('/'))));
    if (!record.isEmpty())
        moved->records = handles.keep(openFolder(record.left(record.lastIndexOf('/'))));
    moved->name = QFile::encodeName(trashed.mid(trashed.lastIndexOf('/') + 1));
    // Something else arriving stays in the trash, where it can be restored.
    return moved->files && stillThere(*moved);
}

// Back where it came from, if it is still what went and that folder is still
// the one it went from. Never onto another file.
bool putBack(const Moved &moved, const QStringList &roots) {
    const qsizetype slash = moved.from.lastIndexOf('/');
    const SafeFile::Folder parent = SafeFile::openInside(moved.from.left(std::max<qsizetype>(slash, 1)), roots);
    struct stat now {};
    if (!parent || ::fstat(parent.fd(), &now) != 0 || now.st_dev != moved.parent.st_dev
        || now.st_ino != moved.parent.st_ino || !stillThere(moved)
        || !SafeFile::moveNew(*moved.files, moved.name, parent, QFile::encodeName(moved.from.mid(slash + 1))))
        return false;
    forget(moved);
    return true;
}

// Tries the trash on an empty file of our own, so a drive without one is
// found before anything of the user's is touched.
bool trashWorks(const QString &directory, const QStringList &roots, const Trash::Mover &mover) {
    QTemporaryFile probe(directory + "/.echo-torrent-trash-check-XXXXXX");
    probe.setAutoRemove(false);
    if (!probe.open())
        return false;
    const QString path = probe.fileName();
    probe.close();
    const SafeFile::Folder parent = SafeFile::openInside(directory, roots);
    Handles handles;
    Moved moved;
    const bool went = moveOne(path, roots, mover, handles, &moved);
    // Only ever our own empty probe and its record.
    if (!went) {
        if (parent)
            ::unlinkat(parent.fd(), QFile::encodeName(path.mid(path.lastIndexOf('/') + 1)).constData(), 0);
    } else if (stillThere(moved)) {
        ::unlinkat(moved.files->fd(), moved.name.constData(), 0);
        forget(moved);
    }
    return went;
}

} // namespace

bool Trash::safeRelative(const QString &path) {
    if (path.isEmpty() || path.contains(QChar(0)))
        return false;
    for (const QString &part : path.split('/'))
        if (part.isEmpty() || part == "." || part == "..")
            return false;
    return true;
}

bool Trash::move(const QString &path, const QStringList &roots, const Mover &mover, QString *pathInTrash) {
    Handles handles;
    Moved moved;
    if (!moveOne(path, roots, mover, handles, &moved))
        return false;
    if (pathInTrash)
        *pathInTrash = moved.pathInTrash;
    return true;
}

Trash::Result Trash::files(const QString &directory, const QString &name, const QStringList &files,
                           const Mover &mover, bool expectData, const QStringList &roots) {
    const QString root = QFileInfo(directory).canonicalFilePath();
    if (root.isEmpty())
        return {false, tr("The folder isn't there: %1").arg(directory)};
    const QStringList within = roots.isEmpty() ? QStringList{root} : roots;
    if (const SafeFile::Folder held = SafeFile::openInside(root, within); !held)
        return {false, tr("The torrent's folder leads elsewhere, so nothing was removed")};

    // What is on disk of the torrent's files, partial ones included.
    QStringList present;
    bool folder = !files.isEmpty();
    for (const QString &file : files) {
        if (!safeRelative(file) || !safeRelative(name) || name.contains('/'))
            return {false, tr("The torrent names a file outside its folder, so nothing was removed")};
        if (!file.startsWith(name + "/"))
            folder = false;
        for (const QString &suffix : {QString(), QString(".part")}) {
            const QFileInfo info(root + "/" + file + suffix);
            if (!info.exists() && !info.isSymLink())
                continue;
            // A linked folder on the way down could be anyone's.
            if (info.dir().canonicalPath() != info.dir().absolutePath())
                return {false, tr("The torrent's folder leads elsewhere, so nothing was removed")};
            if (info.isDir() && !info.isSymLink())
                return {false, tr("The files aren't as the torrent describes, so nothing was removed")};
            present << info.filePath();
        }
    }
    if (present.isEmpty()) {
        if (expectData)
            return {false, tr("The files aren't where the torrent says, so nothing was removed")};
        return {true, {}};
    }

    // The whole folder, when it holds only what the torrent put there.
    QStringList items = present;
    const QFileInfo top(root + "/" + name);
    // The torrent's own folders: those on the way to one of its files.
    QSet<QString> folders;
    if (folder && top.isDir() && !top.isSymLink()) {
        for (const QString &file : std::as_const(present))
            for (QString up = QFileInfo(file).path(); up.size() >= top.filePath().size(); up = QFileInfo(up).path())
                folders.insert(up);
        const QSet<QString> ours(present.cbegin(), present.cend());
        bool only = top.isReadable();
        QDirIterator walk(top.filePath(), QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                          QDirIterator::Subdirectories);
        while (walk.hasNext() && only) {
            const QString found = walk.next();
            const QFileInfo entry = walk.fileInfo();
            const QString leaf = walk.fileName();
            // A folder of the user's, even an empty one, is theirs; so is a link.
            only = entry.isDir() && !entry.isSymLink()
                ? folders.contains(found) && entry.isReadable()
                : ours.contains(found) || leaf == ".DS_Store" || leaf == "Thumbs.db";
        }
        if (only)
            items = {top.filePath()};
    }

    if (!trashWorks(root, within, mover))
        return {false, tr("This drive has no usable trash, so the files were kept and the torrent stays in the list")};

    Handles handles;
    std::vector<Moved> gone;
    for (const QString &item : std::as_const(items)) {
        Moved moved;
        if (moveOne(item, within, mover, handles, &moved)) {
            gone.push_back(std::move(moved));
            continue;
        }
        bool restored = true;
        for (const Moved &earlier : gone)
            restored = putBack(earlier, within) && restored;
        return {false, restored ? tr("Couldn't move the files to the trash, so they were kept")
                                : tr("Couldn't move every file to the trash. Some are there now; none were deleted")};
    }

    // The torrent's folders left empty by that. rmdir refuses anything with
    // something in it.
    if (items != QStringList{top.filePath()}) {
        QStringList empty = folders.values();
        std::sort(empty.begin(), empty.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
        for (const QString &path : std::as_const(empty))
            QDir().rmdir(path);
    }
    return {true, {}};
}
