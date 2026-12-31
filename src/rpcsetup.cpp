// RpcBackend's setup, folders and changes of VPN. What the system must change
// goes to the root helper (share/system/echo-lock), which checks everything
// again; here nothing is written, and nothing kept, until it has succeeded.

#include "rpcbackend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>

#include "portalfilepicker.h"

namespace {

QJsonArray approvals(const RpcOptions &options) {
    QFile file(options.approvalsFile);
    if (options.approvalsFile.isEmpty() || !file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.read(1 << 20)).object().value("approved").toArray();
}

// The helper's last word on why, fit to show.
QString lastLine(const QByteArray &output) {
    QString line = RpcBackend::plain(QString::fromUtf8(output.trimmed().split('\n').constLast()));
    if (line.startsWith("echo-lock: "))
        line = line.mid(11);
    return line;
}

} // namespace

QString RpcBackend::identityNote() const {
    if (m_lock.identity != "unchecked")
        return {};
    return " " + tr("Echo can only check this VPN by its name and kind");
}

QStringList RpcBackend::approvedInterfaces() const {
    QStringList names;
    for (const QJsonValue &value : approvals(m_options))
        names << value.toObject().value("name").toString();
    return names;
}

QString RpcBackend::approvedId(const QString &interface) const {
    for (const QJsonValue &value : approvals(m_options))
        if (value.toObject().value("name").toString() == interface)
            return value.toObject().value("id").toString();
    return {};
}

// Not with a damaged settings file: what it would carry over isn't known.
bool RpcBackend::lockUpdate() const {
    return m_options.legacy && !m_options.configBroken && !m_options.lockCommand.isEmpty()
        && QFileInfo::exists(m_options.lockCommand.last());
}

bool RpcBackend::needsSetup() const {
    if (m_options.configBroken)
        return true;
    if (m_options.legacy)
        return false;
    // Cut off part way: offered again until it has succeeded, or an engine runs.
    if (m_options.setupUnfinished && m_pid <= 0)
        return true;
    if (!m_options.approvalsFile.isEmpty())
        return !QFile::exists(m_options.approvalsFile);
    return !m_lock.valid;
}

void RpcBackend::refuseSetup(const QString &why) {
    m_setupError = why;
    publishSetup();
}

RpcBackend::Folders RpcBackend::current() const {
    return {m_options.downloadDir, m_options.moviesDir, m_options.filmsEnabled};
}

QString RpcBackend::foldersProblem(const Folders &folders) const {
    if (!RootSide::validFolder(folders.downloads) || !QFileInfo(folders.downloads).isDir())
        return tr("Choose a folder for downloads that is there");
    if (folders.filmsOn && !RootSide::validFolder(folders.films))
        return tr("Choose a folder for films");
    return {};
}

bool RpcBackend::within(const Folders &folders) const {
    return m_options.engineAllowed(folders.downloads)
        && (!folders.filmsOn || m_options.engineAllowed(folders.films));
}

// Echo's own settings file. "setupUnfinished" stays in it from before the lock
// step until setup has succeeded, so that a window opened after a cut offers it.
bool RpcBackend::writeConfig(const Folders &folders, bool unfinished) {
    const QString path = m_options.configDir + "/echo-torrent.json";
    // The file as it is now, which may have been damaged, or put right, since it
    // was read.
    RpcOptions now = m_options;
    now.readConfig();
    QJsonObject config;
    if (QFile old(path); old.open(QIODevice::ReadOnly))
        config = QJsonDocument::fromJson(old.read(1 << 20)).object();
    if (now.configBroken) {
        if (RpcOptions::backupBrokenConfig(m_options.configDir).isEmpty())
            return false;
        // What is still good in it is kept. A bad folder that isn't set below
        // would leave it damaged.
        if (!QDir::isAbsolutePath(config.value("moviesDir").toString()))
            config.remove("moviesDir");
    }
    config.insert("downloadDir", folders.downloads);
    if (folders.filmsOn)
        config.insert("moviesDir", folders.films);
    config.insert("filmsEnabled", folders.filmsOn);
    if (unfinished)
        config.insert("setupUnfinished", true);
    else
        config.remove("setupUnfinished");
    if (folders.downloads != m_options.downloadDir)
        config.remove("mount"); // told by the folder again
    QDir().mkpath(m_options.configDir);
    QSaveFile file(path);
    const QByteArray json = QJsonDocument(config).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.commit();
}

// And an engine that reads them at its start.
bool RpcBackend::saveFolders(const Folders &folders) {
    if (!writeConfig(folders, false))
        return false;
    m_options.readConfig();
    if (!m_options.unit.isEmpty() && !m_options.keeperCommand.isEmpty() && m_options.keeperCommand.first() == "systemctl")
        QProcess::startDetached("systemctl", {"--user", "try-restart", "--no-block", "echo-torrent-prepare.service"});
    checkDrive([this] {
        publish();
        refresh();
    });
    return true;
}

void RpcBackend::choose(const Folders &folders) {
    if (m_applying)
        return;
    if (const QString problem = foldersProblem(folders); !problem.isEmpty())
        return refuseSetup(problem);
    m_setupError.clear();
    // Allowed already: it is only a setting. A wider choice waits for Allow.
    if (needsSetup() || !within(folders)) {
        m_pick = folders;
    } else if (saveFolders(folders)) {
        m_pick.reset();
        if (m_pid > 0 && !m_options.restartCommand.isEmpty())
            QProcess::startDetached(m_options.restartCommand.first(), m_options.restartCommand.mid(1));
    } else {
        m_setupError = tr("Couldn't save Echo's settings");
    }
    publishSetup();
}

void RpcBackend::setDownloadDir(const QString &path) {
    Folders folders = wanted();
    folders.downloads = QDir::cleanPath(path);
    choose(folders);
}

void RpcBackend::setFilmsEnabled(bool on) {
    Folders folders = wanted();
    folders.filmsOn = on;
    choose(folders);
}

void RpcBackend::setFilmsDir(const QString &path) {
    Folders folders = wanted();
    folders.films = QDir::cleanPath(path);
    choose(folders);
}

void RpcBackend::browse(bool films) {
    if (!m_picker) {
        m_picker = new PortalFilePicker(this);
        connect(m_picker, &FilePicker::folderSelected, this, [this](const QUrl &url) {
            if (!url.isLocalFile())
                return;
            if (m_pickingFilms)
                emit filmsDirChosen(url.toLocalFile());
            else
                emit downloadDirChosen(url.toLocalFile());
        });
        connect(m_picker, &FilePicker::failed, this,
                [this] { refuseSetup(tr("Couldn't open the folder chooser")); });
    }
    m_pickingFilms = films;
    m_picker->openFolder();
}

void RpcBackend::browseDownloadDir() {
    browse(false);
}

void RpcBackend::browseFilmsDir() {
    browse(true);
}

// One program with its arguments, no shell. pkexec answers 126 when the password
// dialog is dismissed and 127 when it couldn't ask.
void RpcBackend::runRoot(const QStringList &command, const QString &message,
                         std::function<void(bool, const QString &)> done) {
    m_applying = true;
    m_applyMessage = message;
    m_setupError.clear();
    publishSetup();
    publishVpn();
    auto *process = new QProcess(this);
    process->setStandardInputFile(QProcess::nullDevice());
    const auto finished = [this, process, done](bool ok, const QString &problem) {
        process->disconnect(this);
        process->deleteLater();
        m_applying = m_applyingLock = false;
        m_applyMessage.clear();
        done(ok, problem);
        publishSetup();
        publishVpn();
        refresh();
    };
    connect(process, &QProcess::errorOccurred, this, [finished](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finished(false, tr("Echo's system parts aren't installed"));
    });
    connect(process, &QProcess::finished, this,
            [process, finished](int code, QProcess::ExitStatus status) {
                if (status == QProcess::NormalExit && code == 0)
                    return finished(true, {});
                if (status == QProcess::NormalExit && (code == 126 || code == 127))
                    return finished(false, {}); // no password given
                const QString detail = lastLine(process->readAllStandardError());
                finished(false, detail.isEmpty() ? tr("The helper stopped before finishing") : detail);
            });
    process->start(command.first(), command.mid(1));
}

void RpcBackend::runSetup(const QString &interface, const QString &, const QString &downloadDir, bool filmsEnabled,
                          const QString &filmsDir) {
    const auto fail = [this](const QString &why) {
        refuseSetup(why);
        emit setupFinished(false, why);
    };
    if (m_applying)
        return;
    const bool update = lockUpdate();
    if (!update && (m_options.lockCommand.isEmpty() || m_options.legacy || !needsSetup()))
        return fail(tr("This copy of Echo can't be set up from the window. No system files were changed"));
    // An update keeps the folders and films in use, whatever the window holds.
    const Folders folders = update
        ? current()
        : Folders{QDir::cleanPath(downloadDir), filmsDir.isEmpty() ? wanted().films : QDir::cleanPath(filmsDir),
                  filmsEnabled};
    if (const QString problem = foldersProblem(folders); !problem.isEmpty())
        return fail(problem);
    const QStringList arguments =
        RootSide::setupArguments(interface, folders.downloads, folders.filmsOn, folders.films);
    if (arguments.isEmpty())
        return fail(tr("That isn't an interface name"));
    // On disk before anything changes: a cut from here on loses neither.
    const QString path = m_options.configDir + "/echo-torrent.json";
    QFile config(path);
    const bool existed = config.exists();
    const QByteArray before = config.open(QIODevice::ReadOnly) ? config.readAll() : QByteArray();
    config.close();
    if (!writeConfig(folders, true))
        return fail(tr("Couldn't save Echo's settings"));
    m_applyingLock = true;
    runRoot(m_options.lockCommand + arguments, tr("Setting Echo up…"),
            [this, folders, fail, path, existed, before](bool ok, const QString &problem) {
                if (!ok && problem.isEmpty()) {
                    // Nothing was changed, so neither is the file.
                    if (QSaveFile file(path); existed && file.open(QIODevice::WriteOnly)) {
                        file.write(before);
                        file.commit();
                    } else if (!existed) {
                        QFile::remove(path);
                    }
                    return fail(tr("Setup was not finished. No system files were changed"));
                }
                if (!ok) {
                    m_options.readConfig();
                    return fail(tr("Setup failed: %1").arg(problem));
                }
                QDir().mkpath(m_options.engineDir);
                const bool saved = saveFolders(folders);
                // The older install is gone now, saved or not.
                if (m_options.legacy && m_options.reload)
                    m_options = m_options.reload();
                if (!saved)
                    return fail(tr("Couldn't save Echo's settings"));
                m_pick.reset();
                m_lock = m_options.readRecord();
                m_options.useLock(m_lock);
                m_vpn.setOptions(m_options);
                createEngineSettings(m_options, folders.downloads);
                emit setupFinished(true, tr("Echo is set up") + identityNote());
                startEngine();
            });
}

void RpcBackend::applyFolders() {
    if (m_applying)
        return;
    const auto say = [this](bool ok, const QString &message) {
        m_setupError = ok ? QString() : message;
        publishSetup();
        emit foldersFinished(ok, message);
    };
    if (needsSetup() || (!m_pick && !m_options.foldersShut()))
        return say(true, {});
    const Folders folders = wanted();
    const auto save = [this, folders, say] {
        if (!saveFolders(folders))
            return say(false, tr("Couldn't save Echo's settings"));
        m_pick.reset();
        if (m_pid > 0 && !m_options.restartCommand.isEmpty())
            QProcess::startDetached(m_options.restartCommand.first(), m_options.restartCommand.mid(1));
        say(true, tr("Folders saved"));
    };
    if (within(folders))
        return save();
    if (m_options.lockCommand.isEmpty() || m_options.legacy)
        return say(false, lockUpdate() ? tr("Click \"Update lock\" in Echo to let the engine into the new folder")
                                       : tr("Click \"Finish update\" in Echo to let the engine into the new folder"));
    const QStringList arguments = RootSide::foldersArguments(folders.downloads, folders.filmsOn, folders.films);
    if (arguments.isEmpty())
        return say(false, tr("That folder can't be used"));
    runRoot(m_options.lockCommand + arguments, tr("Allowing the folders…"),
            [save, say](bool ok, const QString &problem) {
                if (ok)
                    return save();
                say(false, problem.isEmpty() ? tr("Cancelled. Nothing was changed") : problem);
            });
}

// A VPN approved before is switched to without a password; a new one costs one.
// The one locked already only has the engine started anew.
void RpcBackend::applyLock() {
    if (m_applying)
        return;
    // What holds the locked name is not what was approved (a key changed, or
    // worse): only a new approval, with the password, takes it on.
    const bool changed = m_lock.valid && m_lock.state == "failed"
        && (m_selectedInterface.isEmpty() || m_selectedInterface == m_lock.interface);
    const QString selected = changed ? m_lock.interface : m_selectedInterface;
    if (!changed && (selected.isEmpty() || (m_lock.valid && selected == m_lock.interface))) {
        if (!m_lock.valid)
            return void(emit applyFinished(false, tr("Choose a VPN first")));
        if (!cutOff() && !m_unitFailed)
            return void(emit applyFinished(true, tr("Echo is already locked to this VPN")));
        m_applyWaits = true;
        return startEngine();
    }
    const QString id = changed ? QString() : approvedId(selected);
    QStringList command;
    if (!id.isEmpty() && !m_options.useUnit.isEmpty())
        command = m_options.useCommand + QStringList{m_options.useUnit + id + ".service"};
    else if (const QStringList arguments = RootSide::approveArguments(selected);
             !arguments.isEmpty() && !m_options.lockCommand.isEmpty() && !m_options.legacy)
        command = m_options.lockCommand + arguments;
    else
        return void(emit applyFinished(false, tr("This copy of Echo can't change the VPN lock")));
    m_applyingLock = true;
    runRoot(command, tr("Locking Echo to %1…").arg(selected),
            [this, selected](bool ok, const QString &problem) {
                if (ok) {
                    m_selectedInterface.clear();
                    m_lock = m_options.readRecord();
                    m_options.useLock(m_lock);
                    m_vpn.setOptions(m_options);
                    emit applyFinished(true, tr("Echo is now locked to %1").arg(selected) + identityNote());
                } else {
                    emit applyFinished(false, problem.isEmpty() ? tr("Cancelled. The lock is unchanged") : problem);
                }
            });
}
