// The QML singleton Setup: first run, the folders and the optional film
// library. It holds what the backend says; nothing
// here writes a file or runs anything.
#pragma once

#include <QObject>

#include "types.h"

class Backend;

class Setup : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool needsSetup READ needsSetup NOTIFY changed)
    // Offered, not needed: what is here goes on working until it is done.
    Q_PROPERTY(bool lockUpdate READ lockUpdate NOTIFY changed)
    Q_PROPERTY(bool applying READ applying NOTIFY changed)
    Q_PROPERTY(QString applyMessage READ applyMessage NOTIFY changed)
    Q_PROPERTY(QString lastError READ lastError NOTIFY changed)
    Q_PROPERTY(QString downloadDir READ downloadDir NOTIFY changed)
    Q_PROPERTY(bool downloadDirOnRemovable READ downloadDirOnRemovable NOTIFY changed)
    Q_PROPERTY(bool downloadDirNeedsPrealloc READ downloadDirNeedsPrealloc NOTIFY changed)
    Q_PROPERTY(bool filmsEnabled READ filmsEnabled NOTIFY changed)
    Q_PROPERTY(QString filmsDir READ filmsDir NOTIFY changed)
    Q_PROPERTY(bool foldersPendingApply READ foldersPendingApply NOTIFY changed)
    Q_PROPERTY(bool engineRestartNeeded READ engineRestartNeeded NOTIFY changed)

public:
    explicit Setup(Backend *backend, QObject *parent = nullptr);

    bool needsSetup() const { return m_status.needsSetup; }
    bool lockUpdate() const;
    bool applying() const { return m_status.applying; }
    QString applyMessage() const { return m_status.applyMessage; }
    QString lastError() const { return m_status.lastError; }
    QString downloadDir() const { return m_status.downloadDir; }
    bool downloadDirOnRemovable() const { return m_status.downloadDirOnRemovable; }
    bool downloadDirNeedsPrealloc() const { return m_status.downloadDirNeedsPrealloc; }
    bool filmsEnabled() const { return m_status.filmsEnabled; }
    QString filmsDir() const { return m_status.filmsDir; }
    bool foldersPendingApply() const { return m_status.foldersPendingApply; }
    bool engineRestartNeeded() const { return m_status.engineRestartNeeded; }

    Q_INVOKABLE void setDownloadDir(const QString &path);
    Q_INVOKABLE void setFilmsEnabled(bool on);
    Q_INVOKABLE void setFilmsDir(const QString &path);
    // Call these from a click and from nothing else.
    Q_INVOKABLE void browseDownloadDir();
    Q_INVOKABLE void browseFilmsDir();
    Q_INVOKABLE void runSetup(const QString &vpnInterface, const QString &vpnProvider, const QString &downloadDir,
                              bool filmsEnabled, const QString &filmsDir);
    Q_INVOKABLE void applyFolders();

signals:
    void changed();
    void setupFinished(bool ok, const QString &message);
    void foldersFinished(bool ok, const QString &message);
    void downloadDirChosen(const QString &path);
    void filmsDirChosen(const QString &path);

private:
    Backend *m_backend;
    SetupStatus m_status;
};
