// The QML singleton Movies: filing a finished download into the film library.
#pragma once

#include <QObject>
#include <QVariantMap>

#include "types.h"

class Backend;
class Engine;
class Torrents;

class Movies : public QObject {
    Q_OBJECT
    // The hash being moved, empty when nothing is.
    Q_PROPERTY(QString movingHash READ movingHash NOTIFY movingChanged)
    // Rename finished films automatically.
    Q_PROPERTY(bool autoRename READ autoRename WRITE setAutoRename NOTIFY renamesChanged)
    // The newest rename or offer not yet dismissed, as renameInfo gives it.
    Q_PROPERTY(QVariantMap note READ note NOTIFY renamesChanged)

public:
    Movies(Backend *backend, Engine *engine, Torrents *torrents, QObject *parent = nullptr);

    QString movingHash() const { return m_movingHash; }
    // One folder name an exFAT drive accepts (movienames.h).
    static bool validFolderName(const QString &name);

    // {folderName, targetPath, exists, note}; empty for an unknown hash. Pass
    // the folder name the user has edited to preview it.
    Q_INVOKABLE QVariantMap suggest(const QString &hash, const QString &folderName = {}) const;
    Q_INVOKABLE void move(const QString &hash, const QString &folderName);

    bool autoRename() const { return m_auto; }
    void setAutoRename(bool on);
    QVariantMap note() const;
    // {hash, state, from, to, reason, single, manual, dismissed}; empty for a
    // torrent nothing is known about.
    Q_INVOKABLE QVariantMap renameInfo(const QString &hash) const;
    Q_INVOKABLE void rename(const QString &hash, const QString &name);
    Q_INVOKABLE void undoRename(const QString &hash);
    Q_INVOKABLE void dismissRename(const QString &hash);

signals:
    void movingChanged();
    void renamesChanged();
    // suggest() for this torrent would now answer differently.
    void suggestionChanged(const QString &hash);
    void moved(const QString &hash, const QString &targetPath);
    void moveFailed(const QString &hash, const QString &message);

private:
    void fail(const QString &hash, const QString &message);

    Backend *m_backend;
    Engine *m_engine;
    Torrents *m_torrents;
    QString m_movingHash;
    QList<RenameData> m_renames;
    bool m_auto = true;
};
