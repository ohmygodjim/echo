#include "drive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSocketNotifier>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace Drive {

namespace {

// Spaces and the like are written as \040.
QString unescape(const QByteArray &escaped) {
    QByteArray text;
    for (qsizetype i = 0; i < escaped.size(); ++i) {
        if (escaped[i] == '\\' && i + 3 < escaped.size()) {
            text += char(escaped.mid(i + 1, 3).toInt(nullptr, 8));
            i += 3;
        } else {
            text += escaped[i];
        }
    }
    return QFile::decodeName(text);
}

struct Entry {
    QString point, type, source, root;
    QByteArray device; // "major:minor"
    bool readOnly = false;
    bool found = false;
    int id = 0;
};

// The last entry for a point is the one on top.
QList<Entry> table(const QString &mountinfo) {
    QList<Entry> entries;
    QFile file(mountinfo);
    if (!file.open(QIODevice::ReadOnly))
        return entries;
    for (const QByteArray &line : file.readAll().split('\n')) {
        const qsizetype dash = line.indexOf(" - ");
        if (dash < 0)
            continue;
        const QList<QByteArray> before = line.left(dash).split(' ');
        const QList<QByteArray> after = line.mid(dash + 3).split(' ');
        if (before.size() < 6 || after.size() < 3)
            continue;
        Entry e;
        e.id = before[0].toInt();
        e.device = before[2];
        e.root = unescape(before[3]);
        e.point = unescape(before[4]);
        e.type = QString::fromLatin1(after[0]);
        e.source = unescape(after[1]);
        // errors=remount-ro turns a failing drive read-only in the superblock.
        e.readOnly = before[5].split(',').contains("ro") || after[2].split(',').contains("ro");
        e.found = true;
        entries << e;
    }
    // A folder bound onto itself is no drive: the engine's unit has that where
    // a drive that is away would be (ReadWritePaths on its empty mount folder).
    QList<Entry> mounts;
    for (const Entry &e : std::as_const(entries)) {
        Entry under;
        for (const Entry &other : std::as_const(entries))
            if (other.point != e.point && other.point.size() >= under.point.size()
                && e.point.startsWith(other.point == "/" ? other.point : other.point + "/"))
                under = other;
        const QString below = e.point.mid(under.point == "/" ? 0 : under.point.size());
        if (!under.found || e.device != under.device || e.root != (under.root == "/" ? QString() : under.root) + below)
            mounts << e;
    }
    return mounts;
}

// btrfs numbers its mounts itself (0:N): the device is the one the source names.
// Looked up in /sys, which is there where /dev has no drives.
QByteArray blockOf(const QByteArray &number, const QString &source) {
    if (!number.startsWith("0:"))
        return number;
    QString name = QFileInfo(source).canonicalFilePath();
    name = QFileInfo(name.isEmpty() ? source : name).fileName();
    const QDir classes(places.classes);
    const auto read = [&classes](const QString &file) {
        QFile f(classes.filePath(file));
        return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed() : QByteArray();
    };
    if (source.startsWith("/dev/mapper/"))
        for (const QString &entry : classes.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
            if (read(entry + "/dm/name") == QFile::encodeName(source.mid(12)))
                name = entry;
    return read(name + "/dev");
}

QString uuidOf(const QByteArray &device) {
    const QList<QByteArray> parts = device.split(':');
    if (parts.size() != 2)
        return {};
    const dev_t wanted = makedev(parts[0].toUInt(), parts[1].toUInt());
    const QDir links(places.byUuid);
    for (const QString &name : links.entryList(QDir::System | QDir::Files | QDir::NoDotAndDotDot)) {
        struct stat info {};
        if (::stat(QFile::encodeName(links.filePath(name)).constData(), &info) == 0 && S_ISBLK(info.st_mode)
            && info.st_rdev == wanted)
            return name;
    }
    // The engine's unit has the links but not the devices they lead to: told
    // apart by the kernel's name for the device instead.
    const QString kernel = QFileInfo(places.devices + "/" + QString::fromLatin1(device)).symLinkTarget();
    for (const QString &name : links.entryList(QDir::System | QDir::Files | QDir::NoDotAndDotDot)) {
        if (!kernel.isEmpty()
            && QFileInfo(QFileInfo(links.filePath(name)).symLinkTarget()).fileName() == QFileInfo(kernel).fileName())
            return name;
    }
    return {};
}

// Plugged in, but udev hasn't read its file system yet. Where udev's records
// can't be seen at all (the engine's unit), there is nothing to wait for.
bool stillBeingRead(const QByteArray &device) {
    return QFileInfo::exists(places.udev) && !QFileInfo::exists(places.udev + "/b" + QString::fromLatin1(device));
}

} // namespace

Mount at(const QString &point, const QString &mountinfo) {
    Mount mount;
    if (point.isEmpty()) {
        mount.present = mount.usable = true;
        return mount;
    }
    Entry top;
    for (const Entry &e : table(mountinfo))
        if (e.point == point)
            top = e;
    if (!top.found)
        return mount;
    mount.present = true;
    mount.type = top.type;
    mount.id = top.id;
    mount.device = QString::fromLatin1(top.device);
    mount.source = top.source;
    // A block device that has been pulled out leaves its mount behind for a
    // moment; its entry under /sys is gone at once.
    const bool block = top.source.startsWith("/dev/");
    const QByteArray device = block ? blockOf(top.device, top.source) : top.device;
    const bool there = !block || (!device.isEmpty()
                                  && QFileInfo::exists(places.devices + "/" + QString::fromLatin1(device)));
    mount.block = QString::fromLatin1(device);
    mount.usable = there && !top.readOnly;
    // Until then nothing tells it: its device's name may have been another
    // drive's, and so may a link udev has yet to renew.
    if (there && block) {
        mount.unread = stillBeingRead(device);
        if (mount.unread)
            return mount;
        mount.uuid = uuidOf(device);
    }
    if (mount.uuid.isEmpty())
        mount.uuid = top.type + ":" + top.source;
    return mount;
}

QString mountOf(const QString &path, const QString &mountinfo) {
    const QString clean = QDir::cleanPath(path);
    QString best;
    for (const Entry &e : table(mountinfo))
        if ((clean == e.point || e.point == "/" || clean.startsWith(e.point + "/")) && e.point.size() > best.size())
            best = e.point;
    return best;
}

bool typeLacksSparse(const QString &type) {
    // fuseblk may be exfat-fuse; filling where it isn't needed only takes time.
    return type == "exfat" || type == "vfat" || type == "msdos" || type == "hfs" || type == "hfsplus"
        || type == "fuseblk" || type == "fuse.exfat";
}

} // namespace Drive

MountWatcher::MountWatcher(QObject *parent) : QObject(parent) {
    m_table = ::open("/proc/self/mountinfo", O_RDONLY | O_CLOEXEC);
    if (m_table < 0)
        return;
    // A change to the mount table arrives as an exceptional condition.
    auto *notifier = new QSocketNotifier(m_table, QSocketNotifier::Exception, this);
    connect(notifier, &QSocketNotifier::activated, this, &MountWatcher::changed);
}

MountWatcher::~MountWatcher() {
    if (m_table >= 0)
        ::close(m_table);
}
