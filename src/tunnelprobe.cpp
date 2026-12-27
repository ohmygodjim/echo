#include "tunnelprobe.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>

#include <cerrno>
#include <cstdio>

#include <arpa/inet.h>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace TunnelProbe {

namespace {

QByteArray contents(const QByteArray &path) {
    QFile file(QFile::decodeName(path));
    return file.open(QIODevice::ReadOnly) ? file.read(65536) : QByteArray();
}

// Never into a link someone left there.
void leave(const QByteArray &directory, const QByteArray &what) {
    const QByteArray path = directory + "/" + kReportName, temporary = path + ".new";
    ::unlink(temporary.constData());
    const int fd = ::open(temporary.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    const bool whole = ::write(fd, what.constData(), size_t(what.size())) == what.size();
    ::close(fd);
    if (!whole || ::rename(temporary.constData(), path.constData()) != 0)
        ::unlink(temporary.constData());
}

[[noreturn]] void keepAsking(const QByteArray &directory) {
    for (;;) {
        bool number = false;
        const int ifindex = contents(directory + "/vpn-ifindex").trimmed().toInt(&number);
        // Taken before asking: a sleep in the middle makes the answer stale.
        const qint64 before = slept();
        const bool ok = number && ifindex > 0 && ask(ifindex, servers(contents("/etc/resolv.conf")));
        if (number && ifindex > 0)
            leave(directory, report(ifindex, ok, now(), before));
        // A second at a time, so that a wake is asked about at once.
        for (int i = 0; i < (ok ? kEverySeconds : kAgainSeconds) && slept() == before; ++i)
            ::sleep(1);
    }
}

} // namespace

QList<QByteArray> servers(const QByteArray &resolvConf) {
    QList<QByteArray> found;
    for (const QByteArray &line : resolvConf.split('\n')) {
        const QList<QByteArray> words = line.simplified().split(' ');
        in_addr address;
        if (words.size() >= 2 && words[0] == "nameserver" && found.size() < 3
            && ::inet_pton(AF_INET, words[1].constData(), &address) == 1)
            found << words[1];
    }
    return found;
}

QByteArray question(quint16 id) {
    QByteArray query;
    query.append(char(id >> 8)).append(char(id & 0xff));
    // Recursion wanted; one question: the root (an empty name), NS, IN.
    static const char rest[] = {1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 1};
    query.append(rest, sizeof rest);
    return query;
}

bool answers(const QByteArray &reply, quint16 id) {
    return reply.size() >= 12 && quint8(reply[0]) == (id >> 8) && quint8(reply[1]) == (id & 0xff)
        && (quint8(reply[2]) & 0x80);
}

bool ask(int ifindex, const QList<QByteArray> &resolvers, int port, int waitMs) {
    for (int attempt = 0; attempt < 3 && !resolvers.isEmpty(); ++attempt) {
        sockaddr_in server{};
        server.sin_family = AF_INET;
        server.sin_port = htons(quint16(port));
        if (::inet_pton(AF_INET, resolvers[attempt % resolvers.size()].constData(), &server.sin_addr) != 1)
            continue;
        const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return false;
        const quint16 id = quint16(QRandomGenerator::system()->generate());
        const QByteArray query = question(id);
        bool answered = false;
        if (::setsockopt(fd, SOL_SOCKET, SO_BINDTOIFINDEX, &ifindex, sizeof ifindex) == 0
            && ::connect(fd, reinterpret_cast<const sockaddr *>(&server), sizeof server) == 0
            && ::send(fd, query.constData(), size_t(query.size()), 0) == query.size()) {
            pollfd waiting{fd, POLLIN, 0};
            QByteArray reply(512, '\0');
            if (::poll(&waiting, 1, waitMs) == 1) {
                const ssize_t got = ::recv(fd, reply.data(), size_t(reply.size()), 0);
                answered = got > 0 && answers(reply.left(got), id);
            }
        }
        ::close(fd);
        if (answered)
            return true;
    }
    return false;
}

QByteArray report(int ifindex, bool ok, qint64 atSeconds, qint64 sleptSeconds) {
    return QJsonDocument(QJsonObject{{"ifindex", ifindex}, {"ok", ok}, {"at", atSeconds}, {"slept", sleptSeconds}})
        .toJson(QJsonDocument::Compact);
}

Lock::Check read(const QByteArray &report, int ifindex, qint64 nowSeconds, qint64 sleptSeconds) {
    const QJsonObject object = QJsonDocument::fromJson(report).object();
    const qint64 at = object.value("at").toInteger(-1);
    if (ifindex <= 0 || object.value("ifindex").toInt() != ifindex || !object.value("ok").isBool() || at < 0
        || at > nowSeconds + 1 || nowSeconds - at > kStaleSeconds
        || object.value("slept").toInteger(-1) != sleptSeconds)
        return Lock::Check::Unknown;
    return object.value("ok").toBool() ? Lock::Check::Passed : Lock::Check::Failed;
}

qint64 slept() {
    // The two clocks differ by exactly the time asleep. Rounded once, from
    // nanoseconds, so that it doesn't flicker between two seconds.
    timespec boot{}, awake{};
    ::clock_gettime(CLOCK_MONOTONIC, &awake);
    ::clock_gettime(CLOCK_BOOTTIME, &boot);
    return ((boot.tv_sec - awake.tv_sec) * 1000000000LL + boot.tv_nsec - awake.tv_nsec + 500000000LL) / 1000000000LL;
}

qint64 now() {
    timespec time{};
    ::clock_gettime(CLOCK_BOOTTIME, &time);
    return time.tv_sec;
}

void startBeside(const QByteArray &runtimeDirectory) {
    // Not getppid() == 1: in the unit's own process namespace the engine is 1.
    const pid_t parent = ::getpid();
    if (::fork() != 0)
        return; // the engine, or no prober, and then nothing is ever "on"
    if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != parent)
        ::_exit(0);
    ::syscall(SYS_close_range, 3u, ~0u, 0u);
    keepAsking(runtimeDirectory);
}

bool restrictionHolds() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    sockaddr_in nowhere{}; // documentation range: no one's address
    nowhere.sin_family = AF_INET;
    nowhere.sin_port = htons(9);
    ::inet_pton(AF_INET, "192.0.2.1", &nowhere.sin_addr);
    bool refused = false;
    if (::setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "lo", 3) == 0)
        refused = ::sendto(fd, "", 1, 0, reinterpret_cast<const sockaddr *>(&nowhere), sizeof nowhere) < 0
            && errno == EPERM;
    ::close(fd);
    return refused;
}

} // namespace TunnelProbe
