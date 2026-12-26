// What a mount is, from the mount table and /dev: whether the drive is there,
// which filesystem it holds, and whether that filesystem can have holes. None
// of this touches the drive itself, so none of it hangs on a frozen one.
#pragma once

#include <QObject>
#include <QString>

namespace Drive {

struct Mount {
    bool present = false; // in the mount table
    bool usable = false;  // there, writable, and its device still exists
    QString uuid;         // the filesystem's, else its type and source
    QString type;         // "exfat", "btrfs", …
    int id = 0;           // the mount's own number, which the kernel reuses
    QString device;       // "major:minor"
    QString source;       // "/dev/sdb1"
};

// An empty point asks about no drive at all, which is always usable.
Mount at(const QString &point, const QString &mountinfo = "/proc/self/mountinfo");

// The mount point of the filesystem holding a path, the deepest one.
QString mountOf(const QString &path, const QString &mountinfo = "/proc/self/mountinfo");

// Filesystems without sparse files: writing far into a new file makes the
// kernel zero everything before it, and the engine freezes meanwhile.
bool typeLacksSparse(const QString &type);

} // namespace Drive

// Says so whenever anything is mounted or unmounted. The kernel tells, so
// nothing is polled.
class MountWatcher : public QObject {
    Q_OBJECT

public:
    explicit MountWatcher(QObject *parent = nullptr);
    ~MountWatcher() override;

signals:
    void changed();

private:
    int m_table = -1;
};
