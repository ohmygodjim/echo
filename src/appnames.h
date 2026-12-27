// The names and places 1.0's root side is known by. New code takes names from
// here, so that a rename is one change. Nothing installs these yet.
#pragma once

namespace AppNames {

inline const char *const kLockHelper = "/usr/lib/echo-torrent/echo-lock";
inline const char *const kWatchUnit = "echo-torrent-watch.service";
inline const char *const kTunnelRecordDir = "/run/echo-torrent"; // /<user>/tunnel.json
inline const char *const kSystemConfigDir = "/etc/echo-torrent";  // /<user>/vpn.json
// The name the engine's unit holds it to until a VPN is added: over 15
// characters, so that no interface can have it.
inline const char *const kNeverInterface = "echo-none-never-exists";
// A 0.1 install's unit. With it, Echo keeps to that install's names and lock.
inline const char *const kOldEngineUnitFile = "/etc/systemd/system/echo-torrent-engine.service";

} // namespace AppNames
