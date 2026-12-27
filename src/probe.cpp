#include "probe.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QSet>
#include <QtEndian>

#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace {

// Files under /proc report no size, so they are read to the end.
QByteArray slurp(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString linkTarget(const QString &path) {
    char buffer[4096];
    const ssize_t length = ::readlink(QFile::encodeName(path).constData(), buffer, sizeof buffer);
    return length > 0 ? QFile::decodeName(QByteArray(buffer, length)) : QString();
}

// "0100007F:CB4F" as the kernel prints it: the address in host-order words.
bool parseEndpoint(const QByteArray &text, QHostAddress *address, int *port) {
    const QList<QByteArray> parts = text.split(':');
    if (parts.size() != 2)
        return false;
    bool ok = false;
    *port = parts[1].toInt(&ok, 16);
    const QByteArray hex = parts[0];
    if (!ok || (hex.size() != 8 && hex.size() != 32))
        return false;
    Q_IPV6ADDR bytes{};
    quint32 v4 = 0;
    for (int i = 0; i < hex.size() / 8; ++i) {
        const quint32 word = hex.mid(i * 8, 8).toUInt(&ok, 16);
        if (!ok)
            return false;
        v4 = word;
        // The words are native integers holding network-order bytes.
        memcpy(&bytes[i * 4], &word, 4);
    }
    if (hex.size() == 8)
        address->setAddress(qFromBigEndian(v4));
    else
        address->setAddress(bytes);
    return true;
}

bool serves(const QString &entry, const QString &configDir) {
    const QList<QByteArray> arguments = slurp("/proc/" + entry + "/cmdline").split('\0');
    if (arguments.isEmpty() || QFileInfo(QFile::decodeName(arguments[0])).fileName() != "echo-torrent-engine")
        return false;
    for (int i = 1; i + 1 < arguments.size(); ++i) {
        if ((arguments[i] == "-g" || arguments[i] == "--config-dir")
            && QDir::cleanPath(QFile::decodeName(arguments[i + 1])) == configDir)
            return true;
    }
    return false;
}

} // namespace

namespace Probe {

qint64 findDaemon(const QString &configDir, qint64 likely) {
    const QString wanted = QDir::cleanPath(configDir);
    if (likely > 0 && serves(QString::number(likely), wanted))
        return likely;
    const QStringList entries = QDir("/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool number = false;
        const qint64 pid = entry.toLongLong(&number);
        if (number && serves(entry, wanted))
            return pid;
    }
    return 0;
}

ProcessSample sample(qint64 pid) {
    ProcessSample result;
    if (pid <= 0)
        return result;
    const QString base = "/proc/" + QString::number(pid);
    const QByteArray stat = slurp(base + "/stat");
    // The fields after the command name, which may itself hold spaces.
    const QList<QByteArray> fields = stat.mid(stat.lastIndexOf(')') + 2).split(' ');
    if (fields.size() < 20 || fields[0] == "Z" || fields[0] == "X")
        return result;
    result.alive = true;
    const double uptime = slurp("/proc/uptime").split(' ').value(0).toDouble();
    const long ticks = ::sysconf(_SC_CLK_TCK);
    if (ticks > 0 && uptime > 0)
        result.ageMs = qint64((uptime - double(fields[19].toLongLong()) / ticks) * 1000);
    for (const QByteArray &line : slurp(base + "/io").split('\n'))
        if (line.startsWith("write_bytes:"))
            result.writeBytes = line.mid(12).trimmed().toLongLong();
    const QStringList tasks = QDir(base + "/task").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &task : tasks) {
        const QByteArray state = slurp(base + "/task/" + task + "/stat");
        if (state.mid(state.lastIndexOf(')') + 2, 1) == "D")
            result.diskWait = true;
    }
    return result;
}

QList<OpenFile> writingFiles(qint64 pid, const QString &directory) {
    QList<OpenFile> files;
    const QString base = "/proc/" + QString::number(pid);
    const QString prefix = QDir::cleanPath(directory) + "/";
    const QStringList descriptors = QDir(base + "/fd").entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot);
    for (const QString &fd : descriptors) {
        const QString path = linkTarget(base + "/fd/" + fd);
        if (!path.startsWith(prefix))
            continue;
        int flags = 0;
        for (const QByteArray &line : slurp(base + "/fdinfo/" + fd).split('\n'))
            if (line.startsWith("flags:"))
                flags = line.mid(6).trimmed().toInt(nullptr, 8);
        if ((flags & O_ACCMODE) == O_RDONLY)
            continue;
        struct stat info {};
        if (::stat(QFile::encodeName(path).constData(), &info) == 0 && S_ISREG(info.st_mode))
            files << OpenFile{path, qint64(info.st_size), qint64(info.st_blocks) * 512};
    }
    return files;
}

namespace {

// The local end of every internet socket the process has; false if any of it
// couldn't be read, which is not the same as there being none.
bool localEndpoints(qint64 pid, QList<std::pair<QHostAddress, int>> *found) {
    if (pid <= 0)
        return false;
    const QString base = "/proc/" + QString::number(pid);
    DIR *descriptors = ::opendir(QFile::encodeName(base + "/fd").constData());
    if (!descriptors)
        return false;
    QSet<QByteArray> inodes;
    bool listed = true;
    for (;;) {
        errno = 0;
        const dirent *entry = ::readdir(descriptors);
        if (!entry) {
            listed = errno == 0;
            break;
        }
        const QString target = linkTarget(base + "/fd/" + QString::fromLatin1(entry->d_name));
        if (target.startsWith("socket:["))
            inodes << target.mid(8, target.size() - 9).toLatin1();
    }
    ::closedir(descriptors);
    for (const char *table : {"tcp", "tcp6", "udp", "udp6"}) {
        QFile file(base + "/net/" + table);
        if (!file.open(QIODevice::ReadOnly)) {
            // A kernel without IPv6 has no table for it.
            if (QByteArray(table).endsWith('6') && !file.exists())
                continue;
            return false;
        }
        const QList<QByteArray> lines = file.readAll().split('\n');
        if (lines.size() < 2) // not even its heading
            return false;
        for (const QByteArray &line : lines) {
            const QList<QByteArray> fields = line.simplified().split(' ');
            if (fields.size() < 10 || !inodes.contains(fields[9]))
                continue;
            QHostAddress address;
            int port = 0;
            if (!parseEndpoint(fields[1], &address, &port))
                return false;
            found->append({address, port});
        }
    }
    return listed;
}

} // namespace

Sockets sockets(qint64 pid, int peerPort, const QString &bindV4, const QString &bindV6) {
    QList<std::pair<QHostAddress, int>> open;
    Sockets result;
    result.read = localEndpoints(pid, &open);
    const QHostAddress v4(bindV4), v6(bindV6);
    bool served = false, onLoopback = false;
    for (const auto &[address, port] : std::as_const(open)) {
        if (address.isEqual(v4, QHostAddress::ConvertV4MappedToIPv4))
            served = served || port == peerPort;
        else if (address.isEqual(v6, QHostAddress::StrictConversion))
            continue;
        else if (!address.isLoopback())
            return {Tie::Exposed, result.read}; // a wildcard, or some other address
        else
            onLoopback = onLoopback || port == peerPort;
    }
    result.served = served;
    if (result.read && served && !onLoopback)
        result.tie = Tie::Tied;
    return result;
}

namespace {

// A disk or partition under /sys/dev/block, and whatever it is built on.
bool fixedBlock(const QString &device, int depth) {
    if (device.isEmpty() || depth > 4 || device.contains("/usb"))
        return false;
    const QStringList under = QDir(device + "/slaves").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &one : under)
        if (!fixedBlock(QFileInfo(device + "/slaves/" + one).canonicalFilePath(), depth + 1))
            return false;
    // Built on others (LUKS, RAID): they decide. A partition's disk has the flag.
    if (!under.isEmpty())
        return true;
    const QString disk = QFile::exists(device + "/partition") ? QFileInfo(device).path() : device;
    return slurp(disk + "/removable").trimmed() == "0";
}

} // namespace

bool fixedDisk(const QString &mountPoint, const QString &mountTable, const QString &sysDevices) {
    QByteArray numbers, type, source;
    for (const QByteArray &line : slurp(mountTable).split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        const qsizetype dash = fields.indexOf("-");
        // The last mount on a point is the one in sight.
        if (dash > 4 && fields.size() > dash + 2 && QFile::decodeName(fields[4]) == mountPoint) {
            numbers = fields[2];
            type = fields[dash + 1];
            source = fields[dash + 2];
        }
    }
    static const QList<QByteArray> network{"nfs", "nfs4", "cifs", "smb3", "fuse.sshfs"};
    if (network.contains(type))
        return true;
    // btrfs and the like give a number of their own: the device's is asked.
    struct stat info {};
    if (numbers.startsWith("0:") && source.startsWith("/dev/")
        && ::stat(source.constData(), &info) == 0 && S_ISBLK(info.st_mode))
        numbers = QByteArray::number(major(info.st_rdev)) + ':' + QByteArray::number(minor(info.st_rdev));
    return !numbers.isEmpty()
        && fixedBlock(QFileInfo(sysDevices + "/" + QString::fromLatin1(numbers)).canonicalFilePath(), 0);
}

QStringList mountPoints() {
    QStringList points;
    for (const QByteArray &line : slurp("/proc/self/mountinfo").split('\n')) {
        const QList<QByteArray> fields = line.split(' ');
        if (fields.size() < 5)
            continue;
        // Spaces and the like are written as \040.
        const QByteArray escaped = fields[4];
        QByteArray path;
        for (qsizetype i = 0; i < escaped.size(); ++i) {
            if (escaped[i] == '\\' && i + 3 < escaped.size()) {
                path += char(escaped.mid(i + 1, 3).toInt(nullptr, 8));
                i += 3;
            } else {
                path += escaped[i];
            }
        }
        points << QFile::decodeName(path);
    }
    return points;
}

QString requiredMount(const QString &folder) {
    const QStringList parts = QDir::cleanPath(folder).split('/', Qt::SkipEmptyParts);
    qsizetype depth = 0;
    if (parts.size() >= 4 && parts[0] == "run" && parts[1] == "media")
        depth = 4;
    else if (parts.size() >= 2 && (parts[0] == "media" || parts[0] == "mnt"))
        depth = 2;
    return depth ? "/" + parts.mid(0, depth).join('/') : QString();
}

} // namespace Probe
