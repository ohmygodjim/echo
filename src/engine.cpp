#include "engine.h"

#include <QFileInfo>
#include <QRegularExpression>

#include "backend.h"
#include "portalfilepicker.h"

Engine::Engine(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    connect(backend, &Backend::engineChanged, this, &Engine::update);
    connect(backend, &Backend::actionFinished, this, &Engine::report);
    connect(backend, &Backend::driveReturned, this, &Engine::driveReturned);
}

void Engine::update(const EngineStatus &status) {
    m_state = status.state;
    m_stateText = status.stateText;
    m_downRate = status.downRate;
    m_upRate = status.upRate;
    m_freeBytes = status.freeBytes;
    m_driveMounted = status.driveMounted;
    m_driveName = status.driveName;
    m_altSpeed = status.altSpeed;
    m_prepareProgress = status.prepareProgress;
    m_vpnBlocked = status.vpnBlocked;
    m_driveRemovable = status.driveRemovable;
    m_ejecting = status.ejecting;
    emit changed();
}

void Engine::eject() {
    m_backend->eject();
}

void Engine::setAltSpeed(bool on) {
    // The property follows what the backend reports, so it never claims a
    // speed limit the engine didn't take.
    if (on != m_altSpeed)
        m_backend->setAltSpeed(on);
}

QString Engine::stateName(State state) {
    switch (state) {
    case Stopped: return "stopped";
    case Starting: return "starting";
    case Ready: return "ready";
    case Preparing: return "preparing";
    case Error: break;
    }
    return "error";
}

bool Engine::isMagnet(const QString &text) {
    static const QRegularExpression magnet("^magnet:\\?(.*&)?xt=urn:bt(ih|mh):[0-9a-z]{32,}",
                                           QRegularExpression::CaseInsensitiveOption);
    return magnet.match(text).hasMatch();
}

void Engine::addMagnet(const QString &text) {
    const QString magnet = text.trimmed();
    if (isMagnet(magnet))
        m_backend->addMagnet(magnet);
    else
        report("add", false, tr("That isn't a magnet link"));
}

void Engine::addFile(const QUrl &url) {
    const QFileInfo file(url.toLocalFile());
    if (!url.isLocalFile() || !file.fileName().endsWith(".torrent", Qt::CaseInsensitive))
        report("add", false, tr("That isn't a .torrent file"));
    else // whether it can be read is found out off this thread
        m_backend->addFile(url);
}

void Engine::pauseAll() { m_backend->pauseAll(); }
void Engine::resumeAll() { m_backend->resumeAll(); }
void Engine::startEngine() { m_backend->startEngine(); }
void Engine::stopEngine() { m_backend->stopEngine(); }

void Engine::setFilePicker(FilePicker *picker) {
    m_picker = picker;
    connect(picker, &FilePicker::selected, this, [this](const QUrl &url) {
        addFile(url);
        emit torrentFileChosen();
    });
    connect(picker, &FilePicker::failed, this, [this](const QString &message) { report("add", false, message); });
}

void Engine::browseTorrent() {
    if (!m_picker)
        setFilePicker(new PortalFilePicker(this));
    m_picker->openTorrent();
}

void Engine::report(const QString &action, bool ok, const QString &message) {
    emit actionFinished(action, ok, message);
}
