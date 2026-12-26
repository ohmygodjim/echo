#include "confine.h"

#include <cstdio>

#include <linux/landlock.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

int confineAndExec(char *const argv[]) {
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
    ::execv(argv[0], argv);
    std::perror("echo-torrent: couldn't run the engine");
    return 1;
}
