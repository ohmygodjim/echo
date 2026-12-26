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
    for (int i = 0; i < m_rows.size(); ++i)
        if (m_rows.at(i).value(m_roles.first()) == key)
            return i;
    return -1;
}

void RowModel::apply(const QList<QVariantMap> &rows) {
    const QByteArray keyRole = m_roles.first();
    const int before = m_rows.size();

    // Keys are compared as text so that strings and numbers both work.
    QHash<QString, int> wanted;
    for (int i = 0; i < rows.size(); ++i)
        wanted.insert(rows.at(i).value(keyRole).toString(), i);

    for (int i = m_rows.size() - 1; i >= 0; --i) {
        if (!wanted.contains(m_rows.at(i).value(keyRole).toString())) {
            beginRemoveRows({}, i, i);
            m_rows.removeAt(i);
            endRemoveRows();
        }
    }

    QSet<QString> present;
    for (int i = 0; i < m_rows.size(); ++i) {
        const QString key = m_rows.at(i).value(keyRole).toString();
        present.insert(key);
        const QVariantMap &next = rows.at(wanted.value(key));
        QList<int> changed;
        for (int column = 0; column < m_roles.size(); ++column)
            if (m_rows.at(i).value(m_roles.at(column)) != next.value(m_roles.at(column)))
                changed << Qt::UserRole + column;
        if (!changed.isEmpty()) {
            m_rows[i] = next;
            emit dataChanged(index(i), index(i), changed);
        }
    }

    QList<QVariantMap> added;
    for (const QVariantMap &row : rows) {
        const QString key = row.value(keyRole).toString();
        if (!present.contains(key)) {
            present.insert(key);
            added << rows.at(wanted.value(key));
        }
    }
    if (!added.isEmpty()) {
        beginInsertRows({}, m_rows.size(), m_rows.size() + added.size() - 1);
        m_rows += added;
        endInsertRows();
    }
    if (m_rows.size() != before)
        emit countChanged();
}
