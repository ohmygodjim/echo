// A list model fed whole snapshots that changes only the rows that differ, so a
// refresh never resets a view, its selection, or its scroll position.
#pragma once

#include <QAbstractListModel>
#include <QVariantMap>
#include <qqmlregistration.h>

class RowModel : public QAbstractListModel {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int preparingCount READ preparingCount NOTIFY preparingCountChanged)

public:
    // The first of roles is the key that identifies a row between snapshots.
    explicit RowModel(const QByteArrayList &roles, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return m_rows.size(); }
    int preparingCount() const { return m_preparingCount; }
    int roleFor(const QByteArray &name) const;
    Q_INVOKABLE int rowOf(const QVariant &key) const;
    const QVariantMap &row(int row) const { return m_rows.at(row); }
    Q_INVOKABLE QVariantMap at(int row) const { return m_rows.value(row); }

    // Rows that stay keep their order; new ones go to the end.
    void apply(const QList<QVariantMap> &rows);

signals:
    void countChanged();
    void preparingCountChanged();

private:
    QByteArrayList m_roles;
    QList<QVariantMap> m_rows;
    QHash<QString, int> m_index;
    int m_preparingCount = 0;
};
