// Whether the lock holds, decided from evidence alone. "on" is the only answer
// that means protected, and it needs every piece of proof: nothing unknown
// counts in its favour. Whoever gathers the evidence leaves a field at its
// default when it cannot tell.
#pragma once

#include <QString>

namespace Lock {

enum class State { None, Down, Applying, On, NoTraffic, Mismatch, Failed, Unverified };

// The state as QML and the status JSON have it: "none", "down", "applying",
// "on", "noTraffic", "mismatch", "failed" or "unverified".
QString name(State state);

enum class Check { Unknown, Passed, Failed };

struct Evidence {
    bool configured = false;  // a tunnel is locked into the engine's unit
    bool applying = false;    // a change of lock is under way
    bool startFailed = false; // the helper or the engine's start failed
    bool present = false;     // the locked interface is there, up, with its address
    bool identityMatches = true; // false: what holds the name fails the checks
    int lockedIndex = 0;      // the interface index the lock holds, 0 unknown
    int currentIndex = 0;     // the index the name has now, 0 none
    Check route = Check::Unknown; // public addresses are routed into it
    Check probe = Check::Unknown; // something came back through it
    // The second layer: the engine's nftables table is loaded. Only the root
    // side can see it, and says so in the tunnel record.
    Check table = Check::Unknown;
    // The first layer: systemd holds the engine's unit to this interface alone,
    // the running engine is that unit's, started as the root side verified it,
    // and the watcher is there.
    Check unit = Check::Unknown;
    bool engineUp = false;    // the engine runs
    bool engineTied = false;  // and every socket it has is on the tunnel
    bool exposed = false;     // or one is outside it
};

State state(const Evidence &evidence);

} // namespace Lock
