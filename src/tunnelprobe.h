// Does traffic really pass through the tunnel? Asked from inside the engine's
// own confinement: `echo-torrent confine` leaves a small process of its own in
// the unit's cgroup, under the same interface restriction, address rules,
// nftables table and resolver file as the daemon. It asks the engine's own name
// servers for the root's name servers, over the locked interface, and writes
// whether anything came back to the unit's runtime directory.
//
// The question holds nothing about the user, and goes to no one the engine
// doesn't already ask. An answer proves a round trip through the tunnel, not
// where the tunnel comes out.
#pragma once

#include "lockstate.h"

#include <QByteArray>
#include <QList>
#include <QString>

namespace TunnelProbe {

inline const char *const kSocketName = "probe.sock";
constexpr int kEverySeconds = 30;  // while answered
constexpr int kAgainSeconds = 5;   // while not
constexpr int kStaleSeconds = 75;  // older than this says nothing

// The IPv4 name servers of a resolv.conf, at most three.
QList<QByteArray> servers(const QByteArray &resolvConf);
// A question for the root zone's name servers.
QByteArray question(quint16 id);
// Whether those bytes answer it: a response with that id. What it says doesn't
// matter.
bool answers(const QByteArray &reply, quint16 id);

// One round over the interface with that index. Blocks for a few seconds at
// most.
bool ask(int ifindex, const QList<QByteArray> &resolvers, int port = 53, int waitMs = 2000);

// The report, and what it proves now for the interface the lock holds: Unknown
// for none, a stale one or one about another interface.
// A report from before the machine slept proves nothing, however young.
// Seconds since boot, asleep included.
qint64 now();
// Seconds of those spent asleep.
qint64 slept();
QByteArray report(int ifindex, bool ok, qint64 atSeconds, qint64 sleptSeconds = slept());
Lock::Check read(const QByteArray &report, int ifindex, qint64 nowSeconds, qint64 sleptSeconds = slept());

// Unforgeable probe socket helpers: the client verifies SO_PEERCRED, the
// peer's /proc/<pid>/cgroup, and SO_PEERPIDFD (when available) so a same-UID
// process outside the engine's unit cannot spoof a passing report.
QByteArray cgroupForUnit(const QString &unit);
QByteArray ownCgroup();
void setExpectedCgroupForTests(const QByteArray &line);
QByteArray expectedCgroupForTests();
bool fetch(const QString &socketPath, const QByteArray &expectedCgroupLine, QByteArray *out);

// Forks the prober, which dies with this process. The interface index is the
// one engine-check left in the runtime directory.
void startBeside(const QByteArray &runtimeDirectory);

// From inside the unit, before the engine starts: a packet bound to loopback
// must be refused, which shows the kernel really has the interface restriction.
// Nothing leaves the machine either way.
bool restrictionHolds();

} // namespace TunnelProbe
