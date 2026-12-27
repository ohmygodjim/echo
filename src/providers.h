// Whose tunnel it is, for show only (no decision about protection rests on it),
// and how to ask for it to be connected.
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace Providers {

// What NetworkManager says about one interface it has.
struct NmLink {
    QString interface;
    QString uuid;     // of the profile that made it, else empty
    QString profile;  // and its name
    QString type;     // "wireguard", "vpn", "tun"... of a profile that is down
};

// `nmcli -t -f DEVICE,STATE,CON-UUID,CONNECTION device`: only links a profile
// of NetworkManager's made, not those it merely sees ("connected (externally)").
QList<NmLink> parseNmDevices(const QByteArray &output);
// `nmcli -t -f UUID,TYPE connection show`: the uuids of the WireGuard profiles.
QStringList parseNmWireGuard(const QByteArray &output);
// `nmcli -g connection.uuid,connection.interface-name,connection.id connection
// show uuid ...`
QList<NmLink> parseNmProfiles(const QByteArray &output);

struct Facts {
    QString interface;
    QStringList v4;
    QString profile; // NetworkManager's name for it, if a profile made it
    bool wgQuick = false;
};
// "NordVPN", "Mullvad", "Proton VPN", "PIA", "Surfshark", "Tailscale",
// "wg-quick", "NetworkManager", else empty.
QString name(const Facts &facts);

// A program and its arguments, run as they are: no shell, ever.
struct Command {
    QString program;
    QStringList arguments;
    bool isValid() const { return !program.isEmpty(); }
};
struct Programs {
    QString nordvpn = "/usr/bin/nordvpn";
    QString mullvad = "/usr/bin/mullvad";
    QString nmcli = "/usr/bin/nmcli";
};
// The user's own vpnConnectCommand, else NetworkManager for a profile of its
// own, else the provider's client; only a program that is there to run. None
// otherwise.
Command connectCommand(const QStringList &own, const QString &provider, const QString &nmUuid,
                       const Programs &programs);

// Why that command failed, in plain words, translated. output is what it wrote
// on either stream; nothing of it is repeated for a provider's client.
QString connectProblem(const Command &command, const Programs &programs, const QByteArray &output, bool timedOut);

} // namespace Providers
