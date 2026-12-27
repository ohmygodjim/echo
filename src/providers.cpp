#include "providers.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>

namespace Providers {

namespace {

class Text {
    Q_DECLARE_TR_FUNCTIONS(Text)

public:
    static QString problem(const Command &command, const Programs &programs, const QString &said, bool timedOut) {
        const auto has = [&said](std::initializer_list<const char *> any) {
            for (const char *one : any)
                if (said.contains(QLatin1String(one), Qt::CaseInsensitive))
                    return true;
            return false;
        };
        if (command.program == programs.nordvpn) {
            if (has({"not logged in", "nordvpn login"}))
                return tr("NordVPN isn't signed in. Run nordvpn login in a terminal, then try again");
            if (has({"permission denied", "nordvpn group"}))
                return tr("Your account doesn't have permission to use NordVPN. Add it to the nordvpn group, "
                          "then sign out and back in");
            if (has({"daemon", "nordvpnd"}))
                return tr("NordVPN's service isn't running. Start nordvpnd, then try again");
            if (timedOut)
                return tr("NordVPN took too long to answer");
            return tr("NordVPN couldn't connect. Run nordvpn connect in a terminal to see why");
        }
        if (command.program == programs.mullvad) {
            if (has({"not logged in", "no account", "account number", "logged out", "revoked"}))
                return tr("Mullvad isn't signed in. Sign in with the Mullvad app, then try again");
            if (has({"management interface", "daemon", "rpc"}))
                return tr("Mullvad's service isn't running. Start mullvad-daemon, then try again");
            if (timedOut)
                return tr("Mullvad took too long to answer");
            return tr("Mullvad couldn't connect. Run mullvad connect in a terminal to see why");
        }
        if (command.program == programs.nmcli) {
            if (has({"secrets were required", "no valid secrets", "password"}))
                return tr("This VPN needs its password. Connect it once from your network settings, then try again");
            if (has({"not authorized", "insufficient privileges"}))
                return tr("Your account doesn't have permission to connect this VPN. Connect it from your network settings");
            if (has({"unknown connection"}))
                return tr("This VPN profile was removed. Set the VPN up again");
            if (timedOut)
                return tr("NetworkManager took too long to connect the VPN");
            return tr("NetworkManager couldn't connect the VPN. Connect it from your network settings");
        }
        if (timedOut)
            return tr("The VPN connect command took too long");
        // Your own command: its last line says more than Echo could.
        const QString last = said.trimmed().section('\n', -1).left(200);
        return last.isEmpty() ? tr("Couldn't connect the VPN") : tr("Couldn't connect the VPN: %1").arg(last);
    }
};

// nmcli -t writes ':' and '\' in a value as '\:' and '\\'.
QStringList fields(const QByteArray &line) {
    QStringList all;
    QByteArray one;
    for (qsizetype i = 0; i < line.size(); ++i) {
        if (line[i] == '\\' && i + 1 < line.size()) {
            one += line[++i];
        } else if (line[i] == ':') {
            all << QString::fromUtf8(one);
            one.clear();
        } else {
            one += line[i];
        }
    }
    all << QString::fromUtf8(one);
    return all;
}

bool uuid(const QString &text) {
    return text.size() == 36 && !QUuid::fromString(text).isNull();
}

} // namespace

QList<NmLink> parseNmDevices(const QByteArray &output) {
    QList<NmLink> links;
    for (const QByteArray &line : output.split('\n')) {
        const QStringList row = fields(line);
        if (row.size() < 4 || !uuid(row[2]) || row[1].contains("externally"))
            continue;
        links << NmLink{row[0], row[2], row[3], {}};
    }
    return links;
}

QStringList parseNmWireGuard(const QByteArray &output) {
    QStringList uuids;
    for (const QByteArray &line : output.split('\n')) {
        const QStringList row = fields(line);
        if (row.size() >= 2 && uuid(row[0]) && row[1] == "wireguard")
            uuids << row[0];
    }
    return uuids;
}

QList<NmLink> parseNmProfiles(const QByteArray &output) {
    // Three lines for each, a blank one between.
    QList<NmLink> links;
    QByteArrayList block;
    QByteArrayList lines = output.split('\n');
    lines << QByteArray();
    for (const QByteArray &line : std::as_const(lines)) {
        if (!line.isEmpty()) {
            block << line;
            continue;
        }
        if (block.size() == 3) {
            const QString id = fields(block[0]).value(0), interface = fields(block[1]).value(0);
            if (uuid(id) && !interface.isEmpty())
                links << NmLink{interface, id, fields(block[2]).value(0), "wireguard"};
        }
        block.clear();
    }
    return links;
}

QString name(const Facts &facts) {
    const auto known = [](const QString &text) -> QString {
        const QString lower = text.toLower();
        if (lower == "nordlynx" || lower == "nordtun" || lower == "qtun" || lower.contains("nordvpn"))
            return "NordVPN";
        if (lower.endsWith("-mullvad") || lower.contains("mullvad"))
            return "Mullvad";
        if (lower.startsWith("proton") || lower.startsWith("pvpn"))
            return "Proton VPN";
        if (lower.startsWith("wgpia") || lower.startsWith("pia-") || lower == "pia")
            return "PIA";
        if (lower.startsWith("surfshark"))
            return "Surfshark";
        if (lower.startsWith("tailscale"))
            return "Tailscale";
        return {};
    };
    if (const QString found = known(facts.interface); !found.isEmpty())
        return found;
    // Surfshark's WireGuard profiles are named as their owner likes, but hold
    // this address.
    if (facts.v4.contains("10.14.0.2"))
        return "Surfshark";
    if (!facts.profile.isEmpty()) {
        const QString found = known(facts.profile);
        return found.isEmpty() ? QString("NetworkManager") : found;
    }
    return facts.wgQuick ? QString("wg-quick") : QString();
}

Command connectCommand(const QStringList &own, const QString &provider, const QString &nmUuid,
                       const Programs &programs) {
    const auto runs = [](const QString &program) {
        const QFileInfo file(program);
        return file.isAbsolute() && file.isFile() && file.isExecutable();
    };
    if (!own.isEmpty())
        return runs(own.first()) ? Command{own.first(), own.mid(1)} : Command{};
    if (uuid(nmUuid) && runs(programs.nmcli))
        return {programs.nmcli, {"--wait", "60", "connection", "up", "uuid", nmUuid}};
    if (provider == "NordVPN" && runs(programs.nordvpn))
        return {programs.nordvpn, {"connect"}};
    if (provider == "Mullvad" && runs(programs.mullvad))
        return {programs.mullvad, {"connect"}};
    return {};
}

QString connectProblem(const Command &command, const Programs &programs, const QByteArray &output, bool timedOut) {
    // Spinners and colours are for a terminal.
    static const QRegularExpression escapes("\x1b\\[[0-9;?]*[A-Za-z]");
    QString said = QString::fromUtf8(output).remove(escapes).replace('\r', '\n');
    said.removeIf([](QChar c) { return c != '\n' && !c.isPrint(); });
    return Text::problem(command, programs, said, timedOut);
}

} // namespace Providers
