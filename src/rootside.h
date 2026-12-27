// What passes between the app and 1.0's root side: the helper's arguments and
// the tunnel record it leaves. docs/contract.md has both.
//
// The app's checks are advisory. The root helper treats every value it is sent
// as hostile and checks it again; nothing here is run through a shell.
#pragma once

#include "lockstate.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <sys/types.h>

namespace RootSide {

// A name the helper may be asked about: [A-Za-z0-9_=+.-], 1 to 15 bytes, not
// ".", "..", nor starting with "-".
bool validInterfaceName(const QString &name);
// An absolute, clean path that could be a download or films folder: no control
// characters, no "." or ".." or hidden component, not "/".
bool validFolder(const QString &path);

// Why the interface can't be a tunnel, translated, or empty. A name that is
// well formed and not there is fine: it may come up on demand. Reads sysfs
// only.
QString interfaceProblem(const QString &name, const QString &sysClassNet = "/sys/class/net");

// The arguments after the helper's path, or empty when a value is refused. No
// user, provider or command is ever among them.
QStringList setupArguments(const QString &interface, const QString &downloadDir, bool films, const QString &filmsDir);
QStringList approveArguments(const QString &interface);
QStringList foldersArguments(const QString &downloadDir, bool films, const QString &filmsDir);

// /run/echo-torrent/<user>/tunnel.json: there for as long as a lock is
// approved, with ifindex 0 and no address while the tunnel is absent.
struct TunnelRecord {
    bool valid = false;
    QString interface;
    QString kind; // "wireguard", "ovpn" or "tun"
    int ifindex = 0;
    QString v4;
    QStringList dns;
    QString state; // "locked" or "failed"
    Lock::Check table = Lock::Check::Unknown; // the nft table, where it says
    // systemd's InvocationID of the engine start the root side verified, else
    // empty.
    QString invocation;
    // "key", "nm", or "unchecked": the tunnel has nothing but its name and kind.
    QString identity;
    // Why the engine isn't running, in the root side's words; empty if it is.
    QString reason;
};
TunnelRecord readTunnelRecord(const QByteArray &json);
// The record's bytes, only if nobody but its owner could have written them: a
// plain file of that user's in a folder of that user's, neither writable by
// anyone else, and no link. Root in real use.
QByteArray readRecordFile(const QString &path, uid_t owner);

// What systemd says, to anyone, about the engine's unit and the watcher's.
struct UnitState {
    bool known = false;
    qint64 mainPid = 0;
    QString invocation;
    QString restriction; // RestrictNetworkInterfaces in effect, as printed
    bool watching = false;
};
// `systemctl show -p Id -p ActiveState -p MainPID -p InvocationID
// -p RestrictNetworkInterfaces ENGINE WATCHER`
UnitState parseUnits(const QByteArray &shown, const QString &engine, const QString &watcher);
// The first layer's proof for the running engine: Failed where the unit isn't
// held to the record's interface alone, Unknown while anything else is missing.
Lock::Check unitProof(const TunnelRecord &record, const UnitState &unit, qint64 enginePid);

} // namespace RootSide
