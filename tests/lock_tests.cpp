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
             QString("echo \"$2\" >>'%4/getent'\n"
                     "[ \"$1\" = group ] && { echo \"u:x:%2:\"; exit; }\n"
                     "case \"$2\" in u|%1) echo 'u:x:%1:%2::%3:/bin/sh';; other|4242) echo 'other:x:4242:4242::/home/someone:/bin/sh';;\n"
                     "root|0) echo 'root:x:0:0::/root:/bin/sh';; *) exit 2;; esac\n")
                 .arg(::getuid()).arg(::getgid()).arg(home, state));
        stub("ip", "N=" + net + "\nfor a; do last=$a; done\n"
                   "case \"$*\" in\n"
                   // Several questions to one ip, as the watcher asks them.
                   "*' -batch '*) while read -r a b c d _; do case \"$a $b\" in\n"
                   "  'link show') cat \"$N/$d.link\" 2>/dev/null; echo ;;\n"
                   "  'addr show') cat \"$N/$d.addr\" 2>/dev/null; echo ;;\n"
                   "  'route get') echo \"$c dev $(cat $N/default 2>/dev/null)\" ;; esac; done ;;\n"
                   "*' monitor '*) echo $$ >\"" + state + "/mon.ip\"; exec tail -n0 -f \"" + state + "/events\" ;;\n"
                   "*'link show dev '*) cat \"$N/$last.link\" 2>/dev/null ;;\n"
                   "*'addr show dev '*) cat \"$N/$last.addr\" 2>/dev/null ;;\n"
                   "*'link set dev '*) f=\"$N/$4.link\"; jq -c --arg a \"$last\" '.[0].ifalias = $a' \"$f\" >\"$f.n\" && mv \"$f.n\" \"$f\" ;;\n"
                   "*'route get '*) printf '[{\"dev\":\"%s\"}]' \"$(cat $N/default 2>/dev/null)\" ;;\n"
                   "*) exit 1 ;; esac\n");
        stub("systemctl", "S=" + state + " R=" + root + "\n"
                          "echo \"systemctl $*\" >>\"$S/log\"\n"
                          "case \"$*\" in\n"
                          "'show -p ActiveState'*' echo-torrent-engine.service') cat \"$S/old\" 2>/dev/null || echo inactive ;;\n"
                          "'stop echo-torrent-engine.service') [ ! -e \"$S/old.stays\" ] || { cp \"$S/old.stays\" \"$S/old\"; exit 1; }\n"
                          "  echo inactive >\"$S/old\" ;;\n"
                          "'is-enabled --quiet echo-torrent-engine.service') "
                          "test -L \"$R/etc/systemd/system/multi-user.target.wants/echo-torrent-engine.service\" "
                          "&& test -e \"$R/etc/systemd/system/echo-torrent-engine.service\" ;;\n"
                          "'show -p ActiveState'*' echo-torrent-engine-lock.service') cat \"$S/oldlock\" 2>/dev/null || echo inactive ;;\n"
                          "'stop echo-torrent-engine-lock.service') [ -e \"$S/oldlock.stays\" ] && exit 1; echo inactive >\"$S/oldlock\" ;;\n"
                          "'enable --now'*) ls \"$R/etc/systemd/system/echo-torrent-engine.service\" \"$R/usr/lib/echo-torrent/engine-lock\" >\"$S/at.enable\" 2>/dev/null || true ;;\n"
                          "'show -p ActiveState'*@other.service) echo inactive ;;\n"
                          "'show -p ActiveState'*@u.service) while [ -e \"$S/hang\" ]; do\n"
                          "    ps -o pgid= -p $$ >\"$S/hung.group\"; echo $$ >\"$S/hung.pid\"; sleep 0.05; done\n"
                          "  cat \"$S/active\" 2>/dev/null || echo inactive ;;\n"
                          "'show -p ActiveState'*) cat \"$S/active\" 2>/dev/null || echo inactive ;;\n"
                          "'show -p RestrictNetworkInterfaces'*) cat \"$S/loaded\" ;;\n"
                          "stop*@other.service) ;;\n"
                          "stop*) [ ! -e \"$S/nostop\" ] || exit 1\n"
                          "  while [ -e \"$S/slow\" ]; do sleep 0.05; done; echo inactive >\"$S/active\" ;;\n"
                          "restart*) echo active >\"$S/active\" ;;\n"
                          "'is-active --quiet echo-torrent-watch.service') test ! -e \"$S/nowatch\" ;;\n"
                          "'show -p InvocationID'*) cat \"$S/invocation\" 2>/dev/null || echo 0123456789abcdef0123456789abcdef\n"
                          "  [ ! -e \"$S/newer\" ] || mv \"$S/newer\" \"$S/invocation\" ;;\n"
                          "'show -p ControlGroup'*) [ ! -e \"$S/nogroup\" ] || exit 1; echo /system.slice/echo-torrent-engine@u.service ;;\n"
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
                    "'list table inet echo_torrent') test -e \"$S/old.nft\" ;;\n"
                    "'delete table inet echo_torrent') rm \"$S/old.nft\"; echo 'nft delete old table' >>\"$S/log\" ;;\n"
                    "'delete table'*) : >\"$S/table\" ;;\n"
                    "esac\n");
        stub("nmcli", "case \"$*\" in *'device status'*|*'DEVICE,STATE,CON-UUID'*) cat " + net + "/nm 2>/dev/null ;; esac\nexit 0\n");
        stub("resolvectl", "echo 'Link 5: 10.64.0.1 192.168.1.1'\n");
        // As wg answers: only about its own kind of interface.
        stub("wg", "N=" + net + "\n"
                   "grep -q wireguard \"$N/$2.link\" 2>/dev/null || { echo 'Unable to access interface' >&2; exit 1; }\n"
                   "case \"$3\" in fwmark) cat \"$N/$2.mark\" 2>/dev/null || echo off ;;\n"
                   "public-key) cat \"$N/$2.key\" 2>/dev/null || echo AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA= ;;\n"
                   // All at once; the handshake time and counters always move.
                   "dump) printf '(hidden)\\t%s\\t%s\\t%s\\n' \"$(cat \"$N/$2.key\" 2>/dev/null || echo AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=)\" "
                   "\"$(cat \"$N/$2.port\" 2>/dev/null || echo 41000)\" \"$(cat \"$N/$2.mark\" 2>/dev/null || echo off)\"\n"
                   "  { cat \"$N/$2.peer\" 2>/dev/null || printf 'k\\t198.51.100.1:51820\\n'; } | while read -r k e; do\n"
                   "    printf '%s\\t(none)\\t%s\\t0.0.0.0/0\\t%s\\t1\\t1\\toff\\n' \"$k\" \"$e\" \"$(date +%s%N)\"; done ;;\n"
                   "listen-port) cat \"$N/$2.port\" 2>/dev/null || echo 41000 ;;\n"
                   "endpoints) cat \"$N/$2.peer\" 2>/dev/null || printf 'k\\t198.51.100.1:51820\\n' ;; esac\n");
        // Where a path is: what a test put in "place", else one disk for all.
        stub("findmnt", "S=" + state + "\n"
                        "case \"$*\" in\n"
                        "*--poll*) echo $$ >\"$S/mon.findmnt\"; exec sleep 60 ;;\n"
                        "esac\n"
                        "[ ! -e \"$S/unsettled\" ] || { echo '{\"filesystems\":[{\"target\":\"/\",\"source\":\"/dev/sdb1\","
                        "\"fstype\":\"ext4\",\"uuid\":null,\"fsroot\":\"/\",\"maj:min\":\"8:17\"}]}'; exit 0; }\n"
                        "cat \"$S/place\" 2>/dev/null || echo '{\"filesystems\":[{\"target\":\"/\",\"source\":\"/dev/sda2\","
                        "\"fstype\":\"ext4\",\"uuid\":\"1111\",\"fsroot\":\"/\",\"maj:min\":\"8:2\"}]}'\n");
        stub("udevadm", "echo \"udevadm $*\" >>" + state + "/log\n[ -e " + state + "/never ] || rm -f " + state + "/unsettled\n");
        // The kernel's OpenVPN module, as the helper's netlink question has it.
        stub("python3", "cat >/dev/null; cat " + net + "/peers 2>/dev/null\n");
        stub("ss", "case \"$1\" in -H) cat " + net + "/udp 2>/dev/null ;; esac\n");
        for (const char *name : {"setpriv", "flock"})
            stub(name, "exit 0\n");
        put(state + "/events", "");
        tunnel("wg0", 7);
        routeVia("wg0");
    }

    // A second user who approved the same VPN.
    void addOther() {
        put(root + "/etc/echo-torrent/other/vpn.json", get(root + "/etc/echo-torrent/u/vpn.json"));
    }
    QJsonObject otherRecord() const {
        return QJsonDocument::fromJson(get(root + "/run/echo-torrent/other/tunnel.json")).object();
    }
    // A line from `ip monitor`.
    void event() {
        QFile file(state + "/events");
        QVERIFY(file.open(QIODevice::Append));
        file.write("7: wg0: <UP> mtu 1420\n");
    }
    void start(QProcess &process, const QStringList &arguments, const QString &caller = {}) {
        QProcessEnvironment environment;
        environment.insert("PATH", dir.filePath("bin") + ":/usr/bin:/bin");
        environment.insert("ECHO_LOCK_ROOT", root);
        if (!caller.isEmpty())
            environment.insert("PKEXEC_UID", caller);
        process.setProcessEnvironment(environment);
        process.start("bash", QStringList{"-p", helper} + arguments);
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
    void engine(bool active) {
        put(state + "/active", active ? "active\n" : "inactive\n");
        const QString group = root + "/sys/fs/cgroup/system.slice/echo-torrent-engine@u.service";
        put(group + "/cgroup.events", active ? "populated 1\nfrozen 0\n" : "populated 0\nfrozen 0\n");
        put(group + "/cgroup.procs", active ? "4321\n" : "");
    }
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
            if (!path.contains("/run/echo-torrent/.lock"))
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

// `echo-lock watch`, with its monitors, ended with all it started.
struct Watcher {
    Machine &m;
    QProcess process;
    explicit Watcher(Machine &machine, const QString &roundLimit = {}, bool traced = false) : m(machine) {
        QProcessEnvironment environment;
        if (!roundLimit.isEmpty())
            environment.insert("ECHO_LOCK_ROUND_LIMIT", roundLimit);
        environment.insert("PATH", m.dir.filePath("bin") + ":/usr/bin:/bin");
        environment.insert("ECHO_LOCK_ROOT", m.root);
        process.setProcessEnvironment(environment);
        process.setStandardErrorFile(m.state + "/watch.err");
        process.setStandardOutputFile(QProcess::nullDevice());
        process.start("bash", QStringList{"-p"} + (traced ? QStringList{"-x"} : QStringList{}) +
                                  QStringList{m.helper, "watch"});
    }
    ~Watcher() {
        process.kill();
        process.waitForFinished();
        QTest::qWait(500); // a round under way has its own group, and ends by itself
        for (const char *name : {"ip", "nft", "findmnt"}) {
            const int left = get(m.state + "/mon." + name).trimmed().toInt();
            if (left > 0)
                ::kill(left, SIGKILL);
        }
    }
    // How many times the script has been started to look after a user.
    int shells() const { return get(m.state + "/getent").count('\n'); }
};

// What Echo 0.1.3 installed: each file, and the copy kept beside it.
const QStringList kOldFiles = {"etc/systemd/system/echo-torrent-engine.service",
                               "etc/systemd/system/echo-torrent-engine-lock.service",
                               "usr/lib/echo-torrent/engine-lock",
                               "etc/NetworkManager/dispatcher.d/90-echo-torrent-engine",
                               "etc/polkit-1/rules.d/49-echo-torrent-engine.rules",
                               "etc/echo-torrent/folders.json",
                               "etc/echo-torrent/resolv.conf"};
const QString kOldWants = "/etc/systemd/system/multi-user.target.wants/echo-torrent-engine.service";

QString recordOf(const QString &file) { return "etc/echo-torrent/installed/" + file.section('/', -1); }

// A 0.1.3 as it stands on a machine, its engine running, with what the user has.
void oldEcho(Machine &m, const QByteArray &owner = "u") {
    for (const QString &file : kOldFiles) {
        QByteArray text = "# " + file.toUtf8() + " of 0.1.3\n";
        if (file.endsWith("echo-torrent-engine.service"))
            text += "[Service]\nUser=" + owner + "\n";
        put(m.root + "/" + file, text);
        put(m.root + "/" + recordOf(file), text);
    }
    // The dispatcher has since taken the VPN's servers.
    put(m.root + "/etc/echo-torrent/resolv.conf",
        "# From surfshark0, by 90-echo-torrent-engine.\nnameserver 162.252.172.57\n");
    put(m.root + "/etc/echo-torrent/resolv.conf.previous",
        "# From surfshark0, by 90-echo-torrent-engine.\nnameserver 149.154.159.92\n");
    put(m.root + "/etc/echo-torrent/system-revision", QByteArray(64, 'a') + "\n");
    QDir().mkpath(QFileInfo(m.root + kOldWants).path());
    QFile::link("/etc/systemd/system/echo-torrent-engine.service", m.root + kOldWants);
    put(m.root + "/run/echo-torrent-lock/pin", "3 echo-torrent-0123456789abcdef\n");
    put(m.state + "/old", "active\n");
    put(m.state + "/oldlock", "active\n");
    put(m.state + "/old.nft", "table inet echo_torrent\n");
}

QMap<QString, QByteArray> usersOwn(const Machine &m) {
    QMap<QString, QByteArray> found;
    QDirIterator it(m.home, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        found.insert(path, get(path));
    }
    return found;
}

void torrents(const Machine &m) {
    const QString config = m.home + "/.config/echo-torrent/";
    put(config + "echo-torrent.json", "{\"downloadDir\":\"x\"}");
    put(config + "engine/settings.json", "{\"rpc_bind_address\":\"unix:/run/echo-torrent-engine/rpc.sock\"}");
    put(config + "engine/torrents/a.torrent", "torrent");
    put(config + "engine/resume/a.resume", "resume");
    put(m.home + "/Downloads/a.part", "half a file");
}

bool there(const QString &path) { return QFileInfo(path).isSymLink() || QFileInfo::exists(path); }

// Every trace of 0.1.3 that was Echo's is gone.
QStringList oldLeft(const Machine &m) {
    QStringList left;
    QStringList all = kOldFiles;
    for (const QString &file : kOldFiles)
        all << recordOf(file);
    all << "etc/echo-torrent/resolv.conf.previous" << "etc/echo-torrent/system-revision"
        << "etc/echo-torrent/installed" << "run/echo-torrent-lock" << kOldWants.mid(1);
    for (const QString &file : all)
        if (there(m.root + "/" + file))
            left << file;
    return left;
}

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

    // With nothing changing, the watcher looks without starting itself again.
    void anIdleWatcherStartsNoShells_data() {
        QTest::addColumn<bool>("running");
        QTest::newRow("engine running") << true;
        QTest::newRow("engine stopped, its table kept") << false;
    }
    void anIdleWatcherStartsNoShells() {
        QFETCH(bool, running);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.engine(running);
        Watcher watcher(m);
        QTest::qWait(6000); // the start, and the first look
        put(m.state + "/log", "");
        const int before = watcher.shells();
        QTest::qWait(6000);
        QCOMPARE(watcher.shells() - before, 0);
        QVERIFY2(get(m.state + "/log").isEmpty(), get(m.state + "/log").constData());
    }

    // What makes no event is still seen within a few seconds, long before the
    // full round; no monitor here ever says anything.
    void theWatcherSeesWhatMakesNoEvent_data() {
        QTest::addColumn<QString>("change");
        for (const char *change : {"server moved", "port changed", "mark set", "key changed", "made anew", "new index",
                                   "address changed", "gone", "not the way out", "active only later"})
            QTest::newRow(change) << QString(change);
    }
    void theWatcherSeesWhatMakesNoEvent() {
        QFETCH(QString, change);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        if (change == "active only later")
            put(m.state + "/active", "activating\n");
        Watcher watcher(m);
        QTest::qWait(5000);
        put(m.state + "/log", "");
        const auto said = [&m](const char *what) { return get(m.state + "/log").contains(what); };
        if (change == "server moved" || change == "active only later") {
            put(m.net + "/wg0.peer", "k\t198.51.100.9:51820\n");
            if (change == "active only later") {
                QTest::qWait(3000);
                QVERIFY(!m.table().contains("198.51.100.9"));
                put(m.state + "/active", "active\n"); // nothing else moves
            }
            QTRY_VERIFY_WITH_TIMEOUT(m.table().contains("ip daddr 198.51.100.9 udp dport 51820"), 5000);
        } else if (change == "port changed") {
            put(m.net + "/wg0.port", "42000");
            QTRY_VERIFY_WITH_TIMEOUT(m.table().contains("udp sport 42000"), 5000);
        } else if (change == "mark set") {
            put(m.net + "/wg0.mark", "0xca6c");
            QTRY_VERIFY_WITH_TIMEOUT(m.table().contains("meta mark 0xca6c"), 5000);
        } else if (change == "key changed") {
            put(m.net + "/wg0.key", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC=\n");
            QTRY_COMPARE_WITH_TIMEOUT(m.assigned(), QString(kNever), 5000);
            QVERIFY(said("nft load 0"));
        } else if (change == "made anew") {
            m.tunnel("wg0", 7);
            QTRY_VERIFY_WITH_TIMEOUT(said("nft load 0") && said("restart echo-torrent-engine"), 5000);
        } else if (change == "new index") {
            m.tunnel("wg0", 12);
            QTRY_COMPARE_WITH_TIMEOUT(m.record().value("ifindex").toInt(), 12, 5000);
        } else if (change == "address changed") {
            m.tunnel("wg0", 7, "wireguard", "10.5.0.9");
            QTRY_COMPARE_WITH_TIMEOUT(m.record().value("v4").toString(), QString("10.5.0.9"), 5000);
        } else {
            if (change == "gone")
                m.gone("wg0");
            else
                m.routeVia("eth0");
            QTRY_VERIFY_WITH_TIMEOUT(said("nft load 0") && m.record().value("ifindex").toInt() == 0, 5000);
            QVERIFY(!said("stop echo-torrent-engine"));
        }
    }

    // A change holds up its own user's rounds, and nobody else's.
    void oneUsersChangeDoesNotHoldUpAnothers() {
        Machine m;
        QVERIFY(QFile::remove(m.dir.filePath("bin/flock"))); // the real one
        QCOMPARE(m.setup().code, 0);
        m.addOther();
        put(m.state + "/slow", "");
        QProcess change, own;
        m.start(change, {"folders", "--downloads=" + m.home + "/Downloads"}, QString::number(::getuid()));
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/log").count("stop echo-torrent-engine@u") > 1, 5000);
        m.start(own, {"reconcile", "u"});
        QProcess other;
        m.start(other, {"reconcile", "other"});
        QVERIFY2(other.waitForFinished(5000), "held up by another user's change");
        QCOMPARE(other.exitCode(), 0);
        QVERIFY2(!own.waitForFinished(1000), "not held up by the user's own change");
        QVERIFY(QFile::remove(m.state + "/slow"));
        QVERIFY(change.waitForFinished(10000));
        QVERIFY(own.waitForFinished(10000));
        QCOMPARE(change.exitCode(), 0);
        QCOMPARE(own.exitCode(), 0);
        // Nobody but root can open a lock, so nobody can hold one against it.
        for (const QString &name : {QString(".lock"), ".lock." + QString::number(::getuid()), QString(".lock.4242")})
            QCOMPARE(QFile::permissions(m.root + "/run/echo-torrent/" + name) &
                         (QFile::ReadGroup | QFile::ReadOther | QFile::WriteGroup | QFile::WriteOther),
                     QFile::Permissions());
    }

    void theWatcherGoesOnWhileOneUsersRoundHangs() {
        Machine m;
        QVERIFY(QFile::remove(m.dir.filePath("bin/flock")));
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.addOther();
        Watcher watcher(m);
        QTRY_COMPARE_WITH_TIMEOUT(m.otherRecord().value("ifindex").toInt(), 7, 10000);
        QTest::qWait(3000);
        put(m.state + "/slow", ""); // u's engine takes its time to stop
        put(m.state + "/log", "");
        m.tunnel("wg0", 12);
        m.event();
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/log").contains("stop echo-torrent-engine@u"), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(m.otherRecord().value("ifindex").toInt(), 12, 5000);
        m.tunnel("wg0", 13);
        m.event();
        QTRY_COMPARE_WITH_TIMEOUT(m.otherRecord().value("ifindex").toInt(), 13, 5000);
        QCOMPARE(m.record().value("ifindex").toInt(), 7);
        // What happened meanwhile isn't lost on the one that hung.
        QVERIFY(QFile::remove(m.state + "/slow"));
        QTRY_COMPARE_WITH_TIMEOUT(m.record().value("ifindex").toInt(), 13, 5000);
    }

    // A stop may take a minute, for the files' sake, so the lock never leaves the
    // shutting in to it: the table goes first, or else the engine is killed.
    void aRoundThatFailsShutsTheTableBeforeStopping() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.state + "/log", "");
        m.stub("flock", "exit 1\n"); // no round can be done
        Watcher watcher(m);
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/log").contains("stop echo-torrent-engine@u"), 10000);
        const QByteArray log = get(m.state + "/log");
        const int shut = log.indexOf("nft load 0");
        QVERIFY2(shut >= 0 && shut < log.indexOf("stop echo-torrent-engine@u"), log.constData());
    }

    void aTableThatCannotBeShutKillsTheEngine() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.stub("nft", "case \"$*\" in '-s -n list table'*) cat " + m.state + "/table ;; *) exit 1 ;; esac\n");
        put(m.net + "/wg0.key", "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC=\n");
        put(m.state + "/log", "");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        const QByteArray log = get(m.state + "/log");
        const int killed = log.indexOf("kill --signal=SIGKILL echo-torrent-engine@u");
        QVERIFY2(killed >= 0 && killed < log.indexOf("stop echo-torrent-engine@u"), log.constData());
    }

    // A finished round's number can be another process's by the time it is
    // looked at, so a live process of that number proves nothing: only the
    // shell's own running children are rounds under way.
    void aStaleRoundIsNotTakenForARunningOne() {
        Machine m;
        put(m.state + "/reap.sh",
            "set -Eeuo pipefail\n"
            "state=$2 round_handled=10 round_limit=600\n"
            "say() { echo \"$*\" >&2; }\n"
            "declare -A busy=() age=() closing=()\n"
            "eval \"$(sed -n '/^reap() {/,/^}/p' \"$1\")\"\n"
            "sleep 30 & running=$!\n"
            "sh -c 'exit 0' & ok=$!\n"
            "sh -c 'exit 10' & handled=$!\n"
            "sh -c 'exit 1' & crashed=$!\n"
            "sleep 0.3\n"
            "busy=([stale]=$3 [running]=$running [ok]=$ok [handled]=$handled [crashed]=$crashed)\n"
            "for name in \"${!busy[@]}\"; do age[$name]=0; done\n"
            "reap 1\n"
            "for name in \"${!busy[@]}\"; do echo \"busy $name\"; done\n"
            "for name in \"${!closing[@]}\"; do echo \"closing $name\"; done\n"
            "kill $running\n");
        QProcess shell;
        // This process: alive, and no child of that shell's.
        shell.start("bash", {m.state + "/reap.sh", m.helper, m.state, QString::number(::getpid())});
        QVERIFY(shell.waitForFinished(20000));
        QVERIFY2(shell.exitCode() == 0, shell.readAllStandardError().constData());
        QByteArrayList said = shell.readAllStandardOutput().trimmed().split('\n');
        std::sort(said.begin(), said.end());
        QCOMPARE(said, (QByteArrayList{"busy running", "closing crashed", "closing stale"}));
    }

    void aHungRoundIsEndedAndItsEngineStopped() {
        Machine m;
        QVERIFY(QFile::remove(m.dir.filePath("bin/flock")));
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.addOther();
        Watcher watcher(m, "6");
        QTRY_COMPARE_WITH_TIMEOUT(m.otherRecord().value("ifindex").toInt(), 7, 10000);
        QTest::qWait(3000);
        put(m.state + "/log", "");
        put(m.state + "/hang", "");
        m.tunnel("wg0", 12);
        m.event();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(m.state + "/hung.pid"), 5000);
        // The others go on meanwhile.
        QTRY_COMPARE_WITH_TIMEOUT(m.otherRecord().value("ifindex").toInt(), 12, 4000);
        QVERIFY(!get(m.state + "/log").contains("stop echo-torrent-engine@u"));
        // At the limit: shut in, stopped, and said why.
        QTRY_VERIFY_WITH_TIMEOUT(m.record().value("reason").toString().contains("couldn't check"), 12000);
        const QByteArray log = get(m.state + "/log");
        const int shut = log.indexOf("nft load 0"), stop = log.indexOf("stop echo-torrent-engine@u");
        QVERIFY2(shut >= 0 && shut < stop, log.constData());
        QVERIFY(!m.engineActive());
        // Ended with all it had started.
        const int left = get(m.state + "/hung.pid").trimmed().toInt();
        QTRY_VERIFY_WITH_TIMEOUT(::kill(left, 0) != 0, 3000);
        // And it is looked after again.
        QVERIFY(QFile::remove(m.state + "/hang"));
        m.event();
        QTRY_COMPARE_WITH_TIMEOUT(m.record().value("ifindex").toInt(), 12, 8000);
    }

    // A round that ends without having said it failed, as one killed does.
    void aKilledRoundFailsClosed() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        Watcher watcher(m);
        QTest::qWait(3000);
        put(m.state + "/log", "");
        put(m.state + "/hang", "");
        m.tunnel("wg0", 12);
        m.event();
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/hung.group").trimmed().toInt() > 0, 5000);
        const int round = get(m.state + "/hung.group").trimmed().toInt();
        QVERIFY2(round != ::getpgrp(), "the round has no group of its own"); // never kill ours
        QCOMPARE(::kill(round, SIGKILL), 0);
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/log").contains("stop echo-torrent-engine@u"), 6000);
        QVERIFY(get(m.state + "/log").contains("nft load 0"));
        ::kill(-round, SIGKILL);
    }

    // The monitors' shell ends its own jobs, not the rounds under way.
    void aDeadMonitorEndsNoRound() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        Watcher watcher(m);
        QTest::qWait(3000);
        put(m.state + "/log", "");
        put(m.state + "/hang", "");
        m.tunnel("wg0", 12);
        m.event();
        QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/hung.group").trimmed().toInt() > 0, 5000);
        const int round = get(m.state + "/hung.group").trimmed().toInt();
        // Twice: the second shell was made while the round was under way.
        for (int time = 0; time < 2; ++time) {
            const int monitor = get(m.state + "/mon.ip").trimmed().toInt();
            QCOMPARE(::kill(monitor, SIGKILL), 0);
            QTRY_VERIFY_WITH_TIMEOUT(get(m.state + "/mon.ip").trimmed().toInt() != monitor &&
                                         get(m.state + "/mon.ip").trimmed().toInt() > 0, 8000);
            QTest::qWait(1500);
        }
        QCOMPARE(::kill(round, 0), 0);
        QVERIFY(!get(m.state + "/log").contains("stop echo-torrent-engine"));
        QVERIFY(QFile::remove(m.state + "/hang"));
    }

    // A stop that fails is tried again within seconds, and not in a tight loop.
    void aStopThatFailsIsTriedAgain() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        put(m.state + "/log", "");
        m.stub("flock", "exit 1\n");
        put(m.state + "/nostop", "");
        Watcher watcher(m);
        // Events all the while, as the table being loaded makes them.
        for (int i = 0; i < 90; ++i) {
            QTest::qWait(100);
            m.event();
        }
        const int tries = get(m.state + "/log").count("stop echo-torrent-engine@u");
        QVERIFY2(tries >= 3 && tries <= 8, qPrintable(QString::number(tries)));
    }

    // OpenVPN makes no event when its server moves or its profile changes either.
    void theWatcherSeesAnOpenVpnServerMove() {
        Machine m;
        m.tunnel("nordtun", 9, "ovpn", "10.8.0.2");
        m.routeVia("nordtun");
        put(m.net + "/peers", "ip daddr 198.51.100.1 udp dport 1194 udp sport 58326\n");
        QCOMPARE(m.run({"setup", "--interface=nordtun", "--downloads=" + m.home + "/Downloads"}).code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        Watcher watcher(m);
        QTest::qWait(5000);
        const int before = watcher.shells();
        QTest::qWait(4000);
        QCOMPARE(watcher.shells(), before);
        put(m.net + "/peers", "ip daddr 198.51.100.2 udp dport 1194 udp sport 58326\n");
        QTRY_VERIFY_WITH_TIMEOUT(m.table().contains("ip daddr 198.51.100.2 udp dport 1194"), 5000);
        put(m.net + "/nm", "nordtun:connected:11111111-2222-3333-4444-555555555555\n");
        QTRY_COMPARE_WITH_TIMEOUT(m.assigned(), QString(kNever), 5000);
    }

    // A folder your own group may write is as good as yours, and looking at the
    // group must not touch the running engine.
    void aFolderYourOwnGroupMayWriteIsAccepted() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        for (const QString &folder : {m.home + "/Downloads", m.home + "/Films"})
            QVERIFY(QFile::setPermissions(folder, QFile::Permissions(0x7775 & 0x7777)));
        QCOMPARE(int(QFileInfo(m.home + "/Downloads").permissions() & QFile::WriteGroup), int(QFile::WriteGroup));
        put(m.state + "/log", "");
        const auto ran = m.run({"folders", "--downloads=" + m.home + "/Downloads", "--films=" + m.home + "/Films"});
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QVERIFY2(!get(m.state + "/log").contains("nft load"), get(m.state + "/log").constData());
        const auto again = m.setup();
        QVERIFY2(again.code == 0, qPrintable(again.error));
    }

    // With the real ip, which the stand-in can't speak for, in a network of its
    // own: what the watcher samples has the tunnel's address in it.
    void theSampleHasTheAddresses() {
        const QStringList ownNetwork{"--user", "--map-current-user", "--net", "--keep-caps"};
        QProcess probe;
        probe.start("unshare", ownNetwork + QStringList{"ip", "link", "set", "lo", "up"});
        if (!probe.waitForFinished(10000) || probe.exitCode() != 0)
            QSKIP("no network namespace of one's own here");
        Machine m;
        QDir().mkpath(m.dir.filePath("mine"));
        QDir().mkpath(m.dir.filePath("run"));
        put(m.state + "/sample.sh",
            "set -Eeuo pipefail\n"
            "[ \"$(ip -o link show | wc -l)\" = 1 ] || { echo 'not a network of its own'; exit 1; }\n"
            "ip link set lo up\n"
            "ip addr add 10.5.0.2/32 dev lo valid_lft 500 preferred_lft 500\n"
            "eval \"$(sed -n -e '/^never=/p' -e '/^table_form=/p' -e '/^group_form=/p' -e '/^probes=/p' "
            "-e '/^valid_interface() {$/,/^}/p' -e '/^sample() {$/,/^}/p' \"$1\")\"\n"
            "root=$2 mine=$2/mine run=$2/run\n"
            "printf '1 x\\n' >\"$run/pin\"\n"
            "echo 'echo_torrent_1000 table inet echo_torrent_1000 socket cgroupv2 level 2 \"g/e\"' >\"$run/table\"\n"
            "echo '{\"name\":\"lo\",\"kind\":\"wireguard\"}' >\"$run/tunnel.json\"\n"
            "sample; one=$REPLY; sleep 2; sample; two=$REPLY\n"
            "[[ $one == *'inet 10.5.0.2/32'* ]] || { echo \"no address in: $one\"; exit 1; }\n"
            "[[ $one == \"$two\" ]] || { echo 'a lifetime counting down was taken for a change'; exit 1; }\n"
            "ip addr add 10.5.0.9/32 dev lo\n"
            "sample; [[ $REPLY == *'inet 10.5.0.9/32'* ]] || { echo 'a second address was not seen'; exit 1; }\n");
        QProcess shell;
        shell.start("unshare", ownNetwork + QStringList{"bash", m.state + "/sample.sh", m.helper, m.dir.path()});
        QVERIFY(shell.waitForFinished(20000));
        const QByteArray said = shell.readAllStandardOutput() + shell.readAllStandardError();
        QVERIFY2(shell.exitCode() == 0, said.constData());
    }

    // A round is ended with its process group, so nothing may leave it: a
    // `timeout` of its own would, holding the user's lock.
    void timedCommandsStayInTheirRoundsGroup() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.stub("stat", "ps -o pgid= -p $$ >>\"" + m.state + "/groups\"; exec /usr/bin/stat \"$@\"\n");
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        const QList<QByteArray> groups = get(m.state + "/groups").trimmed().split('\n');
        QVERIFY(!groups.first().isEmpty());
        for (const QByteArray &group : groups)
            QCOMPARE(group.trimmed().toInt(), int(::getpgrp()));
    }

    void aSwitchOfVpnHasTimeForItsWorstCase() {
        const QByteArray unit = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-torrent-use@.service");
        // 180 for the lock, 60 to ask the engine to stop and 60 to kill it, 90 to start.
        QVERIFY(unit.contains("\nTimeoutStartSec=420\n"));
    }

    // Nothing is left owing to a user who is gone: the watcher rests again.
    void aRemovedUserLeavesNothingOwed() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        Watcher watcher(m, {}, true);
        QTest::qWait(3000);
        put(m.state + "/hang", "");
        m.tunnel("wg0", 12);
        m.event();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(m.state + "/hung.pid"), 5000);
        m.event(); // owed one more after the round under way
        QTest::qWait(500);
        QVERIFY(QFile::remove(m.root + "/etc/echo-torrent/u/vpn.json"));
        QVERIFY(QFile::remove(m.state + "/hang"));
        QTest::qWait(3000);
        const auto quick = [&m] { return get(m.state + "/watch.err").count("read -r -t 0.1 "); };
        const int before = quick();
        QTest::qWait(3000);
        QCOMPARE(quick() - before, 0);
    }

    void anOlderEchoIsTakenOver() {
        Machine m;
        torrents(m);
        oldEcho(m);
        const auto mine = usersOwn(m);
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(oldLeft(m), QStringList());
        QCOMPARE(usersOwn(m), mine);
        QCOMPARE(m.assigned(), QString("wg0"));
        // Stopped first; the old files still there when the new lock went in.
        const QByteArray log = get(m.state + "/log");
        QVERIFY(log.indexOf("systemctl stop echo-torrent-engine.service")
                < log.indexOf("enable --now echo-torrent-watch.service"));
        QCOMPARE(get(m.state + "/at.enable").count('\n'), 2);
        const int watcher = log.indexOf("systemctl stop echo-torrent-engine-lock.service");
        QVERIFY(watcher >= 0 && watcher < log.indexOf("nft delete old table"));
        QVERIFY(!there(m.state + "/old.nft"));
    }

    void anOlderEngineThatWontStopChangesNothing_data() {
        QTest::addColumn<QByteArray>("stays");
        QTest::addColumn<bool>("populated");
        QTest::newRow("still active") << QByteArray("active\n") << false;
        QTest::newRow("still stopping") << QByteArray("deactivating\n") << false;
        QTest::newRow("a process left") << QByteArray("failed\n") << true;
    }
    void anOlderEngineThatWontStopChangesNothing() {
        QFETCH(QByteArray, stays);
        QFETCH(bool, populated);
        Machine m;
        oldEcho(m);
        put(m.state + "/old.stays", stays);
        if (populated)
            put(m.root + "/sys/fs/cgroup/system.slice/echo-torrent-engine.service/cgroup.events",
                "populated 1\nfrozen 0\n");
        const auto before = m.tree();
        const auto ran = m.setup();
        QVERIFY(ran.code != 0);
        QVERIFY2(ran.error.contains("sudo systemctl stop echo-torrent-engine.service"), qPrintable(ran.error));
        QCOMPARE(m.tree(), before);
        QVERIFY(there(m.root + kOldWants));
        QVERIFY(there(m.state + "/old.nft"));
    }

    // Killed after each step in turn: the old engine either cannot start or
    // still has the whole of its lock, and running setup again finishes.
    void aTakeOverCutOffAnywhereCanBeRunAgain() {
        int step = 1;
        for (; step < 80; ++step) {
            Machine m;
            torrents(m);
            oldEcho(m);
            const auto mine = usersOwn(m);
            QByteArray script = get(m.helper);
            script.replace("\nstep() { :; }\n",
                           "\nsteps=0\nstep() { steps=$((steps + 1)); ((steps != " + QByteArray::number(step)
                               + ")) || kill -9 $$; }\n");
            const QString killer = m.dir.filePath("echo-lock");
            put(killer, script);
            const auto ran = m.run({"setup", "--interface=wg0", "--downloads=" + m.home + "/Downloads"},
                                   QString::number(::getuid()), killer);
            if (ran.code == 0)
                break;
            if (there(m.root + "/" + kOldFiles[0])) {
                for (const QString &part : {kOldFiles[1], kOldFiles[2]})
                    QVERIFY2(there(m.root + "/" + part), qPrintable(QString("step %1: %2").arg(step).arg(part)));
            } else {
                QCOMPARE(get(m.state + "/old").trimmed(), QByteArray("inactive"));
                QVERIFY2(!get(m.dropin()).isEmpty(), qPrintable(QString("step %1").arg(step)));
            }
            if (!there(m.state + "/old.nft")) {
                QCOMPARE(get(m.state + "/old").trimmed(), QByteArray("inactive"));
                QCOMPARE(get(m.state + "/oldlock").trimmed(), QByteArray("inactive"));
            }
            const auto again = m.setup();
            QVERIFY2(again.code == 0, qPrintable(QString("step %1: ").arg(step) + again.error));
            QVERIFY2(oldLeft(m).isEmpty(), qPrintable(QString("step %1: ").arg(step) + oldLeft(m).join(' ')));
            QCOMPARE(usersOwn(m), mine);
            QVERIFY2(!there(m.state + "/old.nft"), qPrintable(QString("step %1").arg(step)));
        }
        QVERIFY2(step > 15 && step < 80, qPrintable(QString::number(step)));
    }

    void noOlderEchoNothingExtra() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        QVERIFY(!get(m.state + "/log").contains("stop echo-torrent-engine.service"));
        QVERIFY(!get(m.state + "/log").contains("stop echo-torrent-engine-lock.service"));
        QVERIFY(!get(m.state + "/log").contains("nft delete old table"));
    }

    void aPartlyRemovedOlderEchoIsFinished_data() {
        QTest::addColumn<QStringList>("gone");
        QTest::newRow("engine unit gone") << QStringList{kOldFiles[0], recordOf(kOldFiles[0])};
        QTest::newRow("lock parts gone") << QStringList{kOldFiles[1], kOldFiles[2], recordOf(kOldFiles[2])};
        QTest::newRow("only the records left") << kOldFiles;
    }
    void aPartlyRemovedOlderEchoIsFinished() {
        QFETCH(QStringList, gone);
        Machine m;
        oldEcho(m);
        for (const QString &file : gone)
            QVERIFY(QFile::remove(m.root + "/" + file));
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(oldLeft(m), QStringList());
    }

    // Cut off with the old engine's unit already gone, Echo no longer offers
    // setup: the next change finishes the job.
    void theNextChangeFinishesATakeOver_data() {
        QTest::addColumn<QStringList>("change");
        QTest::newRow("folders") << QStringList{"folders", "--downloads=%H/Downloads"};
        QTest::newRow("approve") << QStringList{"approve", "--interface=wg0"};
    }
    void theNextChangeFinishesATakeOver() {
        QFETCH(QStringList, change);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        oldEcho(m);
        QVERIFY(QFile::remove(m.root + "/" + kOldFiles[0]));
        put(m.state + "/old", "inactive\n");
        change.replaceInStrings("%H", m.home);
        const auto ran = m.run(change);
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(oldLeft(m), QStringList());
    }

    // The old watcher would put its table back, and may still be needed.
    void theOlderTableStaysWhileItsWatcherRuns() {
        Machine m;
        oldEcho(m);
        put(m.state + "/oldlock.stays", "");
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QVERIFY2(ran.error.contains("lock is still running"), qPrintable(ran.error));
        QVERIFY(there(m.state + "/old.nft"));
        QVERIFY(there(m.root + "/usr/lib/echo-torrent/engine-lock"));
        QVERIFY(QFile::remove(m.state + "/oldlock.stays"));
        QCOMPARE(m.run({"folders", "--downloads=" + m.home + "/Downloads"}).code, 0);
        QVERIFY(!there(m.state + "/old.nft"));
        QCOMPARE(oldLeft(m), QStringList());
    }

    // Both engines would write one torrent list. Cut off before the old one was
    // taken away, nothing starts the new one beside it, running or due at boot.
    void nothingStartsTheNewEngineBesideTheOldOne_data() {
        QTest::addColumn<QStringList>("change");
        QTest::addColumn<bool>("running");
        const QStringList folders{"folders", "--downloads=%H/Downloads"}, approve{"approve", "--interface=wg0"},
            verify{"verify", "u"};
        for (const auto &[name, change] : {std::pair("folders", folders), std::pair("approve", approve),
                                           std::pair("the engine's start", verify)}) {
            QTest::newRow(qPrintable(QString(name) + ", old running")) << change << true;
            QTest::newRow(qPrintable(QString(name) + ", old due at boot")) << change << false;
        }
    }
    void nothingStartsTheNewEngineBesideTheOldOne() {
        QFETCH(QStringList, change);
        QFETCH(bool, running);
        Machine m;
        QCOMPARE(m.setup().code, 0);
        oldEcho(m);
        if (running)
            QVERIFY(QFile::remove(m.root + kOldWants)); // 0.1.3 as installed: not enabled
        else
            put(m.state + "/old", "inactive\n");
        put(m.state + "/log", "");
        const auto dropin = get(m.dropin());
        const bool internal = change.first() == "verify";
        change.replaceInStrings("%H", m.home);
        const auto ran = internal ? m.internal(change) : m.run(change);
        QVERIFY(ran.code != 0);
        QVERIFY2(ran.error.contains("Run Echo's setup again"), qPrintable(ran.error));
        QCOMPARE(get(m.dropin()), dropin);
        const QByteArray log = get(m.state + "/log");
        QVERIFY2(!log.contains("restart echo-torrent-engine@u") && !log.contains("start echo-torrent-engine@u.service\n"),
                 log.constData());
        QVERIFY(!log.contains("stop echo-torrent-engine.service"));
        QCOMPARE(oldLeft(m).contains(kOldFiles[0]), true);
        if (internal) {
            // Or it is tried again every 30 s, and each try stops the old one.
            QVERIFY2(log.contains("systemctl --no-block stop echo-torrent-engine@u.service"), log.constData());
            QVERIFY(m.record().value("reason").toString().contains("Run Echo's setup again"));
        }
    }

    // A drive just plugged in may be mounted before udev has read its file
    // system: told by its device then, it is another drive the next time.
    void aDriveUdevIsStillReadingIsWaitedFor_data() {
        QTest::addColumn<bool>("atStart");
        QTest::newRow("when approved") << false;
        QTest::newRow("at the engine's start") << true;
    }
    void aDriveUdevIsStillReadingIsWaitedFor() {
        QFETCH(bool, atStart);
        Machine m;
        if (atStart)
            QCOMPARE(m.setup().code, 0);
        put(m.state + "/unsettled", "");
        const auto ran = atStart ? m.internal({"verify", "u"}) : m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        const QByteArray folders = get(m.root + "/etc/echo-torrent/u/folders.json");
        QVERIFY2(folders.contains("uuid:1111") && !folders.contains("at:"), folders.constData());
    }

    // A file system with no UUID at all is asked about once more, and no longer.
    void aDriveWithoutAUuidIsNotWaitedForForEver() {
        Machine m;
        put(m.state + "/unsettled", "");
        put(m.state + "/never", "");
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QVERIFY(get(m.root + "/etc/echo-torrent/u/folders.json").contains("at:ext4:/dev/sdb1"));
        for (const QByteArray &line : lines(get(m.state + "/log"), "udevadm "))
            QCOMPARE(line, QByteArray("udevadm settle --timeout=5"));
    }

    // Stopping the watcher ends a round wherever it is, and bash runs the
    // clean-up with that function's own variables in sight.
    void aRoundCutOffCleansUpQuietly() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        put(m.state + "/hang", "");
        put(m.state + "/log", "");
        QProcess round;
        QProcessEnvironment environment;
        environment.insert("PATH", m.dir.filePath("bin") + ":/usr/bin:/bin");
        environment.insert("ECHO_LOCK_ROOT", m.root);
        round.setProcessEnvironment(environment);
        // A group of its own, as the unit's cgroup is: all of it is signalled.
        round.start("setsid", {"bash", "-p", m.helper, "reconcile", "u"});
        QVERIFY(QTest::qWaitFor([&] { return !get(m.state + "/hung.group").trimmed().isEmpty(); }, 10000));
        const pid_t group = get(m.state + "/hung.group").trimmed().toInt();
        QVERIFY2(group > 1 && group != ::getpgrp(), "the round has no group of its own");
        QCOMPARE(::kill(-group, SIGTERM), 0);
        QVERIFY(round.waitForFinished(10000));
        const QString said = QString::fromUtf8(round.readAllStandardError());
        QVERIFY2(!said.contains("unbound variable"), qPrintable(said));
        QCOMPARE(round.exitCode(), 130);
    }

    // A round that fails has changed nothing it could put back.
    void aFailedRoundUndoesNothing() {
        Machine m;
        QCOMPARE(m.setup().code, 0);
        QCOMPARE(m.internal({"verify", "u"}).code, 0);
        m.engine(true);
        QCOMPARE(m.internal({"reconcile", "u"}).code, 0);
        // The server moves, and the engine's cgroup can't be had.
        put(m.net + "/wg0.peer", "k\t198.51.100.2:51820\n");
        put(m.state + "/nogroup", "");
        put(m.state + "/log", "");
        const auto ran = m.internal({"reconcile", "u"});
        QVERIFY(ran.code != 0);
        QVERIFY2(ran.error.contains("no cgroup"), qPrintable(ran.error));
        QVERIFY2(!ran.error.contains("the change failed"), qPrintable(ran.error));
        QVERIFY(!get(m.state + "/log").contains("daemon-reload"));
    }

    // The clean-up runs where the script was cut off, locals and all: what it
    // reads must be a name no function takes for its own.
    void theCleanUpsVariablesAreNoFunctionsOwn() {
        const QByteArray script = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-lock");
        const int from = script.indexOf("\nfinish() {"), to = script.indexOf("\n}\n", from);
        QVERIFY(from > 0 && to > from);
        const QString finish = QString::fromUtf8(script.mid(from, to - from));
        QStringList read;
        for (auto it = QRegularExpression("\\$\\{?!?#?([a-z_]+)").globalMatch(finish); it.hasNext();) {
            const QString name = it.next().captured(1);
            if (name != "i" && name != "status") // its own
                read << name;
        }
        QVERIFY(read.size() > 1);
        for (const QByteArray &line : script.split('\n')) {
            if (!line.trimmed().startsWith("local "))
                continue;
            for (const QString &name : std::as_const(read))
                QVERIFY2(!QString::fromUtf8(line).contains(QRegularExpression("\\s" + name + "(=|\\s|$)")),
                         line.constData());
        }
    }

    // The unit's own word on it: its stop is over before the new one starts.
    void theNewUnitAndTheOldOneNeverRunTogether() {
        const QByteArray unit = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-torrent-engine@.service");
        QVERIFY(lines(unit, "Conflicts=").contains("Conflicts=echo-torrent-engine.service"));
        QVERIFY(lines(unit, "After=").contains("After=echo-torrent-engine.service"));
    }

    // Whoever runs setup is told when it stops another user's engine.
    void anotherUsersOlderEngineIsNamed_data() {
        QTest::addColumn<QByteArray>("owner");
        QTest::addColumn<bool>("running");
        QTest::addColumn<bool>("told");
        QTest::newRow("another's, running") << QByteArray("alice") << true << true;
        QTest::newRow("another's, stopped") << QByteArray("alice") << false << false;
        QTest::newRow("your own") << QByteArray("u") << true << false;
    }
    void anotherUsersOlderEngineIsNamed() {
        QFETCH(QByteArray, owner);
        QFETCH(bool, running);
        QFETCH(bool, told);
        Machine m;
        oldEcho(m, owner);
        if (!running)
            put(m.state + "/old", "inactive\n");
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(ran.error.contains("alice's older Echo engine was stopped. Their torrents and settings are kept"), told);
    }

    // An engine unit that isn't as it was installed could still be started.
    void aChangedOlderEngineUnitIsNotTakenOver() {
        Machine m;
        oldEcho(m);
        put(m.root + "/" + kOldFiles[0], "# the admin's own\n");
        const auto before = m.tree();
        const auto ran = m.setup();
        QVERIFY(ran.code != 0);
        QVERIFY2(ran.error.contains("echo-torrent-engine.service isn't as"), qPrintable(ran.error));
        QCOMPARE(m.tree(), before);
        QCOMPARE(get(m.state + "/old").trimmed(), QByteArray("active"));
    }

    void changedAndUnknownFilesAreLeftAndNamed() {
        Machine m;
        oldEcho(m);
        const QString etc = m.root + "/etc/";
        put(etc + "NetworkManager/dispatcher.d/90-echo-torrent-engine", "# mine\n");
        put(etc + "echo-torrent/before.abc123/0", "kept by a cut-off install\n");
        put(etc + "systemd/system/echo-torrent-engine.service.d/mine.conf", "[Service]\n");
        // A link where a file was: neither followed nor removed.
        const QString rules = etc + "polkit-1/rules.d/49-echo-torrent-engine.rules";
        const QString elsewhere = m.dir.filePath("elsewhere");
        put(elsewhere, get(rules));
        QVERIFY(QFile::remove(rules));
        QVERIFY(QFile::link(elsewhere, rules));
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        for (const char *kept : {"90-echo-torrent-engine", "49-echo-torrent-engine.rules", "before.abc123",
                                 "echo-torrent-engine.service.d"})
            QVERIFY2(ran.error.contains(kept), qPrintable(ran.error));
        QCOMPARE(get(etc + "NetworkManager/dispatcher.d/90-echo-torrent-engine"), QByteArray("# mine\n"));
        QVERIFY(QFileInfo(rules).isSymLink());
        QVERIFY(there(elsewhere));
        QVERIFY(there(etc + "echo-torrent/before.abc123/0"));
        QVERIFY(there(etc + "systemd/system/echo-torrent-engine.service.d/mine.conf"));
        // Their records stay beside them.
        QVERIFY(there(etc + "echo-torrent/installed/90-echo-torrent-engine"));
        QVERIFY(!there(etc + "echo-torrent/installed/engine-lock"));
        QVERIFY(!there(m.root + "/usr/lib/echo-torrent/engine-lock"));
    }

    // Where the record is gone, the very bytes 0.1.3 shipped are known.
    void whatShippedIsKnownWithoutARecord() {
        Machine m;
        oldEcho(m);
        const QStringList shipped = {"echo-torrent-engine-lock.service.in", "engine-lock", "90-echo-torrent-engine"};
        for (int i = 0; i < shipped.size(); ++i) {
            QProcess git;
            git.setWorkingDirectory(ECHO_APP_SOURCE_DIR);
            git.start("git", {"show", "v0.1.3:share/system/" + shipped[i]});
            if (!git.waitForFinished() || git.exitCode() != 0)
                QSKIP("no v0.1.3 tag here");
            put(m.root + "/" + kOldFiles[i + 1], git.readAllStandardOutput());
            QVERIFY(QFile::remove(m.root + "/" + recordOf(kOldFiles[i + 1])));
        }
        const auto ran = m.setup();
        QVERIFY2(ran.code == 0, qPrintable(ran.error));
        QCOMPARE(oldLeft(m), QStringList());
    }

    // Transmission runs a script of anyone's choosing that reaches its socket.
    void theEngineRunsNothingButEcho() {
        const QByteArray unit = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-torrent-engine@.service");
        QCOMPARE(lines(unit, "NoExecPaths="),
                 (QByteArrayList{"NoExecPaths=/", "NoExecPaths=-/usr/lib/initcpio -/usr/lib/systemd",
                                 "NoExecPaths=-/dev/shm -/dev/hugepages"}));
        QCOMPARE(lines(unit, "ExecPaths="), QByteArrayList{"ExecPaths=/usr/bin/echo-torrent /usr/lib"});
        // Whatever the unit itself runs under this is one of those.
        for (const QByteArray &line : lines(unit, "Exec"))
            if (line.startsWith("ExecStart") && !line.contains("=+"))
                QVERIFY2(line.contains("=/usr/bin/echo-torrent "), line.constData());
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

    // (That users are dispatched in parallel is tested by what happens, above.)
    void watchUsesMonotonicClock() {
        const QByteArray script = get(QString(ECHO_APP_SOURCE_DIR) + "/share/system/echo-lock");
        QVERIFY(script.contains("\nmono_now() {"));
        QVERIFY(script.contains("</proc/uptime"));
        QVERIFY(!script.contains("$SECONDS"));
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
        QVERIFY(unit.contains("\nTimeoutStopSec=60\n"));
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
