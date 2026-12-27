// How Echo's daemon is bound to the VPN and how it reserves disk space, as the
// engine tests settled it. The kill switch itself is the unit's interface
// restriction (share/system/echo-torrent-engine.service.in); the bind addresses
// are the second line.
#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>

namespace EnginePolicy {

// The address Surfshark's WireGuard puts on the tunnel.
inline const char *const kBindV4 = "10.14.0.2";
// The tunnel carries no IPv6, so the daemon is bound to an address no
// interface has (the documentation range), and speaks none. "::1" would have
// it try, and leak the attempts.
inline const char *const kBindV6 = "2001:db8::1";
inline const char *const kVpnInterface = "surfshark0";
// Bound while the locked tunnel is away and its address unknown: no one's
// (documentation range), so nothing is served until it is back.
inline const char *const kNoAddress = "192.0.2.1";
// Not Transmission's default, so another client on this machine can keep it.
constexpr int kPeerPort = 51415;

// Transmission's "preallocation": 0 none, 1 sparse (its default), 2 full.
// exFAT has no sparse files, so a new file is blank-filled either way.
constexpr int kPreallocation = 1;

// The daemon's unit lets it use this interface only, decided when
// it starts, so it is restarted whenever the tunnel comes back: by
// NetworkManager (share/system/90-echo-torrent-engine), not by the window.

// The settings.json written before the daemon's first run. Keys are spelled as
// 4.1.4 writes them back, so no setting ever exists twice.
QJsonObject initialSettings(const QString &socketPath, const QString &downloadDir,
                            const QString &bindV4 = kBindV4, const QString &bindV6 = kBindV6,
                            int peerPort = kPeerPort);

// The settings.json the daemon is about to read: the name of the first setting
// that would make it unsafe or unreachable for Echo, "settings.json" if the
// file itself can't be relied on, else empty.
//
// The daemon reads both spellings of a key ("lpd-enabled", "lpd_enabled") and
// lets "_" win, and falls back to its own defaults (RPC open on 0.0.0.0 without
// a password, port forwarding and local discovery on) for what is missing or
// what it can't parse. So: every key once, in either spelling, the dangerous
// defaults overridden in so many words, and only JSON that certainly parses.
QString unsafeSetting(const QByteArray &json, const QString &bindV4 = kBindV4, const QString &bindV6 = kBindV6);

// The same file made safe: whatever isn't about safety is kept. One that can't
// be relied on at all is replaced by the settings of a first run.
QByteArray repairedSettings(const QByteArray &json, const QString &socketPath, const QString &downloadDir,
                            const QString &bindV4 = kBindV4, const QString &bindV6 = kBindV6,
                            int peerPort = kPeerPort);

} // namespace EnginePolicy
