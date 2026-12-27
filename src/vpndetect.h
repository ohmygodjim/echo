// Which interfaces could carry Echo's traffic. A tunnel is told by its kernel
// kind, never by its name, and is usable only if public addresses are really
// routed into it: the kernel is asked, so policy rules and packet marks (as
// NordVPN and wg-quick use) are followed.
//
// Everything here is read-only and unprivileged. The root helper decides for
// itself what may be locked.
#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <sys/types.h>

namespace VpnDetect {

struct Link {
    int index = 0;
    QString name;
    QString kind;    // the kernel's link kind, empty for a card with none
    int tunType = 0; // a tun device: 1 carries IP packets, 2 whole frames
    bool loopback = false;
    bool up = false;
    int master = 0; // the bridge or bond it is part of
    QStringList v4, v6;
};

// Where the kernel would send a packet to one public address.
struct Route {
    bool reachable = false;
    int oif = 0;
};

struct Snapshot {
    QList<Link> links;
    QList<Route> v4, v6; // one for each of publicV4() and publicV6()
    bool valid = false;  // everything could be asked
    const Link *find(const QString &name) const;
    const Link *find(int index) const;
};

// Addresses that stand for "the internet" in a route lookup. Nothing is sent.
const QStringList &publicV4();
const QStringList &publicV6();

enum class Problem {
    None,
    Physical,  // an ordinary network card
    Bridge,
    Virtual,   // veth, dummy, TAP, VLAN and the like
    Loopback,
    Enslaved,  // part of a bridge or bond
    Down,
    NoAddress,
    Mesh,      // only the user's own devices: Meshnet or Tailscale without an exit node
    Split,     // only some public addresses go through it
    NotRouted  // none do
};

// Translated, empty for None.
QString problemText(Problem problem);

// "wireguard", "ovpn" or "tun"; empty for anything that isn't a tunnel.
QString tunnelKind(const Link &link);
Problem problem(const Link &link, const Snapshot &snapshot);

struct Candidate {
    Link link;
    QString kind;
    Problem problem = Problem::None;
    bool carries4 = false; // every public IPv4 address is routed into it
    bool carries6 = false; // and IPv6, which Echo blocks in any case
    bool mesh = false;     // its only IPv4 addresses are shared-space ones
};

// The tunnels, usable or not, in interface order. Nothing else is listed.
QList<Candidate> candidates(const Snapshot &snapshot);
// The one to offer already picked: the only usable tunnel, unless it is a
// mesh through another of the user's machines. Else empty.
QString preselect(const QList<Candidate> &candidates);

// --- Reading the kernel. Each takes netlink messages as they arrive.

// RTM_NEWLINK messages.
void parseLinks(const QByteArray &messages, QList<Link> *links);
// RTM_NEWADDR messages, added to the links read before.
void parseAddresses(const QByteArray &messages, QList<Link> *links);
// The answer to one route lookup: RTM_NEWROUTE, or an error.
Route parseRoute(const QByteArray &messages);

// Now, as a program run by this user would be routed. Netlink only: quick, and
// nothing is sent anywhere.
Snapshot take(uid_t uid);

} // namespace VpnDetect
