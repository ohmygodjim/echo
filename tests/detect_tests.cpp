// Detection, on what real kernels answered for every shape of VPN
// (fixtures/vpn/*.json, written by record.py in a throwaway machine); the
// provider table and connect commands; the traffic probe; and what it takes
// for the live state to be "on".
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QNetworkDatagram>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUdpSocket>
#include <QtTest>

#include <atomic>
#include <cstring>
#include <thread>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "fixtures.h"
#include "providers.h"
#include "rootside.h"
#include "rpc_support.h"
#include "rpcbackend.h"
#include "tunnelprobe.h"
#include "vpndetect.h"
#include "vpnmonitor.h"

using VpnDetect::Problem;

namespace {

const QString kShapes = QStringLiteral(ECHO_APP_SOURCE_DIR "/tests/fixtures/vpn/");

QJsonObject recording(const QString &shape) {
    QFile file(kShapes + shape + ".json");
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

VpnDetect::Snapshot snapshotOf(const QString &shape) {
    const QJsonObject record = recording(shape);
    const auto bytes = [](const QJsonValue &value) { return QByteArray::fromHex(value.toString().toLatin1()); };
    VpnDetect::Snapshot snapshot;
    VpnDetect::parseLinks(bytes(record.value("links")), &snapshot.links);
    VpnDetect::parseAddresses(bytes(record.value("addresses")), &snapshot.links);
    for (const QJsonValue &route : record.value("v4").toArray())
        snapshot.v4 << VpnDetect::parseRoute(bytes(route));
    for (const QJsonValue &route : record.value("v6").toArray())
        snapshot.v6 << VpnDetect::parseRoute(bytes(route));
    snapshot.valid = !snapshot.links.isEmpty();
    return snapshot;
}

const char *word(Problem problem) {
    static const char *const words[] = {"ok",       "physical", "bridge", "virtual", "loopback", "enslaved",
                                        "down",     "noaddress", "mesh",  "split",   "notrouted"};
    return words[int(problem)];
}

// "name kind verdict" for each tunnel, in the recording's order.
QStringList listed(const VpnDetect::Snapshot &snapshot) {
    QStringList lines;
    for (const VpnDetect::Candidate &c : VpnDetect::candidates(snapshot))
        lines << QString("%1 %2 %3").arg(c.link.name, c.kind, word(c.problem));
    return lines;
}

QString script(const QTemporaryDir &dir, const QString &name, const QByteArray &body) {
    const QString path = dir.filePath(name);
    write(path, "#!/bin/sh\n" + body + "\n");
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
}

const QByteArray kInvocation = "0123456789abcdef0123456789abcdef";

class ProbeSocketServer {
public:
    ~ProbeSocketServer() {
        m_stop.store(true);
        if (m_thread.joinable())
            m_thread.join();
        if (m_listenFd >= 0)
            ::close(m_listenFd);
        if (!m_path.isEmpty())
            ::unlink(m_path.constData());
    }

    bool listen(const QString &path, const QByteArray &payload) {
        m_path = QFile::encodeName(path);
        ::unlink(m_path.constData());
        m_listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (m_listenFd < 0)
            return false;
        sockaddr_un addr{};
        if (size_t(m_path.size()) >= sizeof addr.sun_path)
            return false;
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, m_path.constData(), size_t(m_path.size()) + 1);
        if (::bind(m_listenFd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) != 0
            || ::listen(m_listenFd, 8) != 0)
            return false;
        m_thread = std::thread([this, payload] {
            while (!m_stop.load()) {
                pollfd pfd{m_listenFd, POLLIN, 0};
                if (::poll(&pfd, 1, 50) <= 0)
                    continue;
                const int fd = ::accept4(m_listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd < 0)
                    continue;
                (void)::send(fd, payload.constData(), size_t(payload.size()), MSG_NOSIGNAL);
                ::close(fd);
            }
        });
        return true;
    }

private:
    QByteArray m_path;
    int m_listenFd = -1;
    std::atomic_bool m_stop{false};
    std::thread m_thread;
};

} // namespace

class DetectTests : public QObject {
    Q_OBJECT

private slots:
    void shapes_data() {
        QTest::addColumn<QStringList>("tunnels");
        QTest::addColumn<QString>("picked");
        const auto row = [](const char *shape, const QStringList &tunnels, const char *picked) {
            QTest::newRow(shape) << tunnels << QString(picked);
        };
        row("no-vpn", {}, "");
        row("nordlynx", {"nordlynx wireguard ok"}, "nordlynx");
        row("nordwhisper", {"qtun tun ok"}, "qtun");
        row("nordvpn-openvpn-tun", {"nordtun tun ok"}, "nordtun");
        row("nordvpn-ovpn-dco", {"nordtun ovpn ok"}, "nordtun");
        row("meshnet-only", {"nordlynx wireguard mesh"}, "");
        row("nordlynx-meshnet", {"nordlynx wireguard ok"}, "nordlynx");
        row("mullvad", {"wg0-mullvad wireguard ok"}, "wg0-mullvad");
        row("pia", {"wgpia0 wireguard ok"}, "wgpia0");
        row("surfshark", {"surfshark0 wireguard ok"}, "surfshark0");
        // The kill switch's dummies hold routes and are not offered.
        row("proton-killswitch", {"proton0 wireguard ok"}, "proton0");
        row("wg-quick", {"wg0 wireguard ok"}, "wg0");
        row("split-work", {"work wireguard notrouted"}, "");
        row("split-half", {"half wireguard split"}, "");
        row("tailscale", {"tailscale0 tun mesh"}, "");
        // Usable through an exit node, but never picked for anyone.
        row("tailscale-exit", {"tailscale0 tun ok"}, "");
        row("two-vpns", {"wg0 wireguard ok", "proton0 wireguard notrouted"}, "wg0");
        row("tunnel-down", {"wg0 wireguard down"}, "");
        row("other-kinds", {"noaddr tun noaddress"}, "");
    }
    void shapes() {
        QFETCH(QStringList, tunnels);
        QFETCH(QString, picked);
        const VpnDetect::Snapshot snapshot = snapshotOf(QTest::currentDataTag());
        QVERIFY(snapshot.valid);
        QCOMPARE(snapshot.v4.size(), VpnDetect::publicV4().size());
        QCOMPARE(listed(snapshot), tunnels);
        QCOMPARE(VpnDetect::preselect(VpnDetect::candidates(snapshot)), picked);
    }

    // What is not a tunnel says what it is instead, and is never listed.
    void otherKinds() {
        const VpnDetect::Snapshot snapshot = snapshotOf("other-kinds");
        const auto is = [&snapshot](const char *name) {
            const VpnDetect::Link *link = snapshot.find(name);
            return link ? QString(word(VpnDetect::problem(*link, snapshot))) : QString("absent");
        };
        QCOMPARE(is("up0"), QString("virtual")); // a veth, here
        QCOMPARE(is("br0"), QString("bridge"));
        for (const char *name : {"veth0", "veth1", "tap0", "dum0", "vlan0", "mv0"})
            QCOMPARE(is(name), QString("virtual"));
        QCOMPARE(is("lo"), QString("loopback"));
        VpnDetect::Link card;
        card.name = "enp1s0";
        card.up = true;
        QCOMPARE(VpnDetect::problem(card, snapshot), Problem::Physical);
        QCOMPARE(VpnDetect::problemText(Problem::Physical), QString("Ordinary network card, not a VPN tunnel"));
        VpnDetect::Link slave;
        slave.kind = "wireguard";
        slave.up = true;
        slave.master = 3;
        QCOMPARE(VpnDetect::problem(slave, snapshot), Problem::Enslaved);
        for (const Problem problem : {Problem::Physical, Problem::Bridge, Problem::Mesh, Problem::Split})
            QVERIFY(!VpnDetect::problemText(problem).isEmpty());
    }

    // The sysfs check the window makes on a typed name agrees with the kernel
    // kinds that were recorded.
    void typedNames_data() {
        QTest::addColumn<QString>("shape");
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("tunnel");
        QTest::newRow("wireguard") << "nordlynx" << "nordlynx" << true;
        QTest::newRow("ovpn") << "nordvpn-ovpn-dco" << "nordtun" << true;
        QTest::newRow("tun") << "nordvpn-openvpn-tun" << "nordtun" << true;
        QTest::newRow("tap") << "other-kinds" << "tap0" << false;
        QTest::newRow("bridge") << "other-kinds" << "br0" << false;
        QTest::newRow("dummy") << "other-kinds" << "dum0" << false;
    }
    void typedNames() {
        QFETCH(QString, shape);
        QFETCH(QString, name);
        QFETCH(bool, tunnel);
        const QJsonObject entry = recording(shape).value("sysfs").toObject().value(name).toObject();
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir(name));
        for (const QString &file : {QString("uevent"), QString("tun_flags")})
            if (entry.contains(file))
                QVERIFY(write(dir.filePath(name + "/" + file), entry.value(file).toString().toLatin1()));
        QCOMPARE(RootSide::interfaceProblem(name, dir.path()).isEmpty(), tunnel);
    }

    void garbageIsNotRead() {
        QList<VpnDetect::Link> links;
        const QByteArray whole = QByteArray::fromHex(recording("nordlynx").value("links").toString().toLatin1());
        for (qsizetype length = 0; length < whole.size(); length += 7)
            VpnDetect::parseLinks(whole.left(length), &links);
        VpnDetect::parseLinks(QByteArray(64, '\xff'), &links);
        QVERIFY(!VpnDetect::parseRoute("nonsense").reachable);
    }

    void providers_data() {
        QTest::addColumn<QString>("interface");
        QTest::addColumn<QString>("address");
        QTest::addColumn<QString>("profile");
        QTest::addColumn<bool>("wgQuick");
        QTest::addColumn<QString>("name");
        const auto row = [](const char *interface, const char *address, const char *profile, bool quick,
                            const char *name) {
            QTest::newRow(qPrintable(QString("%1 %2 %3").arg(interface, profile, name)))
                << QString(interface) << QString(address) << QString(profile) << quick << QString(name);
        };
        row("nordlynx", "10.5.0.2", "", false, "NordVPN");
        row("nordtun", "10.8.0.2", "", false, "NordVPN");
        row("qtun", "10.3.0.2", "", false, "NordVPN");
        row("wg0-mullvad", "10.64.0.2", "", false, "Mullvad");
        row("proton0", "10.2.0.2", "", false, "Proton VPN");
        row("wgpia0", "10.0.0.2", "", false, "PIA");
        row("surfshark0", "10.14.0.2", "", false, "Surfshark");
        row("wg3", "10.14.0.2", "", false, "Surfshark");
        row("tailscale0", "100.100.1.1", "", false, "Tailscale");
        row("wg0", "10.7.0.2", "", true, "wg-quick");
        row("wg0", "10.7.0.2", "Home", false, "NetworkManager");
        row("wg0", "10.7.0.2", "Mullvad SE", false, "Mullvad");
        row("wg0", "10.7.0.2", "", false, "");
        row("tun0", "10.8.0.6", "", false, "");
    }
    void providers() {
        QFETCH(QString, interface);
        QFETCH(QString, address);
        QFETCH(QString, profile);
        QFETCH(bool, wgQuick);
        QFETCH(QString, name);
        QCOMPARE(Providers::name({interface, {address}, profile, wgQuick}), name);
    }

    void networkManagerProfiles() {
        const QString id = "5f0a7f0e-0000-4000-8000-000000000001", other = "5f0a7f0e-0000-4000-8000-000000000002";
        const auto links = Providers::parseNmDevices(
            ("wg0:connected:" + id + ":My\\: VPN\nnordlynx:connected (externally):" + other
             + ":nordlynx\nenp1s0:unavailable::\n").toUtf8());
        QCOMPARE(links.size(), 1);
        QCOMPARE(links[0].interface, QString("wg0"));
        QCOMPARE(links[0].uuid, id);
        QCOMPARE(links[0].profile, QString("My: VPN"));
        QCOMPARE(Providers::parseNmWireGuard((id + ":wireguard\n" + other + ":802-3-ethernet\n").toUtf8()),
                 QStringList{id});
        const auto profiles = Providers::parseNmProfiles(
            (id + "\nwg0\nHome\n\n" + other + "\nwg1\nAway\n").toUtf8());
        QCOMPARE(profiles.size(), 2);
        QCOMPARE(profiles[1].interface, QString("wg1"));
        QCOMPARE(profiles[1].uuid, other);
    }

    void connectCommands() {
        QTemporaryDir dir;
        const Providers::Programs programs{script(dir, "nordvpn", ""), script(dir, "mullvad", ""),
                                           script(dir, "nmcli", "")};
        const QString id = "5f0a7f0e-0000-4000-8000-000000000001";
        QCOMPARE(Providers::connectCommand({}, "NordVPN", {}, programs).arguments, QStringList{"connect"});
        QCOMPARE(Providers::connectCommand({}, "Mullvad", {}, programs).program, programs.mullvad);
        // A profile of NetworkManager's own goes by NetworkManager.
        const Providers::Command up = Providers::connectCommand({}, "NordVPN", id, programs);
        QCOMPARE(up.program, programs.nmcli);
        QCOMPARE(up.arguments, (QStringList{"--wait", "60", "connection", "up", "uuid", id}));
        // Yours comes first, and nothing is guessed for the others.
        QCOMPARE(Providers::connectCommand({programs.nmcli, "x"}, "NordVPN", id, programs).arguments,
                 QStringList{"x"});
        for (const char *provider : {"Surfshark", "PIA", "Proton VPN", "wg-quick", ""})
            QVERIFY(!Providers::connectCommand({}, provider, {}, programs).isValid());
        QVERIFY(!Providers::connectCommand({}, "NordVPN", {}, {dir.filePath("gone"), {}, {}}).isValid());
        QVERIFY(!Providers::connectCommand({"nordvpn"}, "", {}, programs).isValid());
        QVERIFY(!Providers::connectCommand({}, {}, "no uuid; rm", programs).isValid());
    }

    void connectProblems_data() {
        QTest::addColumn<int>("which");
        QTest::addColumn<QByteArray>("said");
        QTest::addColumn<QString>("has");
        QTest::newRow("nord signed out") << 0 << QByteArray("\x1b[31mYou are not logged in.\x1b[0m")
                                         << "isn't signed in";
        QTest::newRow("nord group") << 0 << QByteArray("Whoops! Permission denied accessing /run/nordvpn/"
                                                       "nordvpnd.sock") << "nordvpn group";
        QTest::newRow("nord daemon") << 0 << QByteArray("Cannot reach System Daemon.") << "isn't running";
        QTest::newRow("nord other") << 0 << QByteArray("token=hunter2") << "couldn't connect";
        QTest::newRow("mullvad signed out") << 1 << QByteArray("Error: Not logged in on the account")
                                            << "isn't signed in";
        QTest::newRow("nm password") << 2 << QByteArray("Secrets were required, but not provided") << "password";
        QTest::newRow("nm gone") << 2 << QByteArray("Error: unknown connection 'x'.") << "was removed";
    }
    void connectProblems() {
        QFETCH(int, which);
        QFETCH(QByteArray, said);
        QFETCH(QString, has);
        const Providers::Programs programs;
        const QString program = which == 0 ? programs.nordvpn : which == 1 ? programs.mullvad : programs.nmcli;
        const QString told = Providers::connectProblem({program, {}}, programs, said, false);
        QVERIFY2(told.contains(has), qPrintable(told));
        QVERIFY(!told.contains("hunter2"));
    }

    void probeQuestionHoldsNothing() {
        const QByteArray query = TunnelProbe::question(0x1234);
        QCOMPARE(query, QByteArray::fromHex("123401000001000000000000" "0000020001"));
        QByteArray reply = query;
        reply[2] = char(reply[2] | 0x80);
        QVERIFY(TunnelProbe::answers(reply, 0x1234));
        QVERIFY(!TunnelProbe::answers(query, 0x1234));
        QVERIFY(!TunnelProbe::answers(reply, 0x1235));
        QCOMPARE(TunnelProbe::servers("# x\nnameserver 10.5.0.1\nnameserver ::1\nnameserver nonsense\n"
                                      "options edns0\nnameserver 10.5.0.2\n"),
                 (QList<QByteArray>{"10.5.0.1", "10.5.0.2"}));
    }

    // Over loopback, which stands for the tunnel: index 1.
    void probeAsksOverTheInterface() {
        QUdpSocket server;
        QVERIFY(server.bind(QHostAddress::LocalHost, 0));
        const int port = server.localPort();
        std::atomic<bool> answered{false}, done{false};
        QThread *asker = QThread::create([&] {
            answered = TunnelProbe::ask(1, {"127.0.0.1"}, port, 500);
            done = true;
        });
        asker->start();
        while (!done) {
            if (server.waitForReadyRead(50) && server.hasPendingDatagrams()) {
                const QNetworkDatagram query = server.receiveDatagram();
                QByteArray reply = query.data();
                reply[2] = char(reply[2] | 0x80);
                server.writeDatagram(query.makeReply(reply));
            }
        }
        asker->wait();
        delete asker;
        QVERIFY(answered);
        QVERIFY(!TunnelProbe::ask(1, {"127.0.0.1"}, port, 100)); // nobody answers now
        QVERIFY(!TunnelProbe::ask(1, {}, port, 100));
    }

    void probeReportsGoStale() {
        using Lock::Check;
        const QByteArray yes = TunnelProbe::report(7, true, 1000);
        QCOMPARE(TunnelProbe::read(yes, 7, 1000), Check::Passed);
        QCOMPARE(TunnelProbe::read(TunnelProbe::report(7, false, 1000), 7, 1000), Check::Failed);
        QCOMPARE(TunnelProbe::read(yes, 8, 1000), Check::Unknown);
        QCOMPARE(TunnelProbe::read(yes, 7, 1000 + TunnelProbe::kStaleSeconds + 1), Check::Unknown);
        QCOMPARE(TunnelProbe::read(yes, 7, 990), Check::Unknown); // from another boot
        QCOMPARE(TunnelProbe::read("{}", 7, 1000), Check::Unknown);
        // Asleep since it was written: young or not, it proves nothing.
        QCOMPARE(TunnelProbe::read(TunnelProbe::report(7, true, 1000, 0), 7, 1001, 20), Check::Unknown);
        QCOMPARE(TunnelProbe::read(TunnelProbe::report(7, true, 1000, 20), 7, 1001, 20), Check::Passed);
    }

    // Without the restriction the packet goes out, and the engine isn't started.
    void selfTestFailsUnrestricted() {
        QVERIFY(!TunnelProbe::restrictionHolds());
        QProcess process;
        process.start(ECHO_APP_BINARY, {"self-test"});
        QVERIFY(process.waitForFinished(10000));
        QCOMPARE(process.exitCode(), 1);
    }

    void recordMustBeItsOwners() {
        QTemporaryDir dir;
        QVERIFY(QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        const QString path = dir.filePath("tunnel.json");
        QVERIFY(write(path, "{}"));
        const auto mode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
        QVERIFY(QFile::setPermissions(path, mode));
        QCOMPARE(RootSide::readRecordFile(path, ::getuid()), QByteArray("{}"));
        QCOMPARE(RootSide::readRecordFile(path, ::getuid() + 1), QByteArray()); // not root's
        QVERIFY(QFile::setPermissions(path, mode | QFile::WriteOther));
        QCOMPARE(RootSide::readRecordFile(path, ::getuid()), QByteArray());
        QVERIFY(QFile::setPermissions(path, mode));
        QVERIFY(QFile::link(path, dir.filePath("link.json")));
        QCOMPARE(RootSide::readRecordFile(dir.filePath("link.json"), ::getuid()), QByteArray());
        QVERIFY(QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                                      | QFile::WriteOther | QFile::ExeOther));
        QCOMPARE(RootSide::readRecordFile(path, ::getuid()), QByteArray());
    }

    void unitsAreReadAsSystemdPrintsThem() {
        const QByteArray shown = "Id=e.service\nActiveState=active\nMainPID=42\nInvocationID=" + kInvocation
            + "\nRestrictNetworkInterfaces=wg0\n\nId=w.service\nActiveState=active\nMainPID=7\nInvocationID=\n";
        RootSide::UnitState unit = RootSide::parseUnits(shown, "e.service", "w.service");
        QVERIFY(unit.known && unit.watching);
        QCOMPARE(unit.mainPid, 42);
        QCOMPARE(unit.restriction, QString("wg0"));
        RootSide::TunnelRecord record;
        record.valid = true;
        record.interface = "wg0";
        record.invocation = QString::fromLatin1(kInvocation);
        using Lock::Check;
        QCOMPARE(RootSide::unitProof(record, unit, 42), Check::Passed);
        QCOMPARE(RootSide::unitProof(record, unit, 43), Check::Unknown);
        QCOMPARE(RootSide::unitProof(record, {}, 42), Check::Unknown);
        // As the 1.0 unit has it: the name nothing can have, and the tunnel.
        unit.restriction = "echo-none-never-exists wg0";
        QCOMPARE(RootSide::unitProof(record, unit, 42), Check::Passed);
        for (const char *restriction :
             {"", "~wg0", "wg0 eth0", "wg1", "echo-none-never-exists", "echo-none-never-exists wg0 eth0"}) {
            unit.restriction = restriction;
            QCOMPARE(RootSide::unitProof(record, unit, 42), Check::Failed);
        }
        unit.restriction = "wg0";
        unit.watching = false;
        QCOMPARE(RootSide::unitProof(record, unit, 42), Check::Unknown);
        unit.watching = true;
        record.invocation.clear();
        QCOMPARE(RootSide::unitProof(record, unit, 42), Check::Unknown);
    }

    void diskThatCanBeTakenOut() {
        QTemporaryDir dir;
        const auto disk = [&dir](const QString &path, const QString &numbers, const char *removable) {
            const QString at = dir.filePath("devices/" + path);
            QDir().mkpath(at + "/part");
            write(at + "/removable", removable);
            write(at + "/part/partition", "1");
            QDir().mkpath(dir.filePath("block"));
            QFile::link(at + "/part", dir.filePath("block/" + numbers));
        };
        disk("pci0/nvme/nvme0n1", "259:1", "0\n");
        disk("pci0/usb2/sda", "8:1", "0\n");
        disk("pci0/mmc/mmcblk0", "179:1", "1\n");
        const QString table = dir.filePath("mounts");
        QVERIFY(write(table, "1 0 259:1 / /mnt/inside rw - ext4 /dev/nvme0n1p1 rw\n"
                             "2 0 8:1 / /mnt/usb rw - exfat /dev/sda1 rw\n"
                             "3 0 179:1 / /mnt/card rw - exfat /dev/mmcblk0p1 rw\n"
                             "4 0 0:50 / /mnt/share rw - nfs server:/films rw\n"));
        const auto fixed = [&](const char *mount) { return Probe::fixedDisk(mount, table, dir.filePath("block")); };
        QVERIFY(fixed("/mnt/inside"));
        QVERIFY(fixed("/mnt/share"));
        QVERIFY(!fixed("/mnt/usb"));
        QVERIFY(!fixed("/mnt/card"));
        QVERIFY(!fixed("/mnt/nothing"));
    }

    // Loopback stands for the locked tunnel, and every other piece of proof is
    // made up, so that each can be taken away in turn.
    void onNeedsEveryPieceLive_data() {
        QTest::addColumn<QString>("broken");
        QTest::addColumn<QString>("state");
        const auto row = [](const char *broken, const char *state) {
            QTest::newRow(broken) << QString(broken) << QString(state);
        };
        row("nothing", "on");
        row("no record", "none");
        row("record not root's", "none");
        row("another index", "mismatch");
        row("no table", "failed");
        row("table unsaid", "unverified");
        row("other restriction", "failed");
        row("no restriction", "failed");
        row("other invocation", "unverified");
        row("no watcher", "unverified");
        row("other main process", "unverified");
        row("routed elsewhere", "down");
        row("another kind", "mismatch");
        row("probe failed", "noTraffic");
        row("probe stale", "unverified");
        row("probe missing", "unverified");
        row("socket elsewhere", "down");
        row("no engine", "down");
    }
    void onNeedsEveryPieceLive() {
        QFETCH(QString, broken);
        QFETCH(QString, state);
        QTemporaryDir dir;
        QVERIFY(QFile::setPermissions(dir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        QVERIFY(QDir(dir.path()).mkdir("dl"));
        RpcOptions options = throwawayOptions(dir.path());
        options.tunnelRecord = dir.filePath("tunnel.json");
        options.recordOwner = broken == "record not root's" ? ::getuid() + 1 : ::getuid();
        options.unit = "e.service";
        options.startCommand.clear();
        const bool engine = broken != "no engine";
        options.findDaemon = [engine](const QString &) { return engine ? qint64(::getpid()) : qint64(0); };
        options.probeSockets = [broken](qint64, int) {
            Probe::Sockets sockets;
            sockets.read = true;
            sockets.served = true;
            sockets.tie = broken == "socket elsewhere" ? Probe::Tie::Exposed : Probe::Tie::Tied;
            return sockets;
        };
        options.snapshot = [broken] {
            VpnDetect::Snapshot snapshot;
            VpnDetect::Link link;
            link.index = 1;
            link.name = "lo";
            link.kind = broken == "another kind" ? "dummy" : "wireguard";
            link.up = true;
            link.v4 << "127.0.0.1";
            snapshot.links << link;
            snapshot.v4 << VpnDetect::Route{true, broken == "routed elsewhere" ? 2 : 1};
            snapshot.valid = true;
            return snapshot;
        };
        options.unitState = [broken] {
            RootSide::UnitState unit;
            unit.known = true;
            unit.mainPid = broken == "other main process" ? 1 : ::getpid();
            unit.invocation = QString::fromLatin1(kInvocation);
            unit.restriction = broken == "other restriction" ? "eth0" : broken == "no restriction" ? "" : "lo";
            unit.watching = broken != "no watcher";
            return unit;
        };
        if (broken != "no record") {
            QJsonObject record{{"schema", 1},       {"name", "lo"},
                               {"kind", "wireguard"}, {"ifindex", broken == "another index" ? 9 : 1},
                               {"v4", "127.0.0.1"}, {"state", "locked"},
                               {"invocation", QString::fromLatin1(broken == "other invocation"
                                                                      ? QByteArray(32, 'f') : kInvocation)}};
            if (broken != "table unsaid")
                record.insert("table", broken != "no table");
            QVERIFY(write(options.tunnelRecord, QJsonDocument(record).toJson()));
        }
        TunnelProbe::setExpectedCgroupForTests(TunnelProbe::ownCgroup());
        const auto resetCgroup = qScopeGuard([] { TunnelProbe::setExpectedCgroupForTests({}); });
        ProbeSocketServer probeServer;
        if (broken != "probe missing") {
            const QByteArray payload = TunnelProbe::report(
                1, broken != "probe failed", TunnelProbe::now() - (broken == "probe stale" ? 600 : 0));
            QVERIFY(probeServer.listen(dir.filePath(TunnelProbe::kSocketName), payload));
        }
        StandIn daemon;
        daemon.answer = [](const StandIn::Request &r) {
            if (r.method == "session_get")
                return StandIn::result(r, {{"peer_port", 51415}, {"lpd_enabled", false},
                                           {"port_forwarding_enabled", false}});
            return StandIn::result(r, {{"torrents", QJsonArray()}});
        };
        QVERIFY(daemon.listen(options.socketPath));
        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QTRY_COMPARE(session.vpn.lockState(), state);
        QTest::qWait(300); // and stays
        QCOMPARE(session.vpn.lockState(), state);
        QCOMPARE(session.vpn.statusText().startsWith("Protected"), false);
    }

    void probeSocketRejectsWrongCgroup() {
        QTemporaryDir dir("/tmp/echo-probe-XXXXXX");
        QVERIFY(dir.isValid());
        const QString sockPath = dir.filePath(TunnelProbe::kSocketName);
        const QByteArray payload = TunnelProbe::report(1, true, TunnelProbe::now());
        ProbeSocketServer server;
        QVERIFY(server.listen(sockPath, payload));

        const QByteArray wrongCgroup = "0::/system.slice/echo-torrent-engine@other.service";
        QByteArray fetched;
        QVERIFY(!TunnelProbe::fetch(sockPath, wrongCgroup, &fetched));
        QVERIFY(fetched.isEmpty());

        const QByteArray own = TunnelProbe::ownCgroup();
        QVERIFY(!own.isEmpty());
        QVERIFY(TunnelProbe::fetch(sockPath, own, &fetched));
        QCOMPARE(fetched, payload);

        QVERIFY(QDir(dir.path()).mkdir("dl"));
        RpcOptions options = throwawayOptions(dir.path());
        options.unit = "echo-torrent-engine@other.service";
        options.findDaemon = [](const QString &) { return qint64(::getpid()); };
        options.snapshot = [] {
            VpnDetect::Snapshot snapshot;
            VpnDetect::Link link;
            link.index = 1;
            link.name = "lo";
            link.kind = "wireguard";
            link.up = true;
            link.v4 << "127.0.0.1";
            snapshot.links << link;
            snapshot.v4 << VpnDetect::Route{true, 1};
            snapshot.valid = true;
            return snapshot;
        };
        options.unitState = [] {
            RootSide::UnitState unit;
            unit.known = true;
            unit.mainPid = ::getpid();
            unit.invocation = QString::fromLatin1(kInvocation);
            unit.restriction = "lo";
            unit.watching = true;
            return unit;
        };
        options.tunnelRecord = dir.filePath("tunnel.json");
        QJsonObject record{{"schema", 1}, {"name", "lo"}, {"kind", "wireguard"}, {"ifindex", 1},
                           {"v4", "127.0.0.1"}, {"state", "locked"}, {"table", true},
                           {"invocation", QString::fromLatin1(kInvocation)}};
        QVERIFY(write(options.tunnelRecord, QJsonDocument(record).toJson()));

        TunnelProbe::setExpectedCgroupForTests(wrongCgroup);
        const auto resetCgroup = qScopeGuard([] { TunnelProbe::setExpectedCgroupForTests({}); });
        const RpcBackend::Sight sight = RpcBackend::see(options, 51415, ::getpid(), 0, true);
        QCOMPARE(sight.probe, Lock::Check::Unknown);
    }

    // With nothing locked the one usable tunnel is offered picked, and nothing
    // is locked by that.
    void offersTheOnlyTunnelWithoutLockingIt() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("dl"));
        RpcOptions options = throwawayOptions(dir.path());
        options.snapshot = [] { return snapshotOf("nordlynx"); };
        options.findDaemon = [](const QString &) { return qint64(0); };
        options.startCommand.clear();
        Session session(std::make_unique<RpcBackend>(options));
        session.start();
        QTRY_VERIFY(session.isReady());
        QCOMPARE(session.vpn.selectedInterface(), QString("nordlynx"));
        QVERIFY(!session.vpn.configured());
        QCOMPARE(session.vpn.interfaceName(), QString());
        QCOMPARE(session.vpn.lockState(), QString("none"));
        QCOMPARE(session.vpn.detected().size(), 1);
        const QVariantMap found = session.vpn.detected().first().toMap();
        QCOMPARE(found.value("provider").toString(), QString("NordVPN"));
        QVERIFY(found.value("usable").toBool() && found.value("carriesPublicRoute").toBool());
        QVERIFY(!found.value("approved").toBool());
        QCOMPARE(session.vpn.validateInterface("nordlynx-gone"), QString());
    }

    void probeSocketResponsiveDuringSilentDns() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile ifFile(dir.filePath("vpn-ifindex"));
        QVERIFY(ifFile.open(QIODevice::WriteOnly));
        ifFile.write("1\n"); // loopback: DNS query goes unanswered / fails silently
        ifFile.close();

        const QByteArray cgroup = TunnelProbe::ownCgroup();
        if (cgroup.isEmpty())
            QSKIP("no cgroup v2 line available");

        TunnelProbe::startBeside(dir.path().toUtf8());
        const QString sockPath = dir.filePath(TunnelProbe::kSocketName);
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(sockPath), 2000);

        // Even while the prober is waiting on a silent DNS attempt, fetch() must
        // return quickly instead of blocking on the DNS timeout.
        QElapsedTimer timer;
        timer.start();
        QByteArray out;
        TunnelProbe::fetch(sockPath, cgroup, &out);
        const qint64 elapsedMs = timer.elapsed();
        QVERIFY2(elapsedMs < 300, qPrintable(QString("fetch() blocked for %1 ms").arg(elapsedMs)));
    }

    // The same, on a kernel of its own: run again inside a user and network
    // namespace, where nothing of the host's is touched.
    void liveNamespace() {
        if (qEnvironmentVariableIsSet("ECHO_DETECT_LIVE"))
            return inNamespace();
        QProcess probe;
        probe.start("unshare", {"--user", "--map-root-user", "--net", "true"});
        if (!probe.waitForFinished(10000) || probe.exitCode() != 0)
            QSKIP("unprivileged user namespaces aren't available here");
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("ECHO_DETECT_LIVE", "1");
        environment.remove("GITHUB_PERSONAL_ACCESS_TOKEN");
        process.setProcessEnvironment(environment);
        process.setProcessChannelMode(QProcess::MergedChannels);
        process.start("unshare", {"--user", "--map-root-user", "--net", QCoreApplication::applicationFilePath(),
                                  "liveNamespace"});
        QVERIFY(process.waitForFinished(60000));
        const QByteArray said = process.readAll();
        if (process.exitCode() != 0 || said.contains("SKIP"))
            qWarning().noquote() << said;
        QCOMPARE(process.exitCode(), 0);
    }

private:
    void inNamespace() {
        const auto ip = [](const QString &arguments) {
            return QProcess::execute("ip", arguments.split(' ')) == 0;
        };
        QVERIFY(ip("link set lo up"));
        if (!ip("link add up0 type dummy"))
            QSKIP("no dummy links in this kernel");
        QVERIFY(ip("addr add 192.168.50.2/24 dev up0") && ip("link set up0 up"));
        QVERIFY(ip("route add default via 192.168.50.1 dev up0 metric 600"));

        RpcOptions options;
        options.programs = {{}, {}, {}};
        options.vpnInterface = "wg7";
        options.bindV4 = "10.7.0.2";
        VpnMonitor monitor(options);
        monitor.start();
        QVERIFY(monitor.candidates().isEmpty());
        QSignalSpy changed(&monitor, &VpnMonitor::changed);

        // A tun device, routed the way NordVPN does it: by a rule that skips
        // marked packets.
        QVERIFY(ip("tuntap add wg7 mode tun"));
        QVERIFY(ip("addr add 10.7.0.2/32 dev wg7") && ip("link set wg7 up"));
        const auto verdict = [&monitor] {
            const auto found = monitor.candidates();
            return found.size() == 1 ? QString(word(found.first().problem)) : QString("%1 found").arg(found.size());
        };
        QTRY_COMPARE(verdict(), QString("notrouted"));
        QVERIFY(monitor.connected());
        QVERIFY(ip("route add default dev wg7 table 205"));
        QVERIFY(ip("rule add priority 32000 table main suppress_prefixlength 0"));
        // A rule alone is noticed.
        changed.clear();
        QVERIFY(ip("rule add priority 32001 not fwmark 0xe1f1 table 205"));
        QTRY_COMPARE(verdict(), QString("ok"));
        QVERIFY(!changed.isEmpty());
        QVERIFY(ip("rule del priority 32001"));
        QTRY_COMPARE(verdict(), QString("notrouted"));
        QVERIFY(ip("link del wg7"));
        QTRY_COMPARE(verdict(), QString("0 found"));
        QVERIFY(!monitor.connected());

        // And a real WireGuard link, where the kernel can make one here.
        if (ip("link add wg8 type wireguard")) {
            QVERIFY(ip("addr add 10.8.0.2/32 dev wg8") && ip("link set wg8 up"));
            QVERIFY(ip("route add 0.0.0.0/1 dev wg8"));
            QTRY_COMPARE(verdict(), QString("split"));
            QVERIFY(ip("route add 128.0.0.0/1 dev wg8"));
            QTRY_COMPARE(verdict(), QString("ok"));
            QCOMPARE(monitor.candidates().first().kind, QString("wireguard"));
        }
    }
};

QTEST_GUILESS_MAIN(DetectTests)
#include "detect_tests.moc"
