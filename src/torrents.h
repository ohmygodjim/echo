// The QML singleton Torrents, and TorrentFilter, the filtered and searched view
// of it.
#pragma once

#include <QSortFilterProxyModel>

#include "rowmodel.h"

class Backend;
class Engine;

class Torrents : public RowModel {
    Q_OBJECT

public:
    Torrents(Backend *backend, Engine *engine, QObject *parent = nullptr);

    // Every role of one torrent; empty when there is no such hash.
    Q_INVOKABLE QVariantMap get(const QString &hash) const;
    Q_INVOKABLE void pause(const QString &hash);
    Q_INVOKABLE void resume(const QString &hash);
    Q_INVOKABLE void verify(const QString &hash);
    Q_INVOKABLE void remove(const QString &hash, bool trashFiles);
    Q_INVOKABLE void openFolder(const QString &hash);
    // Empty when there is no such hash, so QML can put it on the clipboard.
    Q_INVOKABLE QString magnet(const QString &hash) const;

private:
    // The row's own spelling of the hash, or empty after reporting why not.
    QString known(const QString &action, const QString &hash);

    Backend *m_backend;
    Engine *m_engine;
};

class TorrentFilter : public QSortFilterProxyModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(Filter filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY searchChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Filter { All, Active, Downloading, Seeding, Paused };
    Q_ENUM(Filter)

    // Filters the Torrents singleton unless given another source.
    explicit TorrentFilter(QObject *parent = nullptr);

    Filter filter() const { return m_filter; }
    void setFilter(Filter filter);
    QString search() const { return m_search; }
    void setSearch(const QString &search);
    int count() const { return rowCount(); }

    // Moving data, or busy checking or preparing.
    static bool isActive(const QString &state, qint64 downRate, qint64 upRate);

signals:
    void filterChanged();
    void searchChanged();
    void countChanged();

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;

private:
    Filter m_filter = All;
    QString m_search;
};
