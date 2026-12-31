#include "setup.h"

#include "backend.h"

Setup::Setup(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    connect(backend, &Backend::setupChanged, this, [this](const SetupStatus &status) {
        m_status = status;
        emit changed();
    });
    connect(backend, &Backend::setupFinished, this, &Setup::setupFinished);
    connect(backend, &Backend::foldersFinished, this, &Setup::foldersFinished);
    connect(backend, &Backend::downloadDirChosen, this, &Setup::downloadDirChosen);
    connect(backend, &Backend::filmsDirChosen, this, &Setup::filmsDirChosen);
}

bool Setup::lockUpdate() const {
    return m_backend->lockUpdate();
}

void Setup::setDownloadDir(const QString &path) {
    if (!m_status.applying && path != m_status.downloadDir)
        m_backend->setDownloadDir(path);
}

void Setup::setFilmsEnabled(bool on) {
    if (!m_status.applying && on != m_status.filmsEnabled)
        m_backend->setFilmsEnabled(on);
}

void Setup::setFilmsDir(const QString &path) {
    if (!m_status.applying && path != m_status.filmsDir)
        m_backend->setFilmsDir(path);
}

void Setup::browseDownloadDir() {
    m_backend->browseDownloadDir();
}

void Setup::browseFilmsDir() {
    m_backend->browseFilmsDir();
}

void Setup::runSetup(const QString &vpnInterface, const QString &vpnProvider, const QString &downloadDir,
                     bool filmsEnabled, const QString &filmsDir) {
    if (!m_status.applying)
        m_backend->runSetup(vpnInterface, vpnProvider, downloadDir, filmsEnabled, filmsDir);
}

void Setup::applyFolders() {
    if (!m_status.applying)
        m_backend->applyFolders();
}
