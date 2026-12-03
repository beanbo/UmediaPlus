#include "ShelfModel.h"

#include <QHash>
#include <QSet>

int ShelfModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_rows.size());
}

QVariant ShelfModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_rows.size() || role != ShelfRole)
        return {};
    return m_rows.at(index.row()).data;
}

QHash<int, QByteArray> ShelfModel::roleNames() const
{
    return {{ShelfRole, "shelf"}};
}

QVariantMap ShelfModel::get(int row) const
{
    return (row >= 0 && row < m_rows.size()) ? m_rows.at(row).data : QVariantMap();
}

bool ShelfModel::sameContent(const Row &a, const Row &b)
{
    if (!a.sig.isEmpty() || !b.sig.isEmpty())
        return a.sig == b.sig;
    return a.data == b.data;
}

QVariantMap ShelfModel::apply(const QVariantList &shelves)
{
    // The new rows, each with an identity: its key, and for a key seen again its occurrence — two shelves
    // under one key must not be mistaken for one shelf that moved.
    QList<Row> next;
    next.reserve(shelves.size());
    QHash<QString, int> seen;
    QSet<QString> nextIds;
    for (const QVariant &v : shelves) {
        const QVariantMap m = v.toMap();
        // A row without a `key` is identified by its `id` (04.11.2026: a YouTube row's cards — {kind, id, …} —
        // go through a ShelfModel of their own, see HomeScreen.qml).
        const auto k = m.constFind(QStringLiteral("key"));
        const QString key = k != m.constEnd() ? k->toString() : m.value(QStringLiteral("id")).toString();
        const int n = seen[key]++;
        Row r{n ? key + QLatin1Char('#') + QString::number(n) : key, m.value(QStringLiteral("sig")).toString(), m};
        nextIds.insert(r.id);
        next.append(std::move(r));
    }
    const int before = int(m_rows.size());
    int removed = 0, inserted = 0, moved = 0, changed = 0;
    const auto stats = [&] {
        return QVariantMap{{QStringLiteral("removed"), removed}, {QStringLiteral("inserted"), inserted},
                           {QStringLiteral("moved"), moved}, {QStringLiteral("changed"), changed}};
    };

    // A tab opened (an empty model filled) or left (a full one emptied): one insert, or one remove, for all of
    // it (04.11.2026) — the view builds or drops its delegates in one pass instead of row by row.
    if (m_rows.isEmpty() && !next.isEmpty()) {
        beginInsertRows(QModelIndex(), 0, int(next.size()) - 1);
        m_rows = std::move(next);
        endInsertRows();
        inserted = int(m_rows.size());
        emit countChanged();
        return stats();
    }
    if (next.isEmpty() && !m_rows.isEmpty()) {
        beginRemoveRows(QModelIndex(), 0, before - 1);
        m_rows.clear();
        endRemoveRows();
        removed = before;
        emit countChanged();
        return stats();
    }

    // 1. Shelves that are gone, from the end so the rows above keep their numbers.
    for (int i = int(m_rows.size()) - 1; i >= 0; --i) {
        if (nextIds.contains(m_rows.at(i).id))
            continue;
        beginRemoveRows(QModelIndex(), i, i);
        m_rows.removeAt(i);
        endRemoveRows();
        ++removed;
    }
    // 2. The new order, front to back: every shown row is in `next` now, so row i is either the right
    //    shelf already, a shelf further down (moved up here), or a new one (inserted here).
    for (int i = 0; i < next.size(); ++i) {
        const Row &want = next.at(i);
        if (i >= m_rows.size() || m_rows.at(i).id != want.id) {
            int j = -1;
            for (int k = i + 1; k < m_rows.size(); ++k)
                if (m_rows.at(k).id == want.id) { j = k; break; }
            if (j >= 0) {
                beginMoveRows(QModelIndex(), j, j, QModelIndex(), i);
                m_rows.move(j, i);
                endMoveRows();
                ++moved;
            } else {
                beginInsertRows(QModelIndex(), i, i);
                m_rows.insert(i, want);
                endInsertRows();
                ++inserted;
                continue;
            }
        }
        if (!sameContent(m_rows.at(i), want)) {
            m_rows[i] = want;
            const QModelIndex at = index(i);
            emit dataChanged(at, at, {ShelfRole});
            ++changed;
        } else {
            m_rows[i].data = want.data;   // same content: keep the freshest copy, tell nobody
        }
    }
    if (int(m_rows.size()) != before)
        emit countChanged();
    return stats();
}
