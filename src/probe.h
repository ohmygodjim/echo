// What can be learned about the daemon and the drive without asking the
// daemon: from /proc, and from the files it is writing. RPC can be silent for
// minutes while a file is blank-filled, and this is how that is told from
// being stopped. Everything here may block, so it runs off the GUI thread.
#pragma once

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

namespace Probe {

// The pid of the echo-torrent-engine serving this config directory, or 0. A
// likely pid is looked at first, to spare reading every process.
qint64 findDaemon(const QString &configDir, qint64 likely = 0);

struct ProcessSample {
    bool alive = false;
    bool diskWait = false;   // a thread is in uninterruptible sleep
    qint64 writeBytes = -1;  // /proc/<pid>/io, -1 when unreadable
    qint64 ageMs = -1;       // since the process started
};
ProcessSample sample(qint64 pid);

struct OpenFile {
    QString path;
    qint64 size = 0;
    qint64 allocated = 0;
};
// Regular files under directory that the process holds open for writing.
QList<OpenFile> writingFiles(qint64 pid, const QString &directory);

// Where the process's internet sockets let its traffic go. This is what the
// daemon really does, whatever its settings file says now.
//
// Exposed: a socket, on any port, is bound to an address that is neither
// loopback nor one of the two given, a wildcard included.
// Tied: every socket could be looked up, none is exposed, and the peer port is
// served on the IPv4 address and not on loopback.
// Unknown: anything else, such as a process that can't be looked into, or no
// peer socket to judge by.
enum class Tie { Unknown, Tied, Exposed };
struct Sockets {
    Tie tie = Tie::Unknown;
    bool read = false; // every socket could be looked up
    bool served = false; // the peer port is open on the tunnel's address
};
Sockets sockets(qint64 pid, int peerPort, const QString &bindV4, const QString &bindV6);

// Whether what is mounted there can't be taken out: a network share, or a disk
// that is neither removable nor on USB. Anything that can't be told is false.
bool fixedDisk(const QString &mountPoint, const QString &mountTable, const QString &sysDevices);

// Mount points, from /proc/self/mountinfo. Never blocks.
QStringList mountPoints();
// The mount a folder needs before it may be used: the drive's mount point for
// a folder under /run/media, /media or /mnt, empty for any other folder.
QString requiredMount(const QString &folder);

} // namespace Probe
