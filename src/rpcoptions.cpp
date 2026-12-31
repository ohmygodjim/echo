#include "rpcoptions.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QStandardPaths>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

#include "appnames.h"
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
        return tr("Echo's engine isn't allowed into %1. Click \"Allow folders\" in Echo to let it in").arg(folder);
    }
};

bool within(const QString &folder, const QString &root) {
    return !root.isEmpty() && (folder == root || folder.startsWith(root + "/"));
}

} // namespace

RootSide::TunnelRecord RpcOptions::readRecord() const {
    if (tunnelRecord.isEmpty())
        return {};
    return RootSide::readTunnelRecord(RootSide::readRecordFile(tunnelRecord, recordOwner));
}

// 1.0's names for this user, unless a 0.1 install is here: then only the helper,
// which setup takes over from it with.
void RpcOptions::useRootSide(const QString &user, uid_t uid) {
    tunnelRecord = QString("%1/%2/tunnel.json").arg(AppNames::kTunnelRecordDir, user);
    lockCommand = {"pkexec", AppNames::kLockHelper};
    if (legacy)
        return;
    const QString own = QString("%1/%2/").arg(AppNames::kSystemConfigDir, user);
    approvalsFile = own + "vpn.json";
    allowedFile = own + "folders.json";
    foldersBound = true;
    unit = QString("echo-torrent-engine@%1.service").arg(user);
    useUnit = QString("echo-torrent-use@%1:").arg(user);
    socketPath = QString("/run/echo-torrent-engine/%1/rpc.sock").arg(user);
    startCommand = {"systemctl", "--no-ask-password", "start", unit};
    restartCommand = {"systemctl", "--no-ask-password", "restart", unit};
    // Two users' engines on one tunnel address need a port each.
    peerPort = EnginePolicy::kPeerPort + int(uid % 100);
    // Nothing until the record says which tunnel, never a compiled-in one.
    vpnInterface.clear();
    bindV4 = EnginePolicy::kNoAddress;
}

void RpcOptions::useLock(const RootSide::TunnelRecord &record) {
    if (!record.valid)
        return;
    vpnInterface = record.interface;
    bindV4 = record.v4.isEmpty() ? QString(EnginePolicy::kNoAddress) : record.v4;
}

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

QString RpcOptions::backupBrokenConfig(const QString &configDir) {
    const QString source = configDir + "/echo-torrent.json";
    if (!QFile::exists(source))
        return {};
    for (int n = 0; n < 1000; ++n) {
        const QString name = n == 0 ? QStringLiteral("echo-torrent.json.broken")
                                    : QStringLiteral("echo-torrent.json.broken.%1").arg(n);
        const QString target = configDir + '/' + name;
        if (QFile::exists(target))
            continue;
        // A copy, never a move: the file stays for every later look at it, and
        // there is no moment without one.
        if (QFile::copy(source, target))
            return name;
        return {};
    }
    return {};
}

void RpcOptions::readConfig() {
    QJsonObject config;
    configBroken = false;
    configBackupName.clear();
    QFile file(configDir + "/echo-torrent.json");
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonDocument document = QJsonDocument::fromJson(file.read(1 << 20));
        config = document.object();
        configBroken = !document.isObject();
    } else {
        configBroken = file.exists();
    }
    for (const char *key : {"downloadDir", "moviesDir", "mount"}) {
        const QJsonValue value = config.value(key);
        const QString text = value.toString();
        // An empty mount says there is none to wait for.
        if (!value.isUndefined()
            && !(value.isString() && (QDir::isAbsolutePath(text) || (text.isEmpty() && qstrcmp(key, "mount") == 0))))
            configBroken = true;
    }
    const auto folder = [&config](const char *key, const QString &fallback) {
        const QString value = config.value(key).toString();
        return QDir::isAbsolutePath(value) ? QDir::cleanPath(value) : fallback;
    };
    downloadDir = folder("downloadDir", QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    const QString mount = config.value("mount").toString();
    downloadMount = !config.contains("mount") ? Probe::requiredMount(downloadDir)
        : mount.isEmpty()                       ? QString()
                                                : QDir::cleanPath(mount);
    // A film library beside the downloads on a drive, else the videos folder.
    moviesDir = folder("moviesDir", downloadMount.isEmpty()
                             ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) + "/Movies"
                             : downloadMount + "/Movies");
    moviesMount = Probe::requiredMount(moviesDir);
    if (moviesMount.isEmpty() && moviesDir.startsWith(downloadMount + "/"))
        moviesMount = downloadMount;
    setupUnfinished = !configBroken && config.value("setupUnfinished").toBool();
    if (configBroken) {
        filmsEnabled = false;
        filmsOff = true;
        return;
    }
    // A 0.1 install has no switch and always had films. Off only where the
    // settings say so in as many words: then nothing is renamed or moved.
    const QJsonValue films = config.value("filmsEnabled");
    filmsEnabled = films.toBool(legacy);
    filmsOff = films.isBool() && !films.toBool();
}

RpcOptions RpcOptions::fromEnvironment(bool commandLine) {
    RpcOptions o;
    o.commandLine = commandLine;
    const QString override = qEnvironmentVariable("ECHO_APP_CONFIG_DIR");
    o.configDir = override.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/echo-torrent"
        : QDir::cleanPath(QDir().absoluteFilePath(override));
    o.engineDir = o.configDir + "/engine";
    o.legacy = override.isEmpty() && QFile::exists(AppNames::kOldEngineUnitFile);
    o.readConfig();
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
    QJsonObject config;
    if (QFile file(o.configDir + "/echo-torrent.json"); file.open(QIODevice::ReadOnly))
        config = QJsonDocument::fromJson(file.read(1 << 20)).object();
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

    // A moved directory (a test, or the updater's trial) has no unit, so no lock.
    if (const passwd *user = override.isEmpty() ? ::getpwuid(::getuid()) : nullptr)
        o.useRootSide(QString::fromLocal8Bit(user->pw_name), user->pw_uid);
    o.watchUnit = AppNames::kWatchUnit;
    o.useLock(o.readRecord());
    o.reload = [commandLine] { return fromEnvironment(commandLine); };

    if (commandLine) {
        o.silentAfterMs
 = 1500;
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
    // A tunnel's address changes with the server. Where only that differs, it
    // is written in place, with nothing kept beside it.
    if (QByteArray now; SafeFile::read(folder, kSettings, (1 << 20) + 1, &now)) {
        QJsonObject settings = QJsonDocument::fromJson(now).object();
        const QString key = settings.contains("bind_address_ipv4") ? "bind_address_ipv4" : "bind-address-ipv4";
        const QHostAddress before(settings.value(key).toString());
        if (before.protocol() == QAbstractSocket::IPv4Protocol && !before.isLoopback()
            && before != QHostAddress(QHostAddress::AnyIPv4)
            && EnginePolicy::unsafeSetting(now, before.toString(), options.bindV6).isEmpty()) {
            settings.insert(key, options.bindV4);
            return SafeFile::replace(folder, kSettings, QJsonDocument(settings).toJson());
        }
    }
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

bool engineMayStart(const RpcOptions &given, qint64 pid, const QJsonObject &session) {
    // The record as it is now: the helper's options are older than a lock
    // changed since.
    RpcOptions options = given;
    options.useLock(options.readRecord());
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
