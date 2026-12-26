#include "rpcoptions.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

#include "drive.h"
#include "health.h"
#include "probe.h"
#include "safefile.h"

namespace {

class StartCheck {
    Q_DECLARE_TR_FUNCTIONS(StartCheck)

public:
    static QString problem(const RpcOptions &options) {
        if (options.configBroken)
            return tr("Echo's settings file can't be read: %1").arg(options.configDir + "/echo-torrent.json");
        if (const QString setting = unsafeEngineSetting(options);
            !setting.isEmpty() && !options.settingsWillBeRepaired)
            return tr("The engine's settings don't tie it safely to the VPN (%1), so it wasn't started. "
                      "Start Engine in Echo sets them right").arg(setting);
        // Before looking: what it isn't let into, it doesn't see at all.
        if (!options.engineAllowed(options.downloadDir))
            return shut(options.downloadDir);
        // A drive that is away doesn't keep the engine down: engine-check pauses
        // what was on it (held.h).
        const bool away = !options.downloadMount.isEmpty() && !Drive::at(options.downloadMount).present;
        if (!away && !QFileInfo(options.downloadDir).isDir())
            return tr("The download folder is missing: %1").arg(options.downloadDir);
        return engine(options);
    }

    static QString engine(const RpcOptions &options) {
        if (options.engineBinary.isEmpty())
            return {};
        const EngineHealth::Result health = EngineHealth::check(options.engineBinary);
        switch (health.state) {
        case EngineHealth::State::Ok:
            break;
        case EngineHealth::State::Missing:
            return tr("Echo's engine isn't installed. Build and install Echo again");
        case EngineHealth::State::NeedsRebuild:
            return tr("The engine needs rebuilding: a system upgrade removed %1. Build and install Echo again")
                .arg(health.detail);
        case EngineHealth::State::Broken:
            return tr("The engine doesn't run: %1").arg(health.detail);
        }
        return {};
    }

    static QString shut(const QString &folder) {
        return tr("Echo's engine isn't allowed into %1. Run echo-torrent update --finish to let it in").arg(folder);
    }
};

bool within(const QString &folder, const QString &root) {
    return !root.isEmpty() && (folder == root || folder.startsWith(root + "/"));
}

} // namespace

bool RpcOptions::engineAllowed(const QString &folder) const {
    QFile file(allowedFile);
    if (allowedFile.isEmpty() || !file.open(QIODevice::ReadOnly))
        return true;
    const QJsonArray writable = QJsonDocument::fromJson(file.read(1 << 20)).object().value("writable").toArray();
    for (const QJsonValue &root : writable)
        if (within(QDir::cleanPath(folder), root.toString()))
            return true;
    return false;
}

QString RpcOptions::notAllowed(const QString &folder) const {
    return engineAllowed(folder) ? QString() : StartCheck::shut(folder);
}

bool RpcOptions::foldersShut() const {
    return !configBroken && !(engineAllowed(downloadDir) && engineAllowed(moviesDir));
}

QStringList RpcOptions::ownRoots() const {
    QStringList all;
    for (const QString &root : {downloadMount, moviesMount, downloadDir, moviesDir, stagingDir()})
        if (!root.isEmpty())
            all << QDir::cleanPath(root);
    all.removeDuplicates();
    QStringList roots;
    for (const QString &root : std::as_const(all))
        if (std::none_of(all.cbegin(), all.cend(),
                         [&root](const QString &other) { return root.startsWith(other + "/"); }))
            roots << root;
    return roots;
}

bool RpcOptions::ownFolder(const QString &folder) const {
    if (!QDir::isAbsolutePath(folder))
        return false;
    // Where it really leads, as far as it is there.
    const auto real = [](const QString &path) {
        const QString found = QFileInfo(path).canonicalFilePath();
        return found.isEmpty() ? QDir::cleanPath(path) : found;
    };
    const QString wanted = real(folder);
    for (const QString &root : ownRoots())
        if (within(wanted, real(root)))
            return true;
    return false;
}

QString engineStartProblem(const RpcOptions &options) {
    return StartCheck::problem(options);
}

QString engineRestartProblem(RpcOptions options) {
    options.settingsWillBeRepaired = !options.unit.isEmpty();
    return engineStartProblem(options);
}

RpcOptions RpcOptions::fromEnvironment(bool commandLine) {
    RpcOptions o;
    o.commandLine = commandLine;
    const QString override = qEnvironmentVariable("ECHO_APP_CONFIG_DIR");
    o.configDir = override.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/echo-torrent"
        : QDir::cleanPath(QDir().absoluteFilePath(override));
    o.engineDir = o.configDir + "/engine";

    QJsonObject config;
    QFile file(o.configDir + "/echo-torrent.json");
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonDocument document = QJsonDocument::fromJson(file.read(1 << 20));
        config = document.object();
        o.configBroken = !document.isObject();
    } else {
        o.configBroken = file.exists();
    }
    for (const char *key : {"downloadDir", "moviesDir", "mount"}) {
        const QJsonValue value = config.value(key);
        const QString text = value.toString();
        // An empty mount says there is none to wait for.
        if (!value.isUndefined()
            && !(value.isString() && (QDir::isAbsolutePath(text) || (text.isEmpty() && qstrcmp(key, "mount") == 0))))
            o.configBroken = true;
    }
    const auto folder = [&config](const char *key, const QString &fallback) {
        const QString value = config.value(key).toString();
        return QDir::isAbsolutePath(value) ? QDir::cleanPath(value) : fallback;
    };
    o.downloadDir = folder("downloadDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    const QString mount = config.value("mount").toString();
    o.downloadMount = !config.contains("mount") ? Probe::requiredMount(o.downloadDir)
        : mount.isEmpty()                       ? QString()
                                                : QDir::cleanPath(mount);
    // A film library beside the downloads on a drive, else the videos folder.
    o.moviesDir = folder("moviesDir", o.downloadMount.isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + "/Movies"
                             : o.downloadMount + "/Movies");
    o.moviesMount = Probe::requiredMount(o.moviesDir);
    if (o.moviesMount.isEmpty() && o.moviesDir.startsWith(o.downloadMount + "/"))
        o.moviesMount = o.downloadMount;

    // Not asked of Qt: the engine's unit has no such folder, and Qt would make one.
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR", "/run/user/" + QString::number(::getuid()));
    const QString self = QCoreApplication::applicationFilePath();
    o.engineBinary = EngineHealth::binary();
    if (o.engineBinary.isEmpty()) // where it should be, so the check can say it isn't
        o.engineBinary = QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../lib/echo-torrent/echo-torrent-engine");
    if (override.isEmpty()) {
        o.socketPath = "/run/echo-torrent-engine/rpc.sock"; // the unit's RuntimeDirectory
        o.allowedFile = "/etc/echo-torrent/folders.json";
        o.progressFile = runtime + "/echo-torrent/prepare.json";
        o.unit = "echo-torrent-engine.service";
        o.lockStopped = "/run/echo-torrent-lock/" + o.unit + "/stopped";
        o.keeperStays = true;
        // Never a password dialog: the polkit rule allows it or it fails.
        o.startCommand = {"systemctl", "--no-ask-password", "start", o.unit};
        o.restartCommand = {"systemctl", "--no-ask-password", "restart", o.unit};
        o.keeperCommand = {"systemctl", "--user", "start", "--no-block", "echo-torrent-prepare.service"};
        o.keeperFallback = {"systemd-run", "--user", "--quiet", "--collect", "--unit=echo-torrent-prepare",
                            "--property=Restart=on-failure", self, "prepare"};
    } else {
        // No unit serves a moved directory: daemon and helper start directly.
        o.socketPath = o.configDir + "/rpc.sock";
        o.progressFile = o.configDir + "/prepare-progress.json";
        o.startCommand = {o.engineBinary, "-g", o.engineDir, "--no-portmap"};
        o.keeperCommand = {self, "prepare"};
        // For a test's engine in a unit of its own.
        o.restartCommand = qEnvironmentVariable("ECHO_APP_ENGINE_RESTART").split(' ', Qt::SkipEmptyParts);
    }
    // Yours to set, in the file the engine can't write: a program by its full
    // path and its arguments, run as they are, without a shell.
    for (const QJsonValue &value : config.value("vpnConnectCommand").toArray()) {
        if (!value.isString()) {
            o.vpnConnectCommand.clear();
            break;
        }
        o.vpnConnectCommand << value.toString();
    }
    if (!QDir::isAbsolutePath(o.vpnConnectCommand.value(0)))
        o.vpnConnectCommand.clear();
    const QString state = config.value("vpnStateFile").toString();
    if (QDir::isAbsolutePath(state))
        o.vpnStateFile = state;

    if (commandLine) {
        o.silentAfterMs = 1500;
        o.requestTimeoutMs = 8000;
        o.actionTimeoutMs = 6000;
    }
    return o;
}

namespace {

// settings.json is in the engine's folder, which the engine can write: it is
// read and written only as safefile.h says, by a handle on that folder, whose
// parent the engine can't write.
const QByteArray kSettings = "settings.json";

// One byte past what is accepted, so that too much is told from enough.
bool readSettings(const RpcOptions &options, QByteArray *data) {
    return SafeFile::read(SafeFile::openOwn(options.engineDir), kSettings, (1 << 20) + 1, data);
}

} // namespace

QString engineSocket(const RpcOptions &options) {
    QByteArray data;
    if (!readSettings(options, &data))
        return options.socketPath;
    const QJsonObject settings = QJsonDocument::fromJson(data).object();
    // With both spellings the daemon takes this one.
    QString address = settings.value("rpc_bind_address").toString();
    if (address.isEmpty())
        address = settings.value("rpc-bind-address").toString();
    // Only a socket: a TCP address is not something Echo set up.
    if (!address.startsWith("unix:"))
        return QString();
    // The engine writes this file, so it doesn't choose where an installed
    // Echo connects: the unit's socket is the only one.
    return options.unit.isEmpty() ? address.mid(5) : options.socketPath;
}

bool createEngineSettings(const RpcOptions &options, const QString &downloadDir) {
    // Only Echo's own directories are created, and only the user may look in.
    if (!QDir().mkpath(options.engineDir))
        return false;
    const SafeFile::Folder folder = SafeFile::openOwn(options.engineDir);
    if (!folder || !SafeFile::clear(folder, kSettings))
        return false;
    // Shown to the engine only if it is there when the engine starts.
    QDir().mkpath(options.stagingDir());
    if (SafeFile::kind(folder, kSettings) == SafeFile::Regular)
        return true;
    ::fchmod(folder.fd(), 0700);
    return SafeFile::replace(folder, kSettings,
                             QJsonDocument(EnginePolicy::initialSettings(options.socketPath, downloadDir,
                                                                         options.bindV4, options.bindV6,
                                                                         options.peerPort)).toJson());
}

QString unsafeEngineSetting(const RpcOptions &options) {
    QByteArray data;
    if (!readSettings(options, &data))
        return "settings.json";
    return EnginePolicy::unsafeSetting(data, options.bindV4, options.bindV6);
}

bool engineSettingsTied(const RpcOptions &options) {
    return unsafeEngineSetting(options).isEmpty();
}

bool repairEngineSettings(const RpcOptions &options, QString *keptAs) {
    const SafeFile::Folder folder = SafeFile::openOwn(options.engineDir);
    struct stat info {};
    // No folder or no settings yet: that is createEngineSettings' business.
    if (!folder)
        return ::lstat(QFile::encodeName(options.engineDir).constData(), &info) != 0 && errno == ENOENT;
    if (SafeFile::kind(folder, kSettings) == SafeFile::Missing || engineSettingsTied(options))
        return true;
    // Anything but a plain file is removed, and nothing of it kept: a link's
    // target is none of the engine's business.
    if (!SafeFile::clear(folder, kSettings))
        return false;
    const QByteArray stamped = kSettings + ".before-repair-"
        + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz").toLatin1();
    // Two repairs can land in one millisecond, and nothing kept is written over.
    QByteArray kept = stamped;
    for (int again = 2; again < 1000 && SafeFile::kind(folder, kept) != SafeFile::Missing; ++again)
        kept = stamped + '-' + QByteArray::number(again);
    QByteArray had;
    bool copied = false;
    if (SafeFile::read(folder, kSettings, (1 << 20) + 1, &had)) {
        if (!SafeFile::create(folder, kept, had))
            return false;
        copied = true;
    } else if (SafeFile::kind(folder, kSettings) == SafeFile::Regular) { // unreadable
        had.clear();
        if (!SafeFile::renameNew(folder, kSettings, kept))
            return false;
        copied = true;
    }
    if (!SafeFile::replace(folder, kSettings,
                           EnginePolicy::repairedSettings(had, options.socketPath, options.downloadDir,
                                                          options.bindV4, options.bindV6, options.peerPort)))
        return false;
    if (keptAs && copied)
        *keptAs = options.engineDir + "/" + QString::fromLatin1(kept);
    return true;
}

bool RpcOptions::needsFill(const QString &folder) const {
    if (lacksSparse)
        return lacksSparse(folder);
    const QString real = QFileInfo(folder).canonicalFilePath();
    return Drive::typeLacksSparse(Drive::at(Drive::mountOf(real.isEmpty() ? folder : real)).type);
}

bool engineMayStart(const RpcOptions &options, qint64 pid, const QJsonObject &session) {
    if (pid <= 0 || session.value("lpd_enabled").toBool(true) || session.value("port_forwarding_enabled").toBool(true))
        return false;
    const int port = session.value("peer_port").toInt();
    const Probe::Sockets sockets = options.probeSockets
        ? options.probeSockets(pid, port)
        : Probe::sockets(pid, port, options.bindV4, options.bindV6);
    // With the VPN off there is no socket on it to judge by; the settings and
    // the absence of any other socket have to do.
    return sockets.tie == Probe::Tie::Tied
        || (sockets.tie == Probe::Tie::Unknown && sockets.read && engineSettingsTied(options));
}

bool prepareRuntime(const RpcOptions &options, const QString &directory) {
    QByteArray data;
    if (!readSettings(options, &data))
        return false;
    QJsonObject settings = QJsonDocument::fromJson(data).object();
    // Written by an earlier version, for the user's runtime directory, which the
    // unit doesn't have. Only that one key is changed.
    const QString wanted = "unix:" + directory + "/rpc.sock";
    const QString key = settings.contains("rpc_bind_address") ? "rpc_bind_address" : "rpc-bind-address";
    if (!settings.isEmpty() && settings.value(key).toString().startsWith("unix:") && settings.value(key) != wanted) {
        settings.insert(key, wanted);
        if (!SafeFile::replace(SafeFile::openOwn(options.engineDir), kSettings, QJsonDocument(settings).toJson()))
            return false;
    }
    return SafeFile::replace(SafeFile::openOwn(directory), "vpn-ifindex",
                             QByteArray::number(QNetworkInterface::interfaceIndexFromName(options.vpnInterface)));
}

bool vpnRecreated(const RpcOptions &options) {
    const int now = QNetworkInterface::interfaceIndexFromName(options.vpnInterface);
    QByteArray data;
    return now > 0 && SafeFile::read(QFileInfo(engineSocket(options)).path() + "/vpn-ifindex", 32, &data)
        && data.trimmed().toInt() != now;
}
