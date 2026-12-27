// The last thing between the engine's unit and the daemon: what systemd has no
// setting for. Abstract Unix sockets have no path to hide and belong to the
// network, which the engine shares with your desktop, so Landlock is asked to
// shut them, and signals to anything outside, before the daemon is run.
#pragma once

#include <QByteArray>

// Runs argv[0] with arguments argv, confined. Returns only if it couldn't, with
// an exit code; nothing is run unconfined.
int confineAndExec(char *const argv[]);

// The unit binds the user's folders in by name, so one swapped for a link since
// it was allowed would bring another place with it. Asked from inside the
// unit's own view of the disks, which nothing can change any more: is every
// folder there the very one root saw at this start (held.json, "mounts": path to
// "major:minor place-within-its-file-system")? mountinfo is /proc/self/mountinfo.
bool foldersHeld(const QByteArray &foldersJson, const QByteArray &mountinfo);
