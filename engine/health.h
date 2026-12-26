// Whether Echo's engine can be run at all, so that a system upgrade that takes
// a library away is said plainly instead of "the engine didn't start".
#pragma once

#include <QString>

namespace EngineHealth {

enum class State {
    Ok,
    Missing,      // not built or not installed
    NeedsRebuild, // the loader can't start it: a library is gone or too old
    Broken,       // it runs and fails
};

struct Result {
    State state = State::Ok;
    // The library for NeedsRebuild, else the first thing it said; may be empty.
    QString detail;
};

// The engine that belongs to this program: beside an installed one in
// ../lib/echo-torrent, beside a built one in engine/. ECHO_APP_ENGINE overrides it.
// Never looked for on PATH. Empty if there is none.
QString binary();

// Runs "binary --version", which loads every library and does nothing else.
// Blocks, so call it off the GUI thread.
Result check(const QString &binary);

} // namespace EngineHealth
