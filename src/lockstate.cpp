#include "lockstate.h"

namespace Lock {

QString name(State state) {
    switch (state) {
    case State::None: return "none";
    case State::Down: return "down";
    case State::Applying: return "applying";
    case State::On: return "on";
    case State::NoTraffic: return "noTraffic";
    case State::Mismatch: return "mismatch";
    case State::Unverified: return "unverified";
    case State::Failed: break;
    }
    return "failed";
}

State state(const Evidence &e) {
    if (e.applying)
        return State::Applying;
    if (!e.configured)
        return State::None;
    // A running engine with either layer missing has only half a lock.
    if (e.startFailed || (e.engineUp && (e.table == Check::Failed || e.unit == Check::Failed)))
        return State::Failed;
    if (!e.present || e.route == Check::Failed)
        return State::Down;
    if (!e.identityMatches || (e.lockedIndex > 0 && e.lockedIndex != e.currentIndex))
        return State::Mismatch;
    if (e.probe == Check::Failed)
        return State::NoTraffic;
    const bool sameInterface = e.lockedIndex > 0 && e.lockedIndex == e.currentIndex;
    const bool engine = e.engineUp && e.engineTied && !e.exposed;
    const bool checked = e.route == Check::Passed && e.probe == Check::Passed && e.table == Check::Passed
        && e.unit == Check::Passed;
    if (sameInterface && engine && checked)
        return State::On;
    // The tunnel is there and nothing is seen outside it, but the proof is not
    // complete yet: the engine is starting, or a check hasn't answered.
    return e.engineUp && !e.exposed ? State::Unverified : State::Down;
}

} // namespace Lock
