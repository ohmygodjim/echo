#include "cli.h"
#include "tunnelprobe.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTimer>
#include <QUrl>

#include "held.h"
#include "keeper.h"
#include "rpcoptions.h"
#include "session.h"

namespace {

// A magnet link as it is, or the absolute path of a .torrent; empty otherwise.
QString target(const QString &argument, const QString &directory) {
    if (argument.startsWith("magnet:", Qt::CaseInsensitive))
        return argument;
    const QString path = argument.startsWith("file:") ? QUrl(argument).toLocalFile() : argument;
    if (!path.endsWith(".torrent", Qt::CaseInsensitive))
        return {};
    return QDir::cleanPath(QDir(directory).absoluteFilePath(path));
}

Command invalid(const QString &error) {
    Command command;
    command.kind = Command::Invalid;
    command.error = error;
    return command;
}

} // namespace

QString usage() {
    return "echo-torrent [open] [MAGNET|FILE.torrent ...]   open the window, adding what is given\n"
           "echo-torrent status [--json]                    print the state as JSON\n"
           "echo-torrent pause HASH | resume HASH           pause or resume one torrent\n"
           "echo-torrent pause-all | resume-all             pause or resume everything\n"
           "echo-torrent eject                              pause what is on the drive and unmount it\n"
           "echo-torrent self-test                          from the engine's unit: is it really shut in?\n"
           "echo-torrent engine-check                       say whether the engine may be started\n"
           "echo-torrent prepare                            the helper its service runs\n"
           "echo-torrent update --check [--json]            look for newer versions\n"
           "echo-torrent --help | --version\n";
}

Command parseCommandLine(const QStringList &arguments, const QString &directory) {
    Command command;
    if (arguments.isEmpty())
        return command;
    const QString first = arguments.first();
    QStringList rest = arguments.mid(1);

    if (first == "--help" || first == "-h" || first == "help")
        command.kind = Command::Help;
    else if (first == "--version" || first == "-v")
        command.kind = Command::Version;
    else if (first == "status") {
        command.kind = Command::Status;
        rest.removeAll("--json");
    } else if (first == "pause" || first == "resume") {
        command.kind = first == "pause" ? Command::Pause : Command::Resume;
        if (rest.size() != 1)
            return invalid(first + " takes one torrent hash");
        command.hash = rest.takeFirst().toLower();
    } else if (first == "engine-check")
        command.kind = Command::EngineCheck;
    else if (first == "self-test")
        command.kind = Command::SelfTest;
    else if (first == "prepare")
        command.kind = Command::Prepare;
    else if (first == "pause-all")
        command.kind = Command::PauseAll;
    else if (first == "resume-all")
        command.kind = Command::ResumeAll;
    else if (first == "eject" || first == "release-drive")
        command.kind = Command::Eject;
    else {
        if (first == "open")
            rest = arguments.mid(1);
        else
            rest = arguments;
        for (const QString &argument : std::as_const(rest)) {
            const QString found = target(argument, directory);
            if (found.isEmpty())
                return invalid("Not a command, magnet link or .torrent file: " + argument);
            command.targets << found;
        }
        return command;
    }
    if (!rest.isEmpty())
        return invalid("Unexpected argument: " + rest.first());
    return command;
}

QJsonObject statusJson(const Session &session) {
    QJsonArray torrents;
    int active = 0;
    for (int i = 0; i < session.torrents.count(); ++i) {
        const QVariantMap &t = session.torrents.row(i);
        const QString state = t.value("state").toString();
        const qint64 down = t.value("downRate").toLongLong(), up = t.value("upRate").toLongLong();
        if (TorrentFilter::isActive(state, down, up))
            ++active;
        torrents << QJsonObject{{"hash", t.value("hash").toString()},
                                {"name", t.value("name").toString()},
                                {"state", state},
                                {"progress", t.value("progress").toDouble()},
                                {"down", down},
                                {"up", up},
                                {"eta", t.value("eta").toLongLong()},
                                {"pending", t.value("pending").toBool()},
                                {"preparedBytes", t.value("preparedBytes").toLongLong()},
                                {"prepareTotal", t.value("prepareTotal").toLongLong()},
                                {"prepareRate", t.value("prepareRate").toLongLong()},
                                {"prepareEta", t.value("prepareEta").toLongLong()},
                                {"prepareAhead", t.value("prepareAhead").toInt()},
                                {"error", t.value("errorText").toString()}};
    }
    // Running but not proven protected is blocked.
    const bool running = session.engine.state() != Engine::Stopped && session.engine.state() != Engine::Error;
    const bool blocked = running && session.vpn.lockState() != "on";
    return {{"engine", Engine::stateName(session.engine.state())},
            {"engineText", session.engine.stateText()},
            {"vpn", QJsonObject{{"connected", session.vpn.connected()},
                                {"locked", session.vpn.locked()},
                                {"exposed", session.vpn.exposed()},
                                {"blocked", blocked},
                                {"location", session.vpn.location()},
                                {"statusText", session.vpn.statusText()},
                                {"lockState", session.vpn.lockState()},
                                {"configured", session.vpn.configured()},
                                {"provider", session.vpn.providerName()},
                                {"interface", session.vpn.interfaceName()},
                                {"pendingApply", session.vpn.pendingApply()}}},

            {"driveMounted", session.engine.driveMounted()},
            {"driveName", session.engine.driveName()},
            {"driveRemovable", session.engine.driveRemovable()},
            {"ejecting", session.engine.ejecting()},
            {"down", session.engine.downRate()},
            {"up", session.engine.upRate()},
            {"active", active},
            {"torrents", torrents}};
}

int runCommand(const Command &command, Session &session, QTextStream &out, QTextStream &err, int timeoutMs) {
    if (command.kind == Command::Help) {
        out << usage() << Qt::flush;
        return 0;
    }
    if (command.kind == Command::Version) {
        out << "echo-torrent " << QCoreApplication::applicationVersion() << Qt::endl;
        return 0;
    }
    // The engine's unit runs this inside its restrictions, before any other
    // layer of the lock is loaded.
    if (command.kind == Command::SelfTest) {
        if (TunnelProbe::restrictionHolds())
            return 0;
        err << "The engine isn't restricted to the VPN's interface, so it wasn't started" << Qt::endl;
        return 1;
    }
    // The engine's unit runs this before it starts the daemon.
    if (command.kind == Command::EngineCheck) {
        RpcOptions options = RpcOptions::fromEnvironment(true);
        // Only without a unit to run for: the unit itself never skips this.
        const QString runtime = qEnvironmentVariable("RUNTIME_DIRECTORY").section(':', 0, 0);
        options.settingsWillBeRepaired = runtime.isEmpty() && qEnvironmentVariableIsSet("ECHO_APP_TRIAL");
        // Run by the unit, before any daemon: unsafe settings are set right, or
        // an engine started at boot would stay down for good. By hand, only told.
        QString kept;
        if (!runtime.isEmpty() && !options.configBroken && repairEngineSettings(options, &kept) && !kept.isEmpty())
            err << "Unsafe engine settings were set right. The old file was kept as " << kept << Qt::endl;
        const QString problem = engineStartProblem(options);
        if (!problem.isEmpty()) {
            err << problem << Qt::endl;
            return 1;
        }
        // Before the daemon: nothing on a drive that isn't there may start.
        if (!runtime.isEmpty() && !Held::hold(options)) {
            err << "Couldn't pause the torrents on a drive that isn't connected" << Qt::endl;
            return 1;
        }
        // Run by the unit itself, which says where its socket goes.
        if (!runtime.isEmpty() && !prepareRuntime(options, runtime)) {
            err << "Couldn't write to " << runtime << Qt::endl;
            return 1;
        }
        return 0;
    }
    if (command.kind == Command::Prepare) {
        Keeper keeper(RpcOptions::fromEnvironment(false));
        keeper.reload = [] { return RpcOptions::fromEnvironment(false); };
        // Another one already at it is as good as this one.
        return keeper.lock() ? keeper.run() : 0;
    }
    if (command.kind == Command::Invalid) {
        err << command.error << "\n" << usage() << Qt::flush;
        return 1;
    }

    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeout.start(timeoutMs);

    QObject::connect(session.backend(), &Backend::ready, &loop, &QEventLoop::quit);
    if (!session.isReady())
        session.start();
    // ready() may already have arrived, before there was a loop to quit.
    if (!session.isReady())
        loop.exec();
    if (!session.isReady()) {
        err << Engine::tr("The engine didn't answer") << Qt::endl;
        return 1;
    }

    if (command.kind == Command::Status) {
        out << QJsonDocument(statusJson(session)).toJson(QJsonDocument::Compact) << Qt::endl;
        return 0;
    }

    // Without an answer there is no list to find a torrent in.
    if ((command.kind == Command::Pause || command.kind == Command::Resume) && session.torrents.count() == 0
        && session.engine.state() != Engine::Ready) {
        err << session.engine.stateText() << Qt::endl;
        return 1;
    }

    bool finished = false, ok = false;
    QString message;
    QObject::connect(&session.engine, &Engine::actionFinished, &loop,
                     [&](const QString &, bool success, const QString &text) {
                         finished = true;
                         ok = success;
                         message = text;
                         loop.quit();
                     });
    switch (command.kind) {
    case Command::Pause: session.torrents.pause(command.hash); break;
    case Command::Resume: session.torrents.resume(command.hash); break;
    case Command::PauseAll: session.engine.pauseAll(); break;
    case Command::ResumeAll: session.engine.resumeAll(); break;
    case Command::Eject: session.engine.eject(); break;
    default: return 1;
    }
    if (!finished) {
        // An eject may have the engine to restart and a slow drive to flush.
        timeout.start(command.kind == Command::Eject ? std::max(timeoutMs, 200000) : timeoutMs);
        loop.exec();
    }
    if (!finished)
        message = Engine::tr("The engine didn't answer");
    (ok ? out : err) << message << Qt::endl;
    return ok ? 0 : 1;
}
