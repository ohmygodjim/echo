#include "vpndetect.h"

#include <QCoreApplication>
#include <QHostAddress>

#include <algorithm>

#include <arpa/inet.h>
#include <linux/if_addr.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace VpnDetect {

namespace {

class Text {
    Q_DECLARE_TR_FUNCTIONS(Text)

public:
    static QString of(Problem problem) {
        switch (problem) {
        case Problem::None: break;
        case Problem::Physical: return tr("Ordinary network card, not a VPN tunnel");
        case Problem::Bridge: return tr("Network bridge, not a VPN tunnel");
        case Problem::Virtual: return tr("Virtual network link, not a VPN tunnel");
        case Problem::Loopback: return tr("Only reaches this computer");
        case Problem::Enslaved: return tr("Part of another network interface");
        case Problem::Down: return tr("Switched off");
        case Problem::NoAddress: return tr("No IPv4 address");
        case Problem::Mesh:
            return tr("Only reaches your own devices. Choose an exit node, or connect a VPN server");
        case Problem::Split: return tr("Only carries some internet traffic (split tunnel)");
        case Problem::NotRouted: return tr("Internet traffic doesn't go through it");
        }
        return {};
    }
};

// Calls visit(type, payload, length) for every whole message.
template <typename Visit>
void eachMessage(const QByteArray &messages, Visit visit) {
    qsizetype at = 0;
    while (at + qsizetype(sizeof(nlmsghdr)) <= messages.size()) {
        nlmsghdr header;
        memcpy(&header, messages.constData() + at, sizeof header);
        if (header.nlmsg_len < sizeof header || at + qsizetype(header.nlmsg_len) > messages.size())
            return;
        visit(header.nlmsg_type, messages.constData() + at + NLMSG_HDRLEN, int(header.nlmsg_len) - NLMSG_HDRLEN);
        at += NLMSG_ALIGN(header.nlmsg_len);
    }
}

// Calls visit(type, data) for every attribute in it.
template <typename Visit>
void eachAttribute(const char *data, int length, Visit visit) {
    int at = 0;
    while (at + int(sizeof(rtattr)) <= length) {
        rtattr attribute;
        memcpy(&attribute, data + at, sizeof attribute);
        if (attribute.rta_len < sizeof attribute || at + attribute.rta_len > length)
            return;
        visit(attribute.rta_type & NLA_TYPE_MASK,
              QByteArray::fromRawData(data + at + RTA_LENGTH(0), attribute.rta_len - int(RTA_LENGTH(0))));
        at += RTA_ALIGN(attribute.rta_len);
    }
}

quint32 number(const QByteArray &data) {
    quint32 value = 0;
    memcpy(&value, data.constData(), std::min<qsizetype>(data.size(), sizeof value));
    return value;
}

QString text(const QByteArray &data) {
    return QString::fromUtf8(data.constData(), qstrnlen(data.constData(), data.size()));
}

QString addressText(int family, const QByteArray &data) {
    char buffer[INET6_ADDRSTRLEN];
    if (data.size() < (family == AF_INET ? 4 : 16) || !::inet_ntop(family, data.constData(), buffer, sizeof buffer))
        return {};
    return QString::fromLatin1(buffer);
}

bool shared(const QString &address) {
    return QHostAddress(address).isInSubnet(QHostAddress("100.64.0.0"), 10);
}

} // namespace

const Link *Snapshot::find(const QString &name) const {
    for (const Link &link : links)
        if (link.name == name)
            return &link;
    return nullptr;
}

const Link *Snapshot::find(int index) const {
    for (const Link &link : links)
        if (link.index == index)
            return &link;
    return nullptr;
}

const QStringList &publicV4() {
    // Both halves of the address space, so that half a default route shows.
    static const QStringList all{"1.1.1.1", "8.8.8.8", "93.184.216.34", "129.0.0.1"};
    return all;
}

const QStringList &publicV6() {
    static const QStringList all{"2606:4700:4700::1111", "2001:4860:4860::8888"};
    return all;
}

QString problemText(Problem problem) {
    return Text::of(problem);
}

QString tunnelKind(const Link &link) {
    if (link.kind == "wireguard" || link.kind == "ovpn")
        return link.kind;
    return link.kind == "tun" && link.tunType == 1 ? QString("tun") : QString();
}

Problem problem(const Link &link, const Snapshot &snapshot) {
    if (link.loopback)
        return Problem::Loopback;
    if (tunnelKind(link).isEmpty()) {
        if (link.kind == "bridge")
            return Problem::Bridge;
        return link.kind.isEmpty() ? Problem::Physical : Problem::Virtual;
    }
    if (link.master > 0)
        return Problem::Enslaved;
    if (!link.up)
        return Problem::Down;
    if (link.v4.isEmpty())
        return Problem::NoAddress;
    int through = 0;
    for (const Route &route : snapshot.v4)
        through += route.reachable && route.oif == link.index;
    if (!snapshot.v4.isEmpty() && through == snapshot.v4.size())
        return Problem::None;
    if (through > 0)
        return Problem::Split;
    return std::all_of(link.v4.cbegin(), link.v4.cend(), shared) ? Problem::Mesh : Problem::NotRouted;
}

QList<Candidate> candidates(const Snapshot &snapshot) {
    QList<Candidate> found;
    if (!snapshot.valid)
        return found;
    for (const Link &link : snapshot.links) {
        const QString kind = tunnelKind(link);
        if (kind.isEmpty())
            continue;
        Candidate candidate;
        candidate.link = link;
        candidate.kind = kind;
        candidate.problem = problem(link, snapshot);
        candidate.carries4 = candidate.problem == Problem::None;
        candidate.carries6 = !snapshot.v6.isEmpty()
            && std::all_of(snapshot.v6.cbegin(), snapshot.v6.cend(),
                           [&link](const Route &route) { return route.reachable && route.oif == link.index; });
        candidate.mesh = !link.v4.isEmpty() && std::all_of(link.v4.cbegin(), link.v4.cend(), shared);
        found << candidate;
    }
    std::sort(found.begin(), found.end(),
              [](const Candidate &a, const Candidate &b) { return a.link.index < b.link.index; });
    return found;
}

QString preselect(const QList<Candidate> &candidates) {
    const Candidate *only = nullptr;
    for (const Candidate &candidate : candidates) {
        if (candidate.problem != Problem::None)
            continue;
        if (only)
            return {};
        only = &candidate;
    }
    return only && !only->mesh ? only->link.name : QString();
}

void parseLinks(const QByteArray &messages, QList<Link> *links) {
    eachMessage(messages, [links](int type, const char *data, int length) {
        if (type != RTM_NEWLINK || length < int(sizeof(ifinfomsg)))
            return;
        ifinfomsg info;
        memcpy(&info, data, sizeof info);
        Link link;
        link.index = info.ifi_index;
        link.up = info.ifi_flags & IFF_UP;
        link.loopback = info.ifi_flags & IFF_LOOPBACK;
        const int skip = NLMSG_ALIGN(sizeof info);
        eachAttribute(data + skip, length - skip, [&link](int attribute, const QByteArray &value) {
            if (attribute == IFLA_IFNAME)
                link.name = text(value);
            else if (attribute == IFLA_MASTER)
                link.master = int(number(value));
            else if (attribute == IFLA_LINKINFO)
                eachAttribute(value.constData(), int(value.size()), [&link](int kind, const QByteArray &detail) {
                    if (kind == IFLA_INFO_KIND)
                        link.kind = text(detail);
                    // Only a tun device's data is read, and its kind comes first.
                    else if (kind == IFLA_INFO_DATA && link.kind == "tun")
                        eachAttribute(detail.constData(), int(detail.size()), [&link](int key, const QByteArray &v) {
                            if (key == IFLA_TUN_TYPE && !v.isEmpty())
                                link.tunType = quint8(v[0]);
                        });
                });
        });
        links->append(link);
    });
}

void parseAddresses(const QByteArray &messages, QList<Link> *links) {
    eachMessage(messages, [links](int type, const char *data, int length) {
        if (type != RTM_NEWADDR || length < int(sizeof(ifaddrmsg)))
            return;
        ifaddrmsg info;
        memcpy(&info, data, sizeof info);
        if (info.ifa_family != AF_INET && info.ifa_family != AF_INET6)
            return;
        // IPv4 has the interface's own address as IFA_LOCAL; IFA_ADDRESS may be
        // the other end's.
        QByteArray local, address;
        const int skip = NLMSG_ALIGN(sizeof info);
        eachAttribute(data + skip, length - skip, [&](int attribute, const QByteArray &value) {
            if (attribute == IFA_LOCAL)
                local = QByteArray(value.constData(), value.size());
            else if (attribute == IFA_ADDRESS)
                address = QByteArray(value.constData(), value.size());
        });
        const QString found = addressText(info.ifa_family, local.isEmpty() ? address : local);
        if (found.isEmpty())
            return;
        for (Link &link : *links)
            if (link.index == int(info.ifa_index))
                (info.ifa_family == AF_INET ? link.v4 : link.v6) << found;
    });
}

Route parseRoute(const QByteArray &messages) {
    Route route;
    eachMessage(messages, [&route](int type, const char *data, int length) {
        if (type != RTM_NEWROUTE || length < int(sizeof(rtmsg)))
            return;
        rtmsg info;
        memcpy(&info, data, sizeof info);
        const int skip = NLMSG_ALIGN(sizeof info);
        eachAttribute(data + skip, length - skip, [&route](int attribute, const QByteArray &value) {
            if (attribute == RTA_OIF)
                route.oif = int(number(value));
        });
        route.reachable = info.rtm_type == RTN_UNICAST && route.oif > 0;
    });
    return route;
}

namespace {

class Netlink {
public:
    Netlink() : m_fd(::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE)) {
        const timeval limit{1, 0};
        if (m_fd >= 0)
            ::setsockopt(m_fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    }
    ~Netlink() {
        if (m_fd >= 0)
            ::close(m_fd);
    }
    Netlink(const Netlink &) = delete;
    Netlink &operator=(const Netlink &) = delete;

    // Sends one request and gathers the answer: all of a dump, or the one
    // message.
    bool ask(int type, int flags, const QByteArray &body, QByteArray *answer) {
        if (m_fd < 0)
            return false;
        nlmsghdr header{};
        header.nlmsg_len = NLMSG_HDRLEN + quint32(body.size());
        header.nlmsg_type = quint16(type);
        header.nlmsg_flags = quint16(NLM_F_REQUEST | flags);
        header.nlmsg_seq = ++m_sequence;
        QByteArray request(reinterpret_cast<const char *>(&header), sizeof header);
        request += body;
        if (::send(m_fd, request.constData(), size_t(request.size()), 0) != request.size())
            return false;
        const bool dump = flags & NLM_F_DUMP;
        for (;;) {
            QByteArray buffer(1 << 17, Qt::Uninitialized);
            const ssize_t got = ::recv(m_fd, buffer.data(), size_t(buffer.size()), MSG_TRUNC);
            if (got <= 0 || got > buffer.size())
                return false;
            buffer.truncate(got);
            bool done = false, failed = false;
            eachMessage(buffer, [&](int kind, const char *, int) {
                done = done || kind == NLMSG_DONE;
                failed = failed || kind == NLMSG_ERROR;
            });
            *answer += buffer;
            if (failed || done || !dump)
                return !failed || !dump;
        }
    }

private:
    int m_fd;
    quint32 m_sequence = 0;
};

template <typename T>
QByteArray bytes(const T &value) {
    return QByteArray(reinterpret_cast<const char *>(&value), sizeof value);
}

QByteArray attribute(int type, const QByteArray &value) {
    rtattr header{};
    header.rta_type = quint16(type);
    header.rta_len = quint16(RTA_LENGTH(value.size()));
    QByteArray all = bytes(header) + value;
    all.append(int(RTA_ALIGN(all.size()) - all.size()), '\0');
    return all;
}

bool lookUp(Netlink &netlink, int family, const QString &destination, uid_t uid, Route *route) {
    QByteArray address(family == AF_INET ? 4 : 16, '\0');
    if (::inet_pton(family, destination.toLatin1().constData(), address.data()) != 1)
        return false;
    rtmsg message{};
    message.rtm_family = quint8(family);
    message.rtm_dst_len = quint8(address.size() * 8);
    const quint32 user = uid;
    QByteArray answer;
    // An unreachable address is answered with an error, which is an answer.
    if (!netlink.ask(RTM_GETROUTE, 0,
                     bytes(message) + attribute(RTA_DST, address) + attribute(RTA_UID, bytes(user)), &answer))
        return false;
    *route = parseRoute(answer);
    return true;
}

} // namespace

Snapshot take(uid_t uid) {
    Snapshot snapshot;
    Netlink netlink;
    ifinfomsg link{};
    ifaddrmsg address{};
    QByteArray links, addresses;
    if (!netlink.ask(RTM_GETLINK, NLM_F_DUMP, bytes(link), &links)
        || !netlink.ask(RTM_GETADDR, NLM_F_DUMP, bytes(address), &addresses))
        return snapshot;
    parseLinks(links, &snapshot.links);
    parseAddresses(addresses, &snapshot.links);
    for (const QString &destination : publicV4()) {
        Route route;
        if (!lookUp(netlink, AF_INET, destination, uid, &route))
            return snapshot;
        snapshot.v4 << route;
    }
    for (const QString &destination : publicV6()) {
        Route route;
        // A kernel without IPv6 has nothing to say.
        lookUp(netlink, AF_INET6, destination, uid, &route);
        snapshot.v6 << route;
    }
    snapshot.valid = true;
    return snapshot;
}

} // namespace VpnDetect
