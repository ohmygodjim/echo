// Who has something open on a drive, told from /proc: before a drive is called
// safe to unplug it is looked at, not assumed. Another user's processes can't
// be looked into; for those udisks refuses to unmount and says so.
#pragma once

#include <QList>
#include <QStringList>
#include <QString>

namespace Holders {

struct Holder {
    qint64 pid = 0;
    QString name; // as the kernel calls the program
};

// Processes with a file, folder or mapping on the filesystem of this device
// ("8:17"), or a path under its mount point.
QList<Holder> of(const QString &device, const QString &mount);

// Processes that still have the filesystem mounted, in whatever namespace.
QList<Holder> mounting(const QString &device);

// The names of what else is mounted from the physical disk that holds this
// device, partitions under encryption or a volume manager included.
// sysDevices is /sys/dev/block; tests have their own.
QStringList sameDisk(const QString &device, const QString &mountTable, const QString &sysDevices);

} // namespace Holders
