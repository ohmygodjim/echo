#include "holders.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>

#include "drive.h"

#include <sys/stat.h>
#include <sys/sysmacros.h>

namespace Holders {
namespace {

QString nameOf(const QString &process) {
    QFile file(process + "/comm");
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()).trimmed() : QString();
}

QList<qint64> processes() {
    QList<qint64> pids;
    for (const QString &entry : QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool number = false;
        const qint64 pid = entry.toLongLong(&number);
        if (number)
            pids << pid;
    }
    return pids;
}

// An open descriptor, a working folder or a root, through its /proc link.
bool leadsThere(const QString &link, dev_t device, const QString &mount) {
    const QByteArray path = QFile::encodeName(link);
    struct stat info {};
    if (::stat(path.constData(), &info) == 0 && info.st_dev == device)
        return true;
    // Some filesystems report another number for their files.
    const QString target = QFile::symLinkTarget(link);
    return !mount.isEmpty() && (target == mount || target.startsWith(mount + "/"));
}

bool mapped(const QString &process, dev_t device) {
    QFile maps(process + "/maps");
    if (!maps.open(QIODevice::ReadOnly))
        return false;
    for (const QByteArray &line : maps.readAll().split('\n')) {
        const QList<QByteArray> fields = line.simplified().split(' ');
        if (fields.size() < 5)
            continue;
        const QList<QByteArray> numbers = fields[3].split(':');
        if (numbers.size() == 2 && fields[4] != "0"
            && makedev(numbers[0].toUInt(nullptr, 16), numbers[1].toUInt(nullptr, 16)) == device)
            return true;
    }
    return false;
}

dev_t numberOf(const QString &device) {
    const QStringList parts = device.split(':');
    return parts.size() == 2 ? makedev(parts[0].toUInt(), parts[1].toUInt()) : 0;
}

// The whole disks under a block device, by their folders in /sys.
QSet<QString> disksUnder(const QString &folder, int depth = 0) {
    if (folder.isEmpty() || depth > 8)
        return {};
    const QDir slaves(folder + "/slaves");
    const QStringList under = slaves.entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
    if (!under.isEmpty()) {
        QSet<QString> disks;
        for (const QString &slave : under)
            disks += disksUnder(QFileInfo(slaves.filePath(slave)).canonicalFilePath(), depth + 1);
        return disks;
    }
    return {QFileInfo::exists(folder + "/partition") ? QFileInfo(folder).path() : folder};
}

// A mount's device in /sys. btrfs numbers its mounts itself: by the source then.
QString sysFolder(const QByteArray &device, const QByteArray &source, const QString &sysDevices) {
    QByteArray number = device;
    struct stat info {};
    if (number.startsWith("0:")) {
        if (!source.startsWith("/dev/") || ::stat(source.constData(), &info) != 0 || !S_ISBLK(info.st_mode))
            return {};
        number = QByteArray::number(major(info.st_rdev)) + ':' + QByteArray::number(minor(info.st_rdev));
    }
    return QFileInfo(sysDevices + "/" + QString::fromLatin1(number)).canonicalFilePath();
}

// The mount table writes spaces and the like as \040.
QString unescaped(const QByteArray &field) {
    QByteArray out;
    for (qsizetype i = 0; i < field.size(); ++i) {
        if (field[i] == '\\' && i + 3 < field.size()) {
            out += char(field.mid(i + 1, 3).toInt(nullptr, 8));
            i += 3;
        } else {
            out += field[i];
        }
    }
    return QString::fromUtf8(out);
}

} // namespace

QStringList sameDisk(const QString &device, const QString &mountTable, const QString &sysDevices) {
    const QSet<QString> disks = disksUnder(sysFolder(device.toLatin1(), {}, sysDevices));
    QStringList names;
    QFile table(mountTable);
    if (disks.isEmpty() || !table.open(QIODevice::ReadOnly))
        return names;
    for (const QByteArray &line : table.readAll().split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        const qsizetype dash = fields.indexOf("-");
        if (dash < 0 || dash + 2 >= fields.size() || fields.size() < 5)
            continue;
        if (!disksUnder(sysFolder(fields[2], fields[dash + 2], sysDevices)).intersects(disks))
            continue;
        const QString point = unescaped(fields[4]);
        const QString name = point == "/" ? point : QFileInfo(point).fileName();
        if (!names.contains(name))
            names << name;
    }
    return names;
}

QList<Holder> of(const QString &device, const QString &mount) {
    const dev_t wanted = numberOf(device);
    QList<Holder> holders;
    for (const qint64 pid : processes()) {
        const QString process = "/proc/" + QString::number(pid);
        bool holds = leadsThere(process + "/cwd", wanted, mount) || leadsThere(process + "/root", wanted, mount)
            || mapped(process, wanted);
        const QDir open(process + "/fd");
        for (const QString &fd : open.entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot)) {
            if (holds)
                break;
            holds = leadsThere(open.filePath(fd), wanted, mount);
        }
        if (holds)
            holders << Holder{pid, nameOf(process)};
    }
    return holders;
}

QList<Holder> mounting(const QString &device) {
    const QByteArray wanted = device.toLatin1();
    QList<Holder> holders;
    for (const qint64 pid : processes()) {
        const QString process = "/proc/" + QString::number(pid);
        QFile table(process + "/mountinfo");
        if (!table.open(QIODevice::ReadOnly))
            continue;
        for (const QByteArray &line : table.readAll().split('\n'))
            if (line.split(' ').value(2) == wanted) {
                holders << Holder{pid, nameOf(process)};
                break;
            }
    }
    return holders;
}

} // namespace Holders
