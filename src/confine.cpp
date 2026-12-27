#include "confine.h"

#include "tunnelprobe.h"

#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstdio>
#include <cstdlib>

#include <linux/landlock.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

QByteArray unescaped(QByteArray text) {
    // As the kernel writes them; the backslash last.
    return text.replace("\\040", " ").replace("\\011", "\t").replace("\\012", "\n").replace("\\134", "\\");
}

QByteArray read(const char *path) {
    QFile file(QString::fromUtf8(path));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

bool foldersHeld(const QByteArray &foldersJson, const QByteArray &mountinfo) {
    const QJsonValue mounts = QJsonDocument::fromJson(foldersJson).object().value("mounts");
    if (!mounts.isObject() || mountinfo.isEmpty())
        return false;
    QHash<QByteArray, QByteArray> mounted; // the later of two is on top
    for (const QByteArray &line : mountinfo.split('\n')) {
        const QList<QByteArray> words = line.split(' ');
        if (words.size() > 4)
            mounted.insert(unescaped(words[4]), words[2] + ' ' + unescaped(words[3]));
    }
    const QJsonObject expected = mounts.toObject();
    for (auto it = expected.begin(); it != expected.end(); ++it) {
        const auto there = mounted.constFind(it.key().toUtf8());
        // Not there at all: a drive that is away, a file that isn't.
        if (there != mounted.constEnd() && *there != it.value().toString().toUtf8())
            return false;
    }
    return true;
}

int confineAndExec(char *const argv[]) {
    if (const char *allowed = std::getenv("ECHO_FOLDERS");
        allowed && !foldersHeld(read(allowed), read("/proc/self/mountinfo"))) {
        std::fputs("echo-torrent: a folder isn't the one you allowed, so the engine wasn't run. "
                   "Choose your folders again in Settings\n", stderr);
        return 1;
    }
    landlock_ruleset_attr rules{};
    rules.scoped = LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET | LANDLOCK_SCOPE_SIGNAL;
    // An older kernel refuses what it doesn't know, and then nothing is run.
    const int ruleset = int(::syscall(SYS_landlock_create_ruleset, &rules, sizeof rules, 0));
    if (ruleset < 0 || ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
        || ::syscall(SYS_landlock_restrict_self, ruleset, 0) != 0) {
        std::perror("echo-torrent: couldn't confine the engine");
        return 1;
    }
    ::close(ruleset);
    // Under the engine's unit, beside it: the traffic probe.
    if (const char *runtime = std::getenv("RUNTIME_DIRECTORY"))
        TunnelProbe::startBeside(QByteArray(runtime).split(':').first());
    ::execv(argv[0], argv);
    std::perror("echo-torrent: couldn't run the engine");
    return 1;
}
