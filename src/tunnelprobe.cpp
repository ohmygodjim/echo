#include "tunnelprobe.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>

#include <cerrno>
#include <cstdio>
#include <cstring>

#include <arpa/inet.h>
#include <csignal>
#include <ctime>
#include <fcntl.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

namespace TunnelProbe {

namespace {

volatile sig_atomic_t g_stop = 0;
QByteArray g_testExpectedCgroup;

void onStopSignal(int) {
    g_stop = 1;
}

QByteArray contents(const QByteArray &path) {
    QFile file(QFile::decodeName(path));
    return file.open(QIODevice::ReadOnly) ? file.read(65536) : QByteArray();
}

QByteArray readNoFollow(const char *path, int maxBytes) {
    const int fd = ::open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return {};
    QByteArray out;
    out.reserve(maxBytes);
    char buf[1024];
    while (out.size() < maxBytes) {
        const ssize_t n = ::read(fd, buf, size_t(qMin<int>(sizeof buf, maxBytes - out.size())));
        if (n > 0)
            out.append(buf, int(n));
        else if (n < 0 && errno == EINTR)
            continue;
        else
            break;
    }
    ::close(fd);
    return out;
}

qint64 monoMs() {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

bool peerMatchesCgroup(pid_t pid, const QByteArray &expectedLine) {
    if (pid <= 0 || expectedLine.isEmpty())
        return false;
    const QByteArray path = "/proc/" + QByteArray::number(pid) + "/cgroup";
    const QByteArray data = readNoFollow(path.constData(), 8192);
    if (data.isEmpty())
        return false;
    for (const QByteArray &line : data.split('\n')) {
        if (line == expectedLine)
            return true;
    }
    return false;
}

void serveClient(int listenFd, const QByteArray &latestReport) {
    for (;;) {
        const int clientFd = ::accept4(listenFd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (clientFd < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        ucred cred{};
        socklen_t credLen = sizeof cred;
        if (::getsockopt(clientFd, SOL_SOCKET, SO_PEERCRED, &cred, &credLen) == 0 && credLen == sizeof cred
            && cred.uid == ::geteuid() && !latestReport.isEmpty()) {
            const char *data = latestReport.constData();
            size_t left = size_t(latestReport.size());
            while (left > 0) {
                const ssize_t sent = ::send(clientFd, data, left, MSG_NOSIGNAL);
                if (sent > 0) {
                    data += sent;
                    left -= size_t(sent);
                } else if (sent < 0 && errno == EINTR) {
                    continue;
                } else {
                    break;
                }
            }
        }
        ::close(clientFd);
    }
}

struct ProbeState {
    int sock = -1;
    QList<QByteArray> servers;
    int attempt = 0;
    quint16 txid = 0;
    qint64 stepDeadlineMs = 0;
    qint64 beforeSlept = 0;
    int ifindex = 0;
    bool active = false;

    void closeSock() {
        if (sock >= 0) {
            ::close(sock);
            sock = -1;
        }
    }

    void reset() {
        closeSock();
        servers.clear();
        attempt = 0;
        txid = 0;
        stepDeadlineMs = 0;
        active = false;
    }

    bool startNextAttempt() {
        closeSock();
        while (attempt < 3 && !servers.isEmpty()) {
            const int idx = attempt++;
            sockaddr_in server{};
            server.sin_family = AF_INET;
            server.sin_port = htons(53);
            if (::inet_pton(AF_INET, servers[idx % servers.size()].constData(), &server.sin_addr) != 1)
                continue;
            const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            if (fd < 0)
                return false;
            if (::setsockopt(fd, SOL_SOCKET, SO_BINDTOIFINDEX, &ifindex, sizeof ifindex) != 0) {
                ::close(fd);
                continue;
            }
            int cr;
            do {
                cr = ::connect(fd, reinterpret_cast<const sockaddr *>(&server), sizeof server);
            } while (cr < 0 && errno == EINTR);
            if (cr != 0 && errno != EINPROGRESS) {
                ::close(fd);
                continue;
            }
            txid = quint16(QRandomGenerator::system()->generate());
            const QByteArray query = question(txid);
            ssize_t sr;
            do {
                sr = ::send(fd, query.constData(), size_t(query.size()), 0);
            } while (sr < 0 && errno == EINTR);
            if (sr != query.size()) {
                ::close(fd);
                continue;
            }
            sock = fd;
            stepDeadlineMs = monoMs() + 2000;
            active = true;
            return true;
        }
        return false;
    }
};

[[noreturn]] void serveForever(int listenFd, int deathFd, pid_t parentPid) {
    QByteArray latestReport;
    ProbeState probe;
    qint64 nextProbeMs = 0;
    qint64 waitBeforeSlept = slept();

    while (!g_stop) {
        if (deathFd < 0 && ::getppid() != parentPid) {
            g_stop = 1;
            break;
        }
        const qint64 nowMs = monoMs();
        if (!probe.active && (nowMs >= nextProbeMs || slept() != waitBeforeSlept)) {
            bool number = false;
            const int ifindex = contents("vpn-ifindex").trimmed().toInt(&number);
            // Taken before asking: a sleep in the middle makes the answer stale.
            probe.beforeSlept = slept();
            if (number && ifindex > 0) {
                probe.ifindex = ifindex;
                probe.servers = servers(contents("/etc/resolv.conf"));
                probe.attempt = 0;
                if (!probe.startNextAttempt()) {
                    latestReport = report(ifindex, false, now(), probe.beforeSlept);
                    waitBeforeSlept = probe.beforeSlept;
                    nextProbeMs = monoMs() + kAgainSeconds * 1000LL;
                }
            } else {
                waitBeforeSlept = probe.beforeSlept;
                nextProbeMs = monoMs() + kAgainSeconds * 1000LL;
            }
        }

        const qint64 sliceCap = deathFd >= 0 ? 1000 : 250;
        const qint64 deadline = probe.active ? probe.stepDeadlineMs : nextProbeMs;
        const qint64 remaining = qMax<qint64>(0, deadline - monoMs());
        const int sliceMs = int(qMin<qint64>(remaining, sliceCap));

        pollfd fds[3]{};
        nfds_t nfds = 0;
        const int listenIdx = int(nfds);
        fds[nfds++] = {listenFd, POLLIN, 0};
        int deathIdx = -1;
        if (deathFd >= 0) {
            deathIdx = int(nfds);
            fds[nfds++] = {deathFd, POLLIN | POLLHUP | POLLERR, 0};
        }
        int probeIdx = -1;
        if (probe.active && probe.sock >= 0) {
            probeIdx = int(nfds);
            fds[nfds++] = {probe.sock, POLLIN, 0};
        }

        const int ready = ::poll(fds, nfds, sliceMs);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (deathIdx >= 0 && (fds[deathIdx].revents & (POLLIN | POLLHUP | POLLERR))) {
            g_stop = 1;
            break;
        }
        if (fds[listenIdx].revents & POLLIN)
            serveClient(listenFd, latestReport);

        if (probe.active) {
            bool finished = false;
            bool ok = false;
            if (probeIdx >= 0 && (fds[probeIdx].revents & (POLLIN | POLLERR | POLLHUP))) {
                QByteArray reply(512, '\0');
                ssize_t got;
                do {
                    got = ::recv(probe.sock, reply.data(), size_t(reply.size()), 0);
                } while (got < 0 && errno == EINTR);
                if (got > 0 && answers(reply.left(got), probe.txid)) {
                    finished = true;
                    ok = true;
                } else if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                    // Still waiting for a reply.
                } else if (!probe.startNextAttempt()) {
                    finished = true;
                    ok = false;
                }
            } else if (monoMs() >= probe.stepDeadlineMs) {
                if (!probe.startNextAttempt()) {
                    finished = true;
                    ok = false;
                }
            }
            if (finished) {
                latestReport = report(probe.ifindex, ok, now(), probe.beforeSlept);
                waitBeforeSlept = probe.beforeSlept;
                nextProbeMs = monoMs() + (ok ? kEverySeconds : kAgainSeconds) * 1000LL;
                probe.reset();
            }
        }
    }
    probe.reset();
    ::unlink(kSocketName);
    ::close(listenFd);
    if (deathFd >= 0)
        ::close(deathFd);
    ::_exit(0);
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
        if (::setsockopt(fd, SOL_SOCKET, SO_BINDTOIFINDEX, &ifindex, sizeof ifindex) == 0) {
            int cr;
            do {
                cr = ::connect(fd, reinterpret_cast<const sockaddr *>(&server), sizeof server);
            } while (cr < 0 && errno == EINTR);
            ssize_t sr = -1;
            if (cr == 0) {
                do {
                    sr = ::send(fd, query.constData(), size_t(query.size()), 0);
                } while (sr < 0 && errno == EINTR);
            }
            if (sr == query.size()) {
                const qint64 deadline = monoMs() + waitMs;
                pollfd waiting{fd, POLLIN, 0};
                int ready;
                for (;;) {
                    const qint64 remaining = deadline - monoMs();
                    if (remaining <= 0) {
                        ready = 0;
                        break;
                    }
                    ready = ::poll(&waiting, 1, int(remaining));
                    if (ready < 0 && errno == EINTR)
                        continue;
                    break;
                }
                if (ready == 1) {
                    QByteArray reply(512, '\0');
                    ssize_t got;
                    do {
                        got = ::recv(fd, reply.data(), size_t(reply.size()), 0);
                    } while (got < 0 && errno == EINTR);
                    answered = got > 0 && answers(reply.left(got), id);
                }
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

QByteArray cgroupForUnit(const QString &unit) {
    if (unit.isEmpty() || unit.contains('/') || unit.contains('\n') || unit.contains('\r') || unit.contains(".."))
        return {};
    return "0::/system.slice/" + unit.toUtf8();
}

QByteArray ownCgroup() {
    const QByteArray data = readNoFollow("/proc/self/cgroup", 8192);
    for (const QByteArray &line : data.split('\n')) {
        if (line.startsWith("0::"))
            return line;
    }
    return {};
}

void setExpectedCgroupForTests(const QByteArray &line) {
    g_testExpectedCgroup = line;
}

QByteArray expectedCgroupForTests() {
    return g_testExpectedCgroup;
}

bool fetch(const QString &socketPath, const QByteArray &expectedCgroupLine, QByteArray *out) {
    if (out)
        out->clear();
    if (socketPath.isEmpty() || expectedCgroupLine.isEmpty())
        return false;
    const QByteArray encoded = QFile::encodeName(socketPath);
    sockaddr_un addr{};
    if (encoded.isEmpty() || size_t(encoded.size()) >= sizeof addr.sun_path)
        return false;
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, encoded.constData(), size_t(encoded.size()) + 1);

    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;

    const qint64 deadline = monoMs() + 500;
    int cr;
    do {
        cr = ::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr);
    } while (cr < 0 && errno == EINTR);
    bool connected = (cr == 0);
    if (!connected && errno == EINPROGRESS) {
        for (;;) {
            const qint64 remaining = deadline - monoMs();
            if (remaining <= 0)
                break;
            pollfd waiting{fd, POLLOUT, 0};
            const int ready = ::poll(&waiting, 1, int(remaining));
            if (ready < 0 && errno == EINTR)
                continue;
            if (ready == 1) {
                int err = 0;
                socklen_t errLen = sizeof err;
                connected = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errLen) == 0 && err == 0;
            }
            break;
        }
    }
    if (!connected) {
        ::close(fd);
        return false;
    }

    ucred cred{};
    socklen_t credLen = sizeof cred;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &credLen) != 0 || credLen != sizeof cred
        || cred.uid != ::geteuid() || cred.pid <= 0) {
        ::close(fd);
        return false;
    }

    int pidfd = -1;
#ifdef SO_PEERPIDFD
    socklen_t pidfdLen = sizeof pidfd;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &pidfdLen) != 0) {
        if (errno != ENOPROTOOPT) {
            ::close(fd);
            return false;
        }
        pidfd = -1;
    }
#endif

    QByteArray buf;
    constexpr int kMaxBytes = 4096;
    buf.reserve(kMaxBytes);
    char chunk[1024];
    bool okRead = true;
    while (buf.size() < kMaxBytes) {
        const qint64 remaining = deadline - monoMs();
        if (remaining <= 0) {
            okRead = false;
            break;
        }
        pollfd waiting{fd, POLLIN, 0};
        const int ready = ::poll(&waiting, 1, int(remaining));
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            okRead = false;
            break;
        }
        if (ready == 0) {
            okRead = false;
            break;
        }
        const ssize_t n = ::recv(fd, chunk, size_t(qMin<int>(sizeof chunk, kMaxBytes - buf.size())), 0);
        if (n > 0) {
            buf.append(chunk, int(n));
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        } else {
            okRead = false;
            break;
        }
    }
    ::close(fd);

    const bool cgroupOk = okRead && !buf.isEmpty() && peerMatchesCgroup(cred.pid, expectedCgroupLine);
    bool peerAlive = true;
    if (pidfd >= 0) {
        pollfd pfd{pidfd, POLLIN, 0};
        peerAlive = (::poll(&pfd, 1, 0) == 0);
        ::close(pidfd);
    }
    if (!cgroupOk || !peerAlive)
        return false;
    if (out)
        *out = buf;
    return true;
}

void startBeside(const QByteArray &runtimeDirectory) {
    // Not getppid() == 1: in the unit's own process namespace the engine is 1.
    const pid_t parent = ::getpid();
    const pid_t pid = ::fork();
    if (pid != 0)
        return; // the engine, or fork failed (no prober: nothing is ever "on")

    if (::prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || ::getppid() != parent)
        ::_exit(0);

    // Watch the parent via pidfd_open in the child so zero extra FDs leak into
    // the engine across execv. Fall back to short-interval getppid() polling if
    // pidfd_open is unavailable (ENOSYS/EPERM).
    int deathFd = int(::syscall(SYS_pidfd_open, parent, 0));
    if (deathFd < 0 && errno != ENOSYS && errno != EPERM)
        ::_exit(0);
    if (::getppid() != parent) {
        if (deathFd >= 0)
            ::close(deathFd);
        ::_exit(0);
    }
    if (deathFd >= 0) {
        if (deathFd != 3) {
            if (::dup2(deathFd, 3) != 3)
                ::_exit(0);
            ::close(deathFd);
            deathFd = 3;
        }
        ::fcntl(deathFd, F_SETFD, FD_CLOEXEC);
        ::syscall(SYS_close_range, 4u, ~0u, 0u);
    } else {
        ::syscall(SYS_close_range, 3u, ~0u, 0u);
    }

    std::signal(SIGTERM, onStopSignal);
    std::signal(SIGINT, onStopSignal);

    const int dirFd = ::open(runtimeDirectory.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st{};
    if (dirFd < 0 || ::fstat(dirFd, &st) != 0 || st.st_uid != ::geteuid() || ::fchdir(dirFd) != 0) {
        if (dirFd >= 0)
            ::close(dirFd);
        ::_exit(0);
    }
    ::close(dirFd);

    ::unlink(kSocketName);
    const mode_t oldMask = ::umask(0177);
    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, kSocketName, sizeof addr.sun_path - 1);
    const bool bound = listenFd >= 0
        && ::bind(listenFd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0;
    ::umask(oldMask);
    if (!bound || ::listen(listenFd, 8) != 0) {
        if (listenFd >= 0)
            ::close(listenFd);
        ::unlink(kSocketName);
        ::_exit(0);
    }
    serveForever(listenFd, deathFd, parent);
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
