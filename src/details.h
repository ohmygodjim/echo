// The QML singleton Details: everything about the one torrent whose hash it is
// given.
#pragma once

#include "rowmodel.h"

class Backend;
class Engine;
struct DetailsData;

class Details : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString hash READ hash WRITE setHash NOTIFY hashChanged)
    Q_PROPERTY(QVariantMap info READ info NOTIFY infoChanged)
    Q_PROPERTY(QAbstractListModel *files READ files CONSTANT)
    Q_PROPERTY(QAbstractListModel *peers READ peers CONSTANT)
    Q_PROPERTY(QVariantMap options READ options NOTIFY optionsChanged)

public:
    Details(Backend *backend, Engine *engine, QObject *parent = nullptr);

    QString hash() const { return m_hash; }
    void setHash(const QString &hash);
    QVariantMap info() const { return m_info; }
    RowModel *files() { return &m_files; }
    RowModel *peers() { return &m_peers; }
    QVariantMap options() const { return m_options; }

    Q_INVOKABLE void setFileWanted(int fileIndex, bool wanted);
    Q_INVOKABLE void setFilePriority(int fileIndex, int priority);
    Q_INVOKABLE void setOption(const QString &key, const QVariant &value);

signals:
    void hashChanged();
    void infoChanged();
    void optionsChanged();

private:
    void update(const DetailsData &details);
    void clear();
    bool hasFile(int fileIndex);

    Backend *m_backend;
    Engine *m_engine;
    QString m_hash;
    QVariantMap m_info;
    QVariantMap m_options;
    RowModel m_files{{"fileIndex", "name", "size", "progress", "wanted", "priority"}};
    RowModel m_peers{{"address", "client", "progress", "downRate", "upRate"}};
};
