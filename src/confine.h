// The last thing between the engine's unit and the daemon: what systemd has no
// setting for. Abstract Unix sockets have no path to hide and belong to the
// network, which the engine shares with your desktop, so Landlock is asked to
// shut them, and signals to anything outside, before the daemon is run.
#pragma once

// Runs argv[0] with arguments argv, confined. Returns only if it couldn't, with
// an exit code; nothing is run unconfined.
int confineAndExec(char *const argv[]);
