// The root helper (share/system/echo-lock), run as an ordinary user below a
// folder of its own, with stand-ins for ip, nft, systemctl, nmcli, resolvectl
// and getent. The real kernel, systemd and nftables are the VM tests'.
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <signal.h>
#include <unistd.h>

#include "confine.h"

namespace {

const char *const kNever = "echo-none-never-exists";

void put(const QString &path, const QByteArray &data, bool executable = false) {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(data);
    file.close();
    if (executable)
        QVERIFY(file.setPermissions(file.permissions() | QFile::ExeOwner));
}

QByteArray get(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArrayList lines(const QByteArray &data, const char *start) {
    QByteArrayList found;
    for (const QByteArray &line : data.split('\n'))
        if (line.startsWith(start))
            found << line;
    return found;
}

struct Machine {
    QTemporaryDir dir;
    QString home, root, net, state, helper;

    Machine() {
        home = dir.filePath("home");
        root = dir.filePath("root");
        net = dir.filePath("net");
        state = dir.filePath("state");
        for (const QString &path : {home + "/Downloads", home + "/Films", root + "/etc", net, state,
                                    root + "/proc/self", root + "/sys/fs/cgroup/system.slice/echo-torrent-engine@u.service",
                                    dir.filePath("bin")})
            QDir().mkpath(path);
        helper = QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-lock";
        put(root + "/proc/self/cgroup",
            "0::/system.slice/echo-torrent-engine@u.service\n");
        stub("getent",
             QString("[ \"$1\" = group ] && { echo \"u:x:%2:\"; exit; }\n"
                     "case \"$2\" in u|%1) echo 'u:x:%1:%2::%3:/bin/sh';; other|4242) echo 'other:x:4242:4242::/home/someone:/bin/sh';;\n"
                     "root|0) echo 'root:x:0:0::/root:/bin/sh';; *) exit 2;; esac\n")
                 .arg(::getuid()).arg(::getgid()).arg(home));
        stub("ip", "N=" + net + "\nfor a; do last=$a; done\n"
                   "case \"$*\" in\n"
                   "*' monitor '*) echo $$ >\"" + state + "/mon.ip\"; exec sleep 60 ;;\n"
                   "*'link show dev '*) cat \"$N/$last.link\" 2>/dev/null ;;\n"
                   "*'addr show dev '*) cat \"$N/$last.addr\" 2>/dev/null ;;\n"
                   "*'link set dev '*) f=\"$N/$4.link\"; jq -c --arg a \"$last\" '.[0].ifalias = $a' \"$f\" >\"$f.n\" && mv \"$f.n\" \"$f\" ;;\n"
                   "*'route get '*) printf '[{\"dev\":\"%s\"}]' \"$(cat $N/default 2>/dev/null)\" ;;\n"
                   "*) exit 1 ;; esac\n");
        stub("systemctl", "S=" + state + " R=" + root + "\n"
                          "echo \"systemctl $*\" >>\"$S/log\"\n"
                          "case \"$*\" in\n"
                          "'show -p ActiveState'*) cat \"$S/active\" 2>/dev/null || echo inactive ;;\n"
                          "'show -p RestrictNetworkInterfaces'*) cat \"$S/loaded\" ;;\n"
                          "stop*) echo inactive >\"$S/active\" ;;\n"
                          "restart*) echo active >\"$S/active\" ;;\n"
                          "'is-active --quiet echo-torrent-watch.service') test ! -e \"$S/nowatch\" ;;\n"
                          "'show -p InvocationID'*) cat \"$S/invocation\" 2>/dev/null || echo 0123456789abcdef0123456789abcdef\n"
                          "  [ ! -e \"$S/newer\" ] || mv \"$S/newer\" \"$S/invocation\" ;;\n"
                          "'show -p ControlGroup'*) echo /system.slice/echo-torrent-engine@u.service ;;\n"
                          "daemon-reload) { echo echo-none-never-exists; sed -n 's/^RestrictNetworkInterfaces=//p' "
                          "$R/etc/systemd/system/*.d/50-tunnel.conf; } | tr '\\n' ' ' >\"$S/loaded\" ;;\n"
                          "esac\n");
        stub("nft", "S=" + state + "\n"
                    "case \"$*\" in\n"
                    "monitor) echo $$ >\"$S/mon.nft\"; exec sleep 60 ;;\n"
                    "'-f -') cat >\"$S/table\"; echo \"nft load $(grep -c 'oif != ' \"$S/table\")\" >>\"$S/log\" ;;\n"
                    // As nft writes it: an index that has an interface by its name.
                    "'-s -n list table'*) test -s \"$S/table\" || exit 1; text=$(cat \"$S/table\")\n"
                    "  for f in " + net + "/*.link; do [ -e \"$f\" ] || continue\n"
                    "    n=$(jq -r '.[0].ifname' \"$f\"); i=$(jq -r '.[0].ifindex' \"$f\")\n"
                    "    text=$(printf '%s\\n' \"$text\" | sed \"s/oif != $i /oif != \\\"$n\\\" /g\"); done\n"
                    "  printf '%s\\n' \"$text\" ;;\n"
                    "'delete table'*) : >\"$S/table\" ;;\n"
                    "esac\n");
        stub("nmcli", "case \"$*\" in *'device status'*|*'DEVICE,STATE,CON-UUID'*) cat " + net + "/nm 2>/dev/null ;; esac\nexit 0\n");
        stub("resolvectl", "echo 'Link 5: 10.64.0.1 192.168.1.1'\n");
        // As wg answers: only about its own kind of interface.
        stub("wg", "N=" + net + "\n"
                   "grep -q wireguard \"$N/$2.link\" 2>/dev/null || { echo 'Unable to access interface' >&2; exit 1; }\n"
                   "case \"$3\" in fwmark) cat \"$N/$2.mark\" 2>/dev/null || echo off ;;\n"
                   "public-key) cat \"$N/$2.key\" 2>/dev/null || echo AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA= ;;\n"
                   "listen-port) cat \"$N/$2.port\" 2>/dev/null || echo 41000 ;;\n"
                   "endpoints) cat \"$N/$2.peer\" 2>/dev/null || printf 'k\\t198.51.100.1:51820\\n' ;; esac\n");
        // Where a path is: what a test put in "place", else one disk for all.
        stub("findmnt", "S=" + state + "\n"
                        "case \"$*\" in\n"
                        "*--poll*) echo $$ >\"$S/mon.findmnt\"; exec sleep 60 ;;\n"
                        "esac\n"
                        "cat \"$S/place\" 2>/dev/null || echo '{\"filesystems\":[{\"target\":\"/\",\"source\":\"/dev/sda2\","
                        "\"fstype\":\"ext4\",\"uuid\":\"1111\",\"fsroot\":\"/\",\"maj:min\":\"8:2\"}]}'\n");
        // The kernel's OpenVPN module, as the helper's netlink question has it.
        stub("python3", "cat >/dev/null; cat " + net + "/peers 2>/dev/null\n");
        stub("ss", "case \"$1\" in -H) cat " + net + "/udp 2>/dev/null ;; esac\n");
        for (const char *name : {"setpriv", "flock"})
            stub(name, "exit 0\n");
        tunnel("wg0", 7);
        routeVia("wg0");
    }

    void stub(const QString &name, const QString &body) {
        put(dir.filePath("bin/" + name), ("#!/bin/sh\n" + body).toUtf8(), true);
    }

    // An interface as `ip -j -d` shows it.
    void tunnel(const QString &name, int index, const QString &kind = "wireguard", const QString &v4 = "10.5.0.2",
                bool up = true, const QString &extra = {}, const QString &tunType = "tun") {
        QJsonObject info{{"info_kind", kind}};
        if (kind == "tun")
            info.insert("info_data", QJsonObject{{"type", tunType}});
        QJsonObject link{{"ifindex", index}, {"ifname", name},
                         {"flags", up ? QJsonArray{"UP", "LOWER_UP"} : QJsonArray{}}};
        if (!kind.isEmpty())
            link.insert("linkinfo", info);
        if (!extra.isEmpty())
            link.insert("master", extra);
        put(net + "/" + name + ".link", QJsonDocument(QJsonArray{link}).toJson(QJsonDocument::Compact));
        QJsonArray addresses;
        if (!v4.isEmpty())
            addresses << QJsonObject{{"family", "inet"}, {"scope", "global"}, {"local", v4}};
        put(net + "/" + name + ".addr",
            QJsonDocument(QJsonArray{QJsonObject{{"addr_info", addresses}}}).toJson(QJsonDocument::Compact));
    }
    void gone(const QString &name) {
        QFile::remove(net + "/" + name + ".link");
        QFile::remove(net + "/" + name + ".addr");
    }
    void routeVia(const QString &name) { put(net + "/default", name.toUtf8()); }
    void engine(bool active) { put(state + "/active", active ? "active\n" : "inactive\n"); }
    bool engineActive() const { return get(state + "/active").trimmed() == "active"; }

    struct Ran {
        int code;
        QString error;
    };
    Ran run(const QStringList &arguments, const QString &caller = QString::number(::getuid()),
            const QString &script = {}) {
        QProcess process;
        QProcessEnvironment environment;
        environment.insert("PATH", dir.filePath("bin") + ":/usr/bin:/bin");
        environment.insert("ECHO_LOCK_ROOT", root);
        if (!caller.isEmpty())
            environment.insert("PKEXEC_UID", caller);
        process.setProcessEnvironment(environment);
        process.start("bash", QStringList{"-p", script.isEmpty() ? helper : script} + arguments);
        if (!process.waitForFinished(20000))
            return {-1, "timed out"};
        return {process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1,
                QString::fromUtf8(process.readAllStandardError())};
    }
    Ran setup() {
        return run({"setup", "--interface=wg0", "--downloads=" + home + "/Downloads", "--films=" + home + "/Films"});
    }
    // As systemd runs them, without PKEXEC_UID.
    Ran internal(const QStringList &arguments) { return run(arguments, {}); }

    QString dropin() const { return root + "/etc/systemd/system/echo-torrent-engine@u.service.d/50-tunnel.conf"; }
    QString assigned() const {
        for (const QByteArray &line : get(dropin()).split('\n'))
            if (line.startsWith("RestrictNetworkInterfaces="))
                return QString::fromUtf8(line.mid(26));
        return {};
    }
    QJsonObject record() const {
        return QJsonDocument::fromJson(get(root + "/run/echo-torrent/u/tunnel.json")).object();
    }
    QByteArray table() const { return get(state + "/table"); }

    // Everything root would own, and what it holds.
    QMap<QString, QByteArray> tree() const {
        QMap<QString, QByteArray> found;
        QDirIterator it(root, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (!path.endsWith("/.lock"))
                found.insert(path.mid(root.size()), get(path));
        }
        return found;
    }
    // No drop-in may ever leave the unit's list to be emptied or widened.
    void wellFormed() const {
        QVERIFY(!get(dropin()).contains("RestrictNetworkInterfaces=\n"));
        QVERIFY(!get(dropin()).contains("~"));
        QVERIFY(get(dropin()).isEmpty() || !assigned().isEmpty());
    }
};

} // namespace

class LockTests : public QObject {
    Q_OBJECT

private slots:
    void setupWritesEverything() {
        Machine m;
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(m.assigned(), QString("wg0"));
        QVERIFY(get(m.dropin()).contains("IPAddressDeny=10.5.0.2/32"));
        m.wellFormed();
        QCOMPARE(m.record().value("ifindex").toInt(), 7);
        QCOMPARE(m.record().value("state").toString(), QString("locked"));
        const QString units = m.root + "/etc/systemd/system/echo-torrent-engine@u.service.d/";
        const QByteArray folders = get(units + "10-folders.conf");
        QVERIFY(folders.contains("BindPaths=\"-" + (m.home + "/Downloads").toUtf8() + "\""));
        QVERIFY(folders.contains("BindPaths=\"-" + (m.home + "/Films").toUtf8() + "\""));
        // Never the home folder itself.
        QVERIFY(!folders.contains("\"" + m.home.toUtf8() + "\""));
        // The resolvers of the tunnel, but none that is on your own networks.
        QCOMPARE(lines(get(m.root + "/etc/echo-torrent/u/resolv.conf"), "nameserver"),
                 QByteArrayList{"nameserver 10.64.0.1"});
        QVERIFY(get(m.root + "/etc/polkit-1/rules.d/49-echo-torrent.rules").contains("subject.user"));
        QVERIFY(get(m.state + "/log").contains("systemctl enable --now echo-torrent-watch.service"));
        // Stopped before anything was reloaded.
        const QByteArray log = get(m.state + "/log");
        QVERIFY(log.indexOf("stop echo-torrent-engine@u") < log.indexOf("daemon-reload"));
    }

    void refusesAndWritesNothing_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<QString>("broken");
        const QString ok = "--interface=wg0", down = "--downloads=%H/Downloads";
        const auto row = [&](const char *name, const QStringList &arguments, const QString &broken = {}) {
            QTest::newRow(name) << QStringList({"setup"}) + arguments << broken;
        };
        for (const char *bad : {"", ".", "..", "-x", "a b", "a;id", "$(id)", "a/b", "../etc", "abcdefghijklmnop",
                                "wg0\nRestrictNetworkInterfaces=", "echo-none-never-exists", "wg*"})
            row(qPrintable("name " + QString(bad)), {"--interface=" + QString(bad), down});
        row("unknown argument", {ok, down, "--user=other"});
        row("twice", {ok, ok, down});
        row("no downloads", {ok});
        for (const char *bad : {"", "Downloads", "%H", "%H/", "%H/../someone/Downloads", "%H/./Downloads", "%H/.config",
                                "%H/Downloads/.hidden", "/", "/etc", "/usr/share", "/tmp", "/mnt", "/mnt/x",
                                "/home", "/var/lib", "%H/Missing", "%H/Down%loads", "%H/a:b", "%H/a\"b",
                                "%H/a\nBindPaths=/", "%H/a$HOME", "%H/*", "%H/a|b", "%H/a]b", "%H/a[b"})
            row(qPrintable("downloads " + QString(bad)), {ok, "--downloads=" + QString(bad)});
        row("downloads through a link", {ok, "--downloads=%H/link"});
        row("downloads in a folder all may change", {ok, "--downloads=%H/open/inside"});
        row("films elsewhere", {ok, down, "--films=/etc"});
        row("not there", {"--interface=wg9", down});
        row("card", {ok, down}, "card");
        row("dummy", {ok, down}, "dummy");
        row("bridge", {ok, down}, "bridge");
        row("tap", {ok, down}, "tap");
        row("enslaved", {ok, down}, "enslaved");
        row("down", {ok, down}, "down");
        row("no address", {ok, down}, "no address");
        row("meshnet or split: not the way out", {ok, down}, "unrouted");
    }
    void refusesAndWritesNothing() {
        QFETCH(QStringList, arguments);
        QFETCH(QString, broken);
        Machine m;
        QVERIFY(QFile::link("/etc", m.home + "/link"));
        QVERIFY(QDir(m.home).mkpath("open/inside"));
        QVERIFY(QFile::setPermissions(m.home + "/open", QFile::Permissions(0x7777)));
        if (broken == "card")
            m.tunnel("wg0", 7, "");
        else if (broken == "dummy" || broken == "bridge")
            m.tunnel("wg0", 7, broken);
        else if (broken == "tap")
            m.tunnel("wg0", 7, "tun", "10.5.0.2", true, {}, "tap");
        else if (broken == "enslaved")
            m.tunnel("wg0", 7, "wireguard", "10.5.0.2", true, "br0");
        else if (broken == "down")
            m.tunnel("wg0", 7, "wireguard", "10.5.0.2", false);
        else if (broken == "no address")
            m.tunnel("wg0", 7, "wireguard", "");
        else if (broken == "unrouted")
            m.routeVia("eth0");
        for (QString &argument : arguments)
            argument.replace("%H", m.home);
        const auto ran = m.run(arguments);
        QVERIFY2(ran.code != 0, qPrintable(arguments.join(' ')));
        QCOMPARE(m.tree(), (QMap<QString, QByteArray>{{"/proc/self/cgroup", get(m.root + "/proc/self/cgroup")}}));
        QVERIFY(!get(m.state + "/log").contains("enable"));
    }

    void theAskerIsNeverAnArgument() {
        Machine m;
        const QStringList setup{"setup", "--interface=wg0", "--downloads=" + m.home + "/Downloads"};
        QVERIFY(m.run(setup, {}).code != 0);
        QVERIFY(m.run(setup, "0").code != 0);
        QVERIFY(m.run(setup, "u").code != 0);
        QVERIFY(m.tree().size() == 1);
        QCOMPARE(m.setup().code, 0);
        // What only systemd may run isn't run for someone asking through pkexec.
        for (const QStringList &internal : {QStringList{"use", "u:0123456789abcdef"}, QStringList{"verify", "u"},
                                            QStringList{"drop"}, QStringList{"watch"}, QStringList{"reconcile", "u"}})
            QVERIFY2(m.run(internal).code != 0, qPrintable(internal.join(' ')));
    }

    void switchingOnlyBetweenApproved() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        const auto approvals = [&m] {
            return QJsonDocument::fromJson(get(m.root + "/etc/echo-torrent/u/vpn.json")).object();
        };
        const QString first = approvals().value("chosen").toString();
        m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
        m.routeVia("nordtun");
        const auto approved = m.run({"approve", "--interface=nordtun"});
        QVERIFY2(approved.code == 0, qPrintable(approved.error));
        QCOMPARE(m.assigned(), QString("nordtun"));
        QCOMPARE(m.record().value("ifindex").toInt(), 9);
        for (const char *bad : {"u:0123456789abcdef", "u:", "u:x;id", "nobody:0123456789abcdef"})
            QVERIFY(m.internal({"use", bad}).code != 0);
        QCOMPARE(m.assigned(), QString("nordtun"));
        m.engine(true);
        QCOMPARE(m.internal({"use", "u:" + first}).code, 0);
        QCOMPARE(m.assigned(), QString("wg0"));
        QVERIFY(m.engineActive()); // was running, runs again
        m.wellFormed();
    }

    void verifyPinsTheTableToTheTunnel() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QVERIFY(m.table().contains("oif != 7 drop"));
        // Marked or not, every packet of the engine's meets the index rule.
        QVERIFY(!m.table().contains("meta mark"));
        // Judged twice: by cgroup as sent, by the tag as it leaves.
        QVERIFY(m.table().contains("priority 300;"));
        QVERIFY(m.table().contains("priority -310;"));
        QCOMPARE(m.table().count("oif != 7 drop"), 2);
        // What carries the tunnel's address and belongs to no program goes
        // nowhere else; a program's own is left alone.
        QVERIFY(m.table().contains("ip saddr 10.5.0.2 oif != 7 oifname != \"lo\" meta skuid 0-4294967294 accept"));
        QVERIFY(m.table().contains("ip saddr 10.5.0.2 oif != 7 oifname != \"lo\" drop"));
        // WireGuard's own encrypted packets, by the port its socket holds.
        // Only the whole flow: server, its port, and the socket's own port.
        QVERIFY(m.table().contains("ip saddr != 10.5.0.2 ip daddr 198.51.100.1 udp dport 51820 udp sport 41000 accept"));
        // No watcher, no engine.
        put(m.state + "/nowatch", "");
        QVERIFY(m.internal({"verify", "u"}).code != 0);
        QVERIFY(QFile::remove(m.state + "/nowatch"));

        m.gone("wg0");
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QVERIFY(!m.table().contains("oif !="));
        QVERIFY(!m.table().contains("accept\n  }")); // nothing of the engine's leaves

        // The unit names another interface, or none: no engine.
        m.tunnel("wg0", 7);
        for (const char *loaded : {"", "eth0", "echo-none-never-exists eth0", "wg0"}) {
            put(m.state + "/loaded", loaded);
            QVERIFY2(m.internal({"verify", "u"}).code != 0, loaded);
        }
        // Something else holds the name while the unit still lets it through.
        put(m.state + "/loaded", QByteArray(kNever) + " wg0");
        m.tunnel("wg0", 8, "dummy");
        QVERIFY(m.internal({"verify", "u"}).code != 0);
    }

    // What is recorded for a folder is its place in its file system, and confine
    // refuses any other from inside the engine's view.
    void aSwappedFolderIsNotHeld() {
        Machine m;
        const auto disk = [&m](const QByteArray &uuid, const QByteArray &dev) {
            put(m.state + "/place", "{\"filesystems\":[{\"target\":\"/\",\"source\":\"/dev/sdb1\",\"fstype\":\"ext4\","
                                    "\"uuid\":\"" + uuid + "\",\"fsroot\":\"/@\",\"maj:min\":\"" + dev + "\"}]}");
        };
        disk("aaaa", "8:17");
        QCOMPARE(m.setup().code, 0);
        const QByteArray downloads = (m.home + "/Downloads").toUtf8();
        m.engine(true);
        // Plugged in again under another device number: the same folder.
        disk("aaaa", "8:33");
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        const QByteArray json = get(m.root + "/run/echo-torrent/u/held.json");
        const QByteArray place = "/@" + downloads;
        const auto view = [&](const QByteArray &dev, const QByteArray &from) {
            return "40 22 " + dev + ' ' + from + ' ' + downloads + " rw - ext4 /dev/sdc1 rw\n";
        };
        QVERIFY(foldersHeld(json, view("8:33", place)));
        QVERIFY(foldersHeld(json, "22 1 8:2 / / rw - ext4 x rw\n")); // nothing bound there
        QVERIFY(!foldersHeld(json, view("8:49", place)));           // another device
        QVERIFY(!foldersHeld(json, view("8:33", "/@/home/.ssh")));
        QVERIFY(!foldersHeld(json, view("8:33", place) + view("8:33", "/etc"))); // the one on top
        QVERIFY(!foldersHeld("{}", view("8:33", place)));
        QVERIFY(!foldersHeld(json, {}));
        // Another drive under the same path is not the approved one.
        disk("bbbb", "8:33");
        const auto ran = m.internal({"verify", "u"});
        QVERIFY(ran.code != 0);
        QVERIFY2(ran.error.contains("drive"), qPrintable(ran.error));
        QVERIFY(m.record().value("reason").toString().contains("drive"));
        // One that was away may not turn up unchecked between check and start.
        disk("aaaa", "8:17");
        QVERIFY(QDir(m.home).rmdir("Films"));
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QVERIFY(!foldersHeld(get(m.root + "/run/echo-torrent/u/held.json"),
                             "40 22 8:17 /x " + (m.home + "/Films").toUtf8() + " rw - ext4 x rw\n"));
    }

    // Something else under the name, or the tunnel made anew under the same
    // number: everything is dropped before the engine is told to stop, so its
    // last words to trackers can't leave through what wasn't checked.
    void shutBeforeStopped_data() {
        QTest::addColumn<bool>("sameNumber");
        QTest::newRow("impostor") << false;
        QTest::newRow("made anew") << true;
    }
    void shutBeforeStopped() {
        QFETCH(bool, sameNumber);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        put(m.state + "/log", "");
        if (sameNumber) {
            m.tunnel("wg0", 7); // as new: no alias
        } else {
            m.tunnel("wg0", 7);
            put(m.net + "/wg0.key", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC=\n");
        }
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        const QByteArray log = get(m.state + "/log");
        const int shut = log.indexOf("nft load 0"), stop = log.indexOf("stop echo-torrent-engine");
        QVERIFY2(shut >= 0 && stop > shut, log.constData());
    }

    // Damaged, empty and half-written state never opens anything, and there is
    // always a way on.
    void damagedStateHasAWayForward_data() {
        QTest::addColumn<QString>("file");
        QTest::addColumn<QByteArray>("content");
        for (const char *file : {"etc/echo-torrent/u/vpn.json", "etc/echo-torrent/u/folders.json", "run/echo-torrent/u/tunnel.json"}) {
            QTest::addRow("%s empty", file) << QString(file) << QByteArray();
            QTest::addRow("%s half", file) << QString(file) << QByteArray("{\"schema\":1,\"appr");
            QTest::addRow("%s other", file) << QString(file) << QByteArray("[1]\n");
        }
    }
    void damagedStateHasAWayForward() {
        QFETCH(QString, file);
        QFETCH(QByteArray, content);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        put(m.root + "/" + file, content);
        m.engine(true);
        const auto checked = m.internal({"verify", "u"});
        if (file.endsWith("tunnel.json")) {
            QCOMPARE(checked.code, 0); // written again
        } else {
            QVERIFY(checked.code != 0);
        }
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        m.wellFormed();
        // With the password: approve the VPN, or choose the folders again.
        if (file.endsWith("vpn.json")) {
            QVERIFY(!m.engineActive());
            const auto again = m.setup();
            QVERIFY2(again.code == 0, qPrintable(again.error));
        } else if (file.endsWith("folders.json")) {
            const auto again = m.run({"folders", "--downloads=" + m.home + "/Downloads"});
            QVERIFY2(again.code == 0, qPrintable(again.error));
        }
        m.engine(true);
        const auto after = m.internal({"verify", "u"});
        QVERIFY2(after.code == 0, qPrintable(after.error));
    }

    // The engine runs only on a check made for its own start and cgroup.
    void aCheckForAnotherStartDoesNotCount() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        const QByteArray first = "0123456789abcdef0123456789abcdef", second(32, 'f');
        const auto confirm = [&m](const QByteArray &invocation) {
            QProcess process;
            QProcessEnvironment environment;
            environment.insert("PATH", m.dir.filePath("bin") + ":/usr/bin:/bin");
            environment.insert("ECHO_LOCK_ROOT", m.root);
            environment.insert("INVOCATION_ID", invocation);
            process.setProcessEnvironment(environment);
            process.start("bash", {"-p", m.helper, "confirm", "u"});
            process.waitForFinished(20000);
            return process.exitCode();
        };
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QCOMPARE(confirm(first), 0);
        QVERIFY(confirm(second) != 0);
        QVERIFY(confirm({}) != 0);
        // A table that doesn't name this cgroup is another start's.
        const QByteArray table = m.table();
        put(m.state + "/table", QByteArray(table).replace("echo-torrent-engine@u.service", "77"));
        QVERIFY(confirm(first) != 0);
        put(m.state + "/table", table);
        // A newer start while the check ran: nothing is recorded for either.
        put(m.state + "/newer", second);
        QVERIFY(m.internal({"verify", "u"}).code != 0);
        QVERIFY(confirm(second) != 0);
        put(m.state + "/invocation", "");
        QVERIFY(m.internal({"verify", "u"}).code != 0);
    }

    // A monitor that ends, any of them, is noticed and all are started again.
    void aDeadMonitorIsStartedAgain_data() {
        QTest::addColumn<QString>("which");
        for (const char *which : {"ip", "nft", "findmnt"})
            QTest::newRow(which) << QString(which);
    }
    void aDeadMonitorIsStartedAgain() {
        QFETCH(QString, which);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        QProcess watcher;
        QProcessEnvironment environment;
        environment.insert("PATH", m.dir.filePath("bin") + ":/usr/bin:/bin");
        environment.insert("ECHO_LOCK_ROOT", m.root);
        watcher.setProcessEnvironment(environment);
        watcher.start("bash", {"-p", m.helper, "watch"});
        const QString pidFile = m.state + "/mon." + which;
        const auto pid = [&pidFile] { return get(pidFile).trimmed().toInt(); };
        QTRY_VERIFY_WITH_TIMEOUT(pid() > 0, 10000);
        const int first = pid();
        QTest::qWait(300);
        QCOMPARE(::kill(first, SIGKILL), 0);
        QTRY_VERIFY_WITH_TIMEOUT(pid() > 0 && pid() != first, 10000);
        QCOMPARE(watcher.state(), QProcess::Running);
        watcher.kill();
        watcher.waitForFinished();
        QVERIFY(watcher.readAllStandardError().contains("a monitor ended"));
        for (const char *name : {"ip", "nft", "findmnt"}) {
            const int left = get(m.state + "/mon." + name).trimmed().toInt();
            if (left > 0)
                ::kill(left, SIGKILL);
        }
    }

    // Echo's own folders and files are the user's to swap too.
    void ownFoldersThatAreLinksAreRefused_data() {
        QTest::addColumn<QString>("path");
        for (const char *path : {"engine", "staging", "echo-torrent.json", "prepare.json"})
            QTest::newRow(path) << QString(path);
    }
    void ownFoldersThatAreLinksAreRefused() {
        QFETCH(QString, path);
        Machine m;
        QVERIFY(QDir(m.home).mkpath(".config/echo-torrent"));
        QVERIFY(QFile::link("/etc", m.home + "/.config/echo-torrent/" + path));
        QVERIFY(m.setup().code != 0);
        QCOMPARE(m.tree().size(), 1);
    }

    // Off and on again, many ways: the engine stays up and shut in, and is not
    // taken for a changed table just because nft now writes a number.
    void offAndOnKeepsTheEngine_data() {
        QTest::addColumn<QString>("way");
        for (const char *way : {"gone", "down", "no address", "not the way out"})
            QTest::newRow(way) << QString(way);
    }
    void offAndOnKeepsTheEngine() {
        QFETCH(QString, way);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY2(!get(m.state + "/log").contains("stop echo-torrent-engine"), "a settled tunnel");
        if (way == "gone")
            m.gone("wg0");
        else if (way == "down")
            m.tunnel("wg0", 7, "wireguard", "10.5.0.2", false);
        else if (way == "no address")
            m.tunnel("wg0", 7, "wireguard", "");
        else
            m.routeVia("eth0"); // an exit node off, a client left with its mesh
        for (int round = 0; round < 3; ++round) {
            QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
            QVERIFY(m.engineActive());
            QVERIFY2(!get(m.state + "/log").contains("stop echo-torrent-engine"), qPrintable(way));
            QVERIFY(!m.table().contains("oif !="));
            QCOMPARE(m.record().value("ifindex").toInt(), 0);
        }
        m.tunnel("wg0", 7);
        m.routeVia("wg0");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(get(m.state + "/log").contains("restart echo-torrent-engine"));
        QCOMPARE(m.record().value("ifindex").toInt(), 7);
    }

    // A provider's name proves nothing: a profile a user made under it, while the
    // provider's daemon runs, has another key and is refused.
    void aProfileUnderAProvidersNameIsRefused_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"nordlynx", "wgpia0", "wg0-mullvad"})
            QTest::newRow(name) << QString(name);
    }
    void aProfileUnderAProvidersNameIsRefused() {
        QFETCH(QString, name);
        Machine m;
        m.tunnel(name, 8, "wireguard", "10.5.0.2");
        m.routeVia(name);
        QCOMPARE(m.run({"setup", "--interface=" + name, "--downloads=" + m.home + "/Downloads"}).code, 0);
        m.tunnel(name, 9, "wireguard", "10.5.0.2");
        put(m.net + "/" + name + ".key", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC=\n");
        put(m.net + "/nm", (name + ":connected:11111111-2222-3333-4444-555555555555\n").toUtf8());
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code != 0, true);
        QVERIFY(!m.table().contains("oif != 9"));
        QVERIFY(!m.table().contains("accept\n    meta priority"));
    }

    // Nothing that can't be told counts as the approved VPN.
    void identityFailsClosed_data() {
        QTest::addColumn<QString>("broken");
        for (const char *broken : {"wg fails", "wg says nothing", "wg says nonsense", "wg missing"})
            QTest::newRow(broken) << QString(broken);
    }
    void identityFailsClosed() {
        QFETCH(QString, broken);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.stub("wg", broken == "wg fails"            ? "exit 1\n"
                     : broken == "wg says nothing"  ? "exit 0\n"
                     : broken == "wg says nonsense" ? "echo '(none)'\n"
                                                    : "exit 127\n");
        QVERIFY(m.run({"approve", "--interface=wg0"}).code != 0);
        QVERIFY(m.internal({"verify", "u"}).code != 0); // the unit still names it
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString(kNever));
        QVERIFY(!m.engineActive());
        Machine fresh;
        fresh.stub("wg", "exit 1\n");
        QVERIFY(fresh.setup().code != 0);
        QCOMPARE(fresh.tree().size(), 1);
    }

    void aBrokenApprovalStopsTheEngine_data() {
        QTest::addColumn<QString>("identity");
        for (const char *identity : {"", "key:", "key:short", "nm:", "nm:--", "unchecked", "missing"})
            QTest::newRow(identity) << QString(identity);
    }
    void aBrokenApprovalStopsTheEngine() {
        QFETCH(QString, identity);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        const QString path = m.root + "/etc/echo-torrent/u/vpn.json";
        QJsonObject approvals = QJsonDocument::fromJson(get(path)).object();
        QJsonObject one = approvals.value("approved").toArray().first().toObject();
        QVERIFY(one.value("identity").toString().startsWith("key:"));
        if (identity == "missing")
            one.remove("identity");
        else
            one.insert("identity", identity); // "unchecked": not for WireGuard
        approvals.insert("approved", QJsonArray{one});
        put(path, QJsonDocument(approvals).toJson());
        m.engine(true);
        QVERIFY(m.internal({"verify", "u"}).code != 0);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(!m.engineActive());
    }

    // NetworkManager failing is not NetworkManager having made nothing.
    void networkManagerFailingIsNoIdentity() {
        Machine m;
        m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
        m.routeVia("nordtun");
        m.stub("nmcli", "exit 1\n");
        QVERIFY(m.run({"setup", "--interface=nordtun", "--downloads=" + m.home + "/Downloads"}).code != 0);
        QCOMPARE(m.tree().size(), 1);
        m.stub("nmcli", "exit 8\n"); // not running
        QCOMPARE(m.run({"setup", "--interface=nordtun", "--downloads=" + m.home + "/Downloads"}).code, 0);
        m.engine(true);
        m.stub("nmcli", "exit 1\n");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString(kNever));
    }

    // With nft failing and nothing saved, "the same as before" is not nothing.
    void anUnreadableTableStopsTheEngine() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QVERIFY(QFile::remove(m.root + "/run/echo-torrent/u/table"));
        m.stub("nft", "exit 1\n");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(get(m.state + "/log").contains("stop echo"));
    }

    // Never wider than the engine's own group.
    void dropNeedsTheEnginesGroup() {
        Machine m;
        m.stub("ss", "echo \"$*\" >>" + m.state + "/ss\n");
        for (const char *cgroup : {"", "0::/\n", "0::/system.slice\n", "1:name=x:/y\n"}) {
            put(m.root + "/proc/self/cgroup", cgroup);
            QVERIFY2(m.internal({"drop"}).code != 0, cgroup);
        }
        QVERIFY(get(m.state + "/ss").isEmpty());
    }

    // OpenVPN beside an installed wireguard-tools, which knows nothing of it.
    void anOpenVpnTunnelNeedsNothingOfWireGuard() {
        Machine m;
        m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
        m.routeVia("nordtun");
        put(m.net + "/peers", "ip saddr 192.168.50.2 ip daddr 198.51.100.1 udp dport 1194 udp sport 58326\n");
        const auto ran = m.run({"setup", "--interface=nordtun", "--downloads=" + m.home + "/Downloads"});
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        const auto verified = m.internal({"verify", "u"});
        QVERIFY2(verified.code == 0, qPrintable(verified.error));
        QVERIFY2(m.table().contains("ip saddr 192.168.50.2 ip daddr 198.51.100.1 udp dport 1194 udp sport 58326 accept"),
                 m.table().constData());
        // No profile made it, so there is no identity: said, never left empty.
        QCOMPARE(m.record().value("identity").toString(), QString("unchecked"));
        QVERIFY(ran.error.contains("no identity Echo can check"));
        // The server moved: the engine stops and is checked anew.
        m.engine(true);
        put(m.net + "/peers", "ip daddr 198.51.100.2 udp dport 1194 udp sport 58326\n");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"follow", "u"}).code, 0);
        QVERIFY(m.table().contains("ip daddr 198.51.100.2 udp dport 1194 udp sport 58326 accept"));
        QVERIFY(!get(m.state + "/log").contains("stop echo"));
        // Another interface under the same number is not the one stamped: a
        // whole new start and its checks, though nothing else differs.
        m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"follow", "u"}).code, 0);
        QVERIFY(get(m.state + "/log").contains("restart echo"));
        // A NetworkManager profile of the user's under an approved client's
        // name is not that client.
        m.engine(true);
        put(m.net + "/nm", "nordtun:connected:11111111-2222-3333-4444-555555555555\n");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString(kNever));
        QVERIFY(!m.engineActive());
        put(m.net + "/nm", "nordtun:connected (externally):11111111-2222-3333-4444-555555555555\n");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString("nordtun"));
    }

    void theWatcherFollowsAndRefuses() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY2(!get(m.state + "/log").contains("stop"), "nothing changed, nothing to do");

        // Made anew, with a new index.
        m.tunnel("wg0", 12);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.record().value("ifindex").toInt(), 12);
        QVERIFY(get(m.state + "/log").contains("restart echo-torrent-engine@u"));

        // It goes: the engine stays, with everything of its dropped, and is
        // checked anew when the tunnel is back.
        m.gone("wg0");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(m.engineActive());
        QVERIFY(!get(m.state + "/log").contains("stop echo-torrent-engine"));
        QVERIFY(!m.table().contains("oif !="));
        QVERIFY(!m.table().contains("accept\n    meta priority"));
        QCOMPARE(m.record().value("ifindex").toInt(), 0);
        QCOMPARE(m.assigned(), QString("wg0"));
        m.tunnel("wg0", 13);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(m.engineActive());
        QCOMPARE(m.record().value("ifindex").toInt(), 13);

        // Something else takes the name: shut in, on the name nothing can have.
        m.tunnel("wg0", 14, "dummy", "10.66.0.2");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString(kNever));
        QCOMPARE(m.record().value("state").toString(), QString("failed"));
        QCOMPARE(m.record().value("ifindex").toInt(), 0);
        QVERIFY(m.record().value("reason").toString().contains("press Apply"));
        m.wellFormed();

        // The approved one back; a roaming peer is noticed too.
        m.tunnel("wg0", 15);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.net + "/wg0.peer", "k\t198.51.100.9:443\n");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"follow", "u"}).code, 0);
        QVERIFY(m.table().contains("ip daddr 198.51.100.9 udp dport 443 udp sport 41000 accept"));
        QVERIFY(!m.table().contains("198.51.100.1 "));
        QVERIFY(m.table().contains("oif != 15 drop"));
        QVERIFY(!get(m.state + "/log").contains("stop echo")); // no stall, no gap
        QVERIFY(QFile::remove(m.net + "/wg0.peer"));

        // Another WireGuard under the name, with another key: an impostor, also
        // after the table is gone.
        m.tunnel("wg0", 16);
        put(m.net + "/wg0.key", "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB=\n");
        put(m.state + "/table", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString(kNever));
        QVERIFY(!m.table().contains("oif != 16"));
        QVERIFY(m.internal({"verify", "u"}).code == 0);
        QVERIFY(!m.table().contains("oif != 16"));
        QVERIFY(QFile::remove(m.net + "/wg0.key"));
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.assigned(), QString("wg0"));
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.engine(true);

        // The table goes, or is added to, under a running engine: everything is
        // dropped, then the engine is stopped and started again.
        for (const QByteArray &changed : {QByteArray(), m.table() + "add rule inet x judge accept\n",
                                          m.table().replace("oif != 16", "oif != 1")}) {
            m.engine(true);
            QCOMPARE(m.internal({"verify", "u"}).code, 0);
            put(m.state + "/table", changed);
            put(m.state + "/log", "");
            QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
            const QByteArray log = get(m.state + "/log");
            QVERIFY(log.indexOf("stop echo") >= 0 && log.indexOf("restart echo") > log.indexOf("stop echo"));
            QVERIFY(!m.table().contains("oif !="));
        }

        // The tunnel's own packets leave by another port: loaded anew.
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.net + "/wg0.port", "42000\n");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QVERIFY(m.table().contains("udp sport 42000 accept"));
        QVERIFY(!get(m.state + "/log").contains("stop echo"));

        // The watcher's own end stops the engine (BindsTo=); its next start
        // brings back what ran, and nothing the user had stopped.
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        for (int crash = 0; crash < 3; ++crash) {
            m.engine(false);
            QCOMPARE(m.internal({"resume", "u"}).code, 0);
            QVERIFY(m.engineActive());
        }
        m.engine(false);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        QCOMPARE(m.internal({"resume", "u"}).code, 0);
        QVERIFY(!m.engineActive());
    }

    // Killed after every step of a change: whatever is left, the engine is not
    // running under a lock that lets anything else through, and its next start
    // is refused or agrees with the approval.
    void killedAtEveryStep_data() {
        QTest::addColumn<QString>("change");
        for (const char *change : {"setup", "approve", "use", "folders", "reconcile"})
            QTest::newRow(change) << QString(change);
    }
    void killedAtEveryStep() {
        QFETCH(QString, change);
        int step = 1;
        for (bool done = false; !done; ++step) {
            QVERIFY2(step < 60, "never finished");
            Machine m;
            QString first;
            if (change != "setup") {
                QCOMPARE(m.setup().code, 0);
                first = QJsonDocument::fromJson(get(m.root + "/etc/echo-torrent/u/vpn.json"))
                            .object().value("chosen").toString();
                m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
                m.routeVia("nordtun");
                if (change == "use") {
                    QCOMPARE(m.run({"approve", "--interface=nordtun"}).code, 0);
                }
                m.engine(true);
            }
            QByteArray script = get(m.helper);
            script.replace("\nstep() { :; }\n",
                           "\nsteps=0\nstep() { steps=$((steps + 1)); ((steps != " + QByteArray::number(step)
                               + ")) || kill -9 $$; }\n");
            const QString killer = m.dir.filePath("echo-lock");
            put(killer, script);
            Machine::Ran ran;
            if (change == "setup")
                ran = m.run({"setup", "--interface=wg0", "--downloads=" + m.home + "/Downloads"},
                            QString::number(::getuid()), killer);
            else if (change == "approve")
                ran = m.run({"approve", "--interface=nordtun"}, QString::number(::getuid()), killer);
            else if (change == "use")
                ran = m.run({"use", "u:" + first}, {}, killer);
            else if (change == "folders")
                ran = m.run({"folders", "--downloads=" + m.home + "/Films"}, QString::number(::getuid()), killer);
            else {
                m.tunnel("wg0", 20);
                m.routeVia("wg0");
                ran = m.run({"reconcile", "u"}, {}, killer);
            }
            done = ran.code == 0;

            m.wellFormed();
            const QString assigned = m.assigned();
            QVERIFY2(assigned.isEmpty() || assigned == "wg0" || assigned == "nordtun" || assigned == kNever,
                     qPrintable(assigned));
            // The next start, with systemd's configuration reloaded or not.
            const QJsonObject vpn = QJsonDocument::fromJson(get(m.root + "/etc/echo-torrent/u/vpn.json")).object();
            QString chosen;
            for (const QJsonValue &value : vpn.value("approved").toArray())
                if (value.toObject().value("id") == vpn.value("chosen"))
                    chosen = value.toObject().value("name").toString();
            put(m.state + "/table", "");
            if (m.internal({"verify", "u"}).code != 0)
                continue;
            // It started: every name the unit allows is the chosen VPN, and the
            // table is pinned to that one or drops everything.
            for (const QString &name : QString::fromUtf8(get(m.state + "/loaded")).split(' ', Qt::SkipEmptyParts))
                QVERIFY2(name == kNever || name == chosen, qPrintable(name));
            const int index = chosen == "nordtun" ? 9 : change == "reconcile" ? 20 : 7;
            QVERIFY2(m.table().contains(("oif != " + QByteArray::number(index) + " drop").constData())
                         || !m.table().contains("oif !="),
                     m.table().constData());
        }
        QVERIFY(step > 3);
    }

    void corruptVpnJsonFailsClosedAndWritesReason() {
        Machine m;
        QCOMPARE(m.run({"setup", "--interface=wg0", "--downloads=" + m.home + "/Downloads"}).code, 0);
        put(m.state + "/active", "active\n");
        put(m.root + "/etc/echo-torrent/u/vpn.json", "{corrupt");

        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        const QJsonObject rec = m.record();
        QCOMPARE(rec.value("state").toString(), QStringLiteral("failed"));
        QCOMPARE(rec.value("ifindex").toInt(), 0);
        QCOMPARE(rec.value("table").toBool(), false);
        QVERIFY(rec.value("reason").toString().contains(QStringLiteral("saved VPN lock file is damaged")));
        QCOMPARE(get(m.state + "/active").trimmed(), QByteArray("inactive"));
    }

    void watchUsesMonotonicClockAndParallelDispatch() {
        const QByteArray script = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-lock");
        QVERIFY(script.contains("\nmono_now() {"));
        QVERIFY(script.contains("</proc/uptime"));
        QVERIFY(!script.contains("$SECONDS"));
        QVERIFY(script.contains("pids=()"));
        QVERIFY(script.contains("wait \"$pid\""));
    }

    // The unit as shipped.
    void theUnitShutsEverythingWithoutADropIn() {
        const QString system = QString(ECHO_APP_SOURCE_DIR) + "/share/system/";
        const QByteArray unit = get(system + "echo-torrent-engine@.service");
        QCOMPARE(lines(unit, "RestrictNetworkInterfaces="),
                 QByteArrayList{"RestrictNetworkInterfaces=echo-none-never-exists"});
        QVERIFY(QByteArray(kNever).size() > 15);
        const int selfTest = unit.indexOf("ExecStartPre=/usr/bin/echo-torrent self-test");
        const int verify = unit.indexOf("ExecStartPre=+/usr/bin/systemctl restart echo-torrent-verify@%i.service");
        const int check = unit.indexOf("ExecStartPre=/usr/bin/echo-torrent engine-check");
        QVERIFY(selfTest > 0 && verify > selfTest && check > verify);
        QVERIFY(unit.contains("ExecStart=/usr/bin/echo-torrent confine "));
        QVERIFY(unit.contains("BindReadOnlyPaths=/run/echo-torrent/%i"));
        QVERIFY(unit.contains("\nBindsTo=echo-torrent-watch.service\n"));
        QVERIFY(unit.contains("\nSlice=system.slice\n"));
        QVERIFY(unit.contains("\nAfter=network-online.target "));
        QVERIFY(unit.contains("\nTimeoutStopSec=15\n"));
        QVERIFY(unit.contains(" 10.0.0.0/8 "));
        QVERIFY(unit.contains("\nExecStopPost=+/usr/lib/echo-torrent/echo-lock drop\n"));
        QVERIFY(get(system + "echo-torrent-watch.service").contains("\nStartLimitIntervalSec=0\n"));
        QVERIFY(unit.contains("::/0"));
        QVERIFY(get(system + "echo-torrent-verify@.service").contains("\nExecStart=/usr/lib/echo-torrent/echo-lock verify %i\n"));
        QVERIFY(get(system + "echotorrent.lock.policy").count("auth_admin<") == 3);
    }
};

QTEST_GUILESS_MAIN(LockTests)
#include "lock_tests.moc"
