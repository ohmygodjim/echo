#include "rootside.h"

#include "appnames.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace RootSide {

namespace {

class Text {
    Q_DECLARE_TR_FUNCTIONS(Text)

public:
    static QString badName() { return tr("That isn't an interface name"); }
    static QString notTunnel() { return tr("That interface isn't a VPN tunnel"); }
};

} // namespace

bool validInterfaceName(const QString &name) {
    static const QRegularExpression whole("\\A[A-Za-z0-9_=+.-]{1,15}\\z");
    return whole.match(name).hasMatch() && name != "." && name != ".." && !name.startsWith('-');
}

bool validFolder(const QString &path) {
    if (path.size() < 2 || path.toUtf8().size() > 4095 || !path.startsWith('/') || path != QDir::cleanPath(path))
        return false;
    for (const QChar c : path)
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format)
            return false;
    for (const QString &part : path.mid(1).split('/'))
        if (part.startsWith('.'))
            return false;
    return true;
}

QString interfaceProblem(const QString &name, const QString &sysClassNet) {
    if (!validInterfaceName(name))
        return Text::badName();
    const QString base = sysClassNet + "/" + name;
    if (!QFile::exists(base))
        return {};
    QFile uevent(base + "/uevent");
    if (uevent.open(QIODevice::ReadOnly)) {
        const QByteArrayList lines = uevent.read(4096).split('\n');
        // ovpn: OpenVPN with its data channel in the kernel.
        if (lines.contains("DEVTYPE=wireguard") || lines.contains("DEVTYPE=ovpn"))
            return {};
    }
    // A tun device says which of the two it is: IFF_TUN carries IP packets,
    // IFF_TAP whole frames.
    QFile flags(base + "/tun_flags");
    if (flags.open(QIODevice::ReadOnly) && (flags.read(32).trimmed().toInt(nullptr, 16) & 0x3) == 0x1)
        return {};
    return Text::notTunnel();
}

namespace {

QStringList folders(const QString &downloadDir, bool films, const QString &filmsDir) {
    if (!validFolder(downloadDir) || (films && !validFolder(filmsDir)))
        return {};
    QStringList arguments{"--downloads=" + downloadDir};
    if (films)
        arguments << "--films=" + filmsDir;
    return arguments;
}

} // namespace

QStringList setupArguments(const QString &interface, const QString &downloadDir, bool films, const QString &filmsDir) {
    const QStringList chosen = folders(downloadDir, films, filmsDir);
    if (!validInterfaceName(interface) || chosen.isEmpty())
        return {};
    return QStringList{"setup", "--interface=" + interface} + chosen;
}

QStringList approveArguments(const QString &interface) {
    if (!validInterfaceName(interface))
        return {};
    return {"approve", "--interface=" + interface};
}

QStringList foldersArguments(const QString &downloadDir, bool films, const QString &filmsDir) {
    const QStringList chosen = folders(downloadDir, films, filmsDir);
    if (chosen.isEmpty())
        return {};
    return QStringList{"folders"} + chosen;
}

TunnelRecord readTunnelRecord(const QByteArray &json) {
    TunnelRecord record;
    if (json.size() > 65536)
        return record;
    const QJsonObject object = QJsonDocument::fromJson(json).object();
    if (object.value("schema").toInt() != 1)
        return record;
    record.interface = object.value("name").toString();
    record.kind = object.value("kind").toString();
    record.ifindex = object.value("ifindex").toInt(-1);
    record.v4 = object.value("v4").toString();
    record.state = object.value("state").toString();
    static const QRegularExpression id("\\A[0-9a-f]{32}\\z");
    if (const QString said = object.value("invocation").toString(); id.match(said).hasMatch())
        record.invocation = said;
    for (const QJsonValue &server : object.value("dns").toArray())
        record.dns << server.toString();
    const QHostAddress address(record.v4);
    // Anything but a plain yes or no is no proof either way.
    record.identity = object.value("identity").toString();
    record.reason = object.value("reason").toString().left(300);
    if (const QJsonValue table = object.value("table"); table.isBool())
        record.table = table.toBool() ? Lock::Check::Passed : Lock::Check::Failed;
    record.valid = validInterfaceName(record.interface)
        && (record.kind == "wireguard" || record.kind == "ovpn" || record.kind == "tun")
        && (record.ifindex == 0 ? record.v4.isEmpty()
                              : record.ifindex > 0 && address.protocol() == QAbstractSocket::IPv4Protocol)
        && (record.state == "locked" || record.state == "failed");
    return record;
}

QByteArray readRecordFile(const QString &path, uid_t owner) {
    const auto kept = [owner](const struct stat &info) {
        return info.st_uid == owner && !(info.st_mode & (S_IWGRP | S_IWOTH));
    };
    struct stat folder {};
    if (::lstat(QFile::encodeName(QFileInfo(path).path()).constData(), &folder) != 0 || !S_ISDIR(folder.st_mode)
        || !kept(folder))
        return {};
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return {};
    QByteArray data;
    struct stat info {};
    if (::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && kept(info) && info.st_size <= 65536) {
        data.resize(65536);
        const ssize_t got = ::read(fd, data.data(), size_t(data.size()));
        data.truncate(std::max<ssize_t>(got, 0));
    }
    ::close(fd);
    return data;
}

UnitState parseUnits(const QByteArray &shown, const QString &engine, const QString &watcher) {
    UnitState state;
    QHash<QString, QString> unit;
    const auto take = [&] {
        const QString id = unit.value("Id");
        if (id == engine && unit.contains("RestrictNetworkInterfaces")) {
            state.known = true;
            state.mainPid = unit.value("MainPID").toLongLong();
            state.invocation = unit.value("InvocationID");
            state.restriction = unit.value("RestrictNetworkInterfaces");
        } else if (id == watcher) {
            state.watching = unit.value("ActiveState") == "active";
        }
        unit.clear();
    };
    for (const QByteArray &line : shown.split('\n')) {
        const qsizetype equals = line.indexOf('=');
        if (equals > 0)
            unit.insert(QString::fromUtf8(line.left(equals)), QString::fromUtf8(line.mid(equals + 1)));
        else
            take();
    }
    take();
    return state;
}

Lock::Check unitProof(const TunnelRecord &record, const UnitState &unit, qint64 enginePid) {
    if (!record.valid || !unit.known)
        return Lock::Check::Unknown;
    // Exactly the one name, beside the one nothing can have: an empty setting is
    // no restriction at all, "~" turns it round, and another name is another way
    // out.
    QStringList names = unit.restriction.split(' ', Qt::SkipEmptyParts);
    names.removeAll(QString::fromLatin1(AppNames::kNeverInterface));
    if (names != QStringList{record.interface})
        return Lock::Check::Failed;
    const bool verified = !record.invocation.isEmpty() && record.invocation == unit.invocation;
    return verified && unit.watching && enginePid > 0 && unit.mainPid == enginePid ? Lock::Check::Passed
                                                                                  : Lock::Check::Unknown;
}

} // namespace RootSide
