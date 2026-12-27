#include "rowmodel.h"

#include <QSet>

RowModel::RowModel(const QByteArrayList &roles, QObject *parent) : QAbstractListModel(parent), m_roles(roles) {}

int RowModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_rows.size();
}

QVariant RowModel::data(const QModelIndex &index, int role) const {
    const int column = role - Qt::UserRole;
    if (!checkIndex(index, CheckIndexOption::IndexIsValid) || column < 0 || column >= m_roles.size())
        return {};
    return m_rows.at(index.row()).value(m_roles.at(column));
}

QHash<int, QByteArray> RowModel::roleNames() const {
    QHash<int, QByteArray> names;
    for (int i = 0; i < m_roles.size(); ++i)
        names.insert(Qt::UserRole + i, m_roles.at(i));
    return names;
}

int RowModel::roleFor(const QByteArray &name) const {
    const int column = m_roles.indexOf(name);
    return column < 0 ? -1 : Qt::UserRole + column;
}

int RowModel::rowOf(const QVariant &key) const {
    return m_index.value(key.toString(), -1);
}

void RowModel::apply(const QList<QVariantMap> &rows) {
    const QByteArray keyRole = m_roles.first();
    const int before = m_rows.size();

    // Keys are compared as text so that strings and numbers both work.
    QHash<QString, int> wanted;
    wanted.reserve(rows.size());
    for (int i = 0; i < rows.size(); ++i)
        wanted.insert(rows.at(i).value(keyRole).toString(), i);

    // Batch contiguous removals from the back to avoid O(N^2) shifts.
    bool removedAny = false;
    int i = m_rows.size() - 1;
    while (i >= 0) {
        if (!wanted.contains(m_rows.at(i).value(keyRole).toString())) {
            int end = i;
            while (i > 0 && !wanted.contains(m_rows.at(i - 1).value(keyRole).toString()))
                --i;
            beginRemoveRows({}, i, end);
            m_rows.remove(i, end - i + 1);
            endRemoveRows();
            removedAny = true;
        }
        --i;
    }

    QSet<QString> present;
    present.reserve(m_rows.size());
    if (removedAny)
        m_index.clear();
    int preparing = 0;
    const QByteArray stateRole = QByteArrayLiteral("state");
    for (int row = 0; row < m_rows.size(); ++row) {
        const QString key = m_rows.at(row).value(keyRole).toString();
        present.insert(key);
        if (removedAny)
            m_index.insert(key, row);
        const QVariantMap &next = rows.at(wanted.value(key));
        if (next.value(stateRole).toString() == QLatin1String("preparing"))
            ++preparing;
        QList<int> changed;
        for (int column = 0; column < m_roles.size(); ++column)
            if (m_rows.at(row).value(m_roles.at(column)) != next.value(m_roles.at(column)))
                changed << Qt::UserRole + column;
        if (!changed.isEmpty()) {
            m_rows[row] = next;
            emit dataChanged(index(row), index(row), changed);
        }
    }

    QList<QVariantMap> added;
    for (const QVariantMap &rowData : rows) {
        const QString key = rowData.value(keyRole).toString();
        if (!present.contains(key)) {
            present.insert(key);
            if (rowData.value(stateRole).toString() == QLatin1String("preparing"))
                ++preparing;
            added << rowData;
        }
    }
    if (!added.isEmpty()) {
        const int start = m_rows.size();
        beginInsertRows({}, start, start + added.size() - 1);
        for (int k = 0; k < added.size(); ++k)
            m_index.insert(added.at(k).value(keyRole).toString(), start + k);
        m_rows += added;
        endInsertRows();
    }
    if (preparing != m_preparingCount) {
        m_preparingCount = preparing;
        emit preparingCountChanged();
    }
    if (m_rows.size() != before)
        emit countChanged();
}
