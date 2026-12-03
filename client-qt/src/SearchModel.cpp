#include "SearchModel.h"

#include <algorithm>

using SearchCore::Item;

SearchModel::SearchModel(QObject *parent) : QAbstractListModel(parent) {}

int SearchModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : int(m_items.size());
}

QVariant SearchModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_items.size())
        return {};
    const Item &it = m_items.at(index.row());
    switch (role) {
    case ItemIdRole:    return it.id;
    case Qt::DisplayRole:
    case TitleRole:     return it.title;
    case YearRole:      return it.year;
    case GenreRole:     return it.genre;
    case PosterRole:    return it.poster;
    case ImdbRole:      return it.imdb;
    case AvailableRole: return it.available;
    case TypeRole:      return it.type;
    case SourceRole:    return it.source;
    case G0Role:        return it.g0;
    case G1Role:        return it.g1;
    case PosterKeyRole: return it.posterKey;
    default:            return {};
    }
}

QHash<int, QByteArray> SearchModel::roleNames() const
{
    // Exact names: the QML delegate (SearchCard) declares them as required properties.
    return {
        {ItemIdRole, "itemId"},
        {TitleRole, "title"},
        {YearRole, "year"},
        {GenreRole, "genre"},
        {PosterRole, "poster"},
        {ImdbRole, "imdb"},
        {AvailableRole, "available"},
        {TypeRole, "type"},
        {SourceRole, "source"},
        {G0Role, "g0"},
        {G1Role, "g1"},
        {PosterKeyRole, "posterKey"},
    };
}

QVariantMap SearchModel::get(int row) const
{
    if (row < 0 || row >= m_items.size())
        return {};
    const Item &it = m_items.at(row);
    QVariantMap m = it.full;
    if (!m.contains(QStringLiteral("id")))
        m.insert(QStringLiteral("id"), it.id);
    // A cover backfilled while this row was on screen lives in the row, not in the source map.
    if (m.value(QStringLiteral("poster")).toString().isEmpty() && !it.poster.isEmpty())
        m.insert(QStringLiteral("poster"), it.poster);
    return m;
}

int SearchModel::indexOfId(const QString &id) const
{
    return m_rowById.value(id, -1);
}

void SearchModel::emitChangedRuns(const QList<int> &rows)
{
    int i = 0;
    while (i < rows.size()) {
        int j = i;
        while (j + 1 < rows.size() && rows.at(j + 1) == rows.at(j) + 1) ++j;
        emit dataChanged(index(rows.at(i)), index(rows.at(j)));
        i = j + 1;
    }
}

void SearchModel::rebuildIds()
{
    m_rowById.clear();
    m_rowById.reserve(m_items.size());
    for (int r = 0; r < m_items.size(); ++r)
        if (!m_rowById.contains(m_items.at(r).id)) m_rowById.insert(m_items.at(r).id, r);
}

SearchModel::ApplyStats SearchModel::apply(const QList<Item> &next)
{
    ApplyStats st;
    const int oldCount = int(m_items.size());
    const int n = int(next.size());
    bool structural = false;   // rows now line up with `next` one to one

    // 1. Narrowing — the common case while typing a longer prefix. The surviving cards keep their
    //    delegate AND their decoded cover: no reload, no flicker, nothing created.
    if (!structural && n <= oldCount) {
        QList<int> keep;
        keep.reserve(n);
        int j = 0;
        for (int i = 0; i < oldCount && j < n; ++i)
            if (m_items.at(i).id == next.at(j).id) { keep.append(i); ++j; }
        if (j == n) {
            // Back to front, one removeRows per dropped run, so the rows above stay where they are.
            int k = int(keep.size()) - 1;
            int i = oldCount - 1;
            while (i >= 0) {
                if (k >= 0 && keep.at(k) == i) { --i; --k; continue; }
                const int last = i;
                while (i >= 0 && !(k >= 0 && keep.at(k) == i)) --i;
                const int first = i + 1;
                beginRemoveRows(QModelIndex(), first, last);
                m_items.remove(first, last - first + 1);
                endRemoveRows();
                st.removed += last - first + 1;
            }
            structural = true;
        }
    }

    // 2. Widening — Backspace back to a shorter prefix: the rows on screen are a subsequence of the
    //    new list, so only the missing ones are inserted, front to back.
    if (!structural && n > oldCount) {
        QList<int> pos;   // where each current row sits in `next`
        pos.reserve(oldCount);
        int j = 0;
        for (int i = 0; i < oldCount; ++i) {
            while (j < n && next.at(j).id != m_items.at(i).id) ++j;
            if (j == n) break;
            pos.append(j++);
        }
        if (pos.size() == oldCount) {
            int i = 0, r = 0;
            while (r < n) {
                if (i < pos.size() && pos.at(i) == r) { ++i; ++r; continue; }
                const int first = r;
                while (r < n && !(i < pos.size() && pos.at(i) == r)) ++r;
                const int last = r - 1;
                beginInsertRows(QModelIndex(), first, last);
                for (int x = first; x <= last; ++x)
                    m_items.insert(x, next.at(x));
                endInsertRows();
                st.inserted += last - first + 1;
            }
            structural = true;
        }
    }

    if (structural) {
        // Rows line up with `next`; the kept ones may still differ on display (a cover arrived, a
        // live hit replaced its unplayable twin under the same id): rebind just those.
        QList<int> changed;
        for (int r = 0; r < n; ++r) {
            if (!m_items.at(r).sameDisplay(next.at(r))) changed.append(r);
            m_items[r] = next.at(r);   // always: the source map may be fresher even when the card is not
        }
        emitChangedRuns(changed);
        st.changed = int(changed.size());
    } else {
        // 3. Replacement: overwrite in place (delegates rebind, none is created), then grow or
        //    shrink the tail.
        const int common = std::min(oldCount, n);
        QList<int> changed;
        for (int r = 0; r < common; ++r) {
            if (!m_items.at(r).sameDisplay(next.at(r))) changed.append(r);
            m_items[r] = next.at(r);
        }
        emitChangedRuns(changed);
        st.changed = int(changed.size());
        if (n > oldCount) {
            beginInsertRows(QModelIndex(), oldCount, n - 1);
            for (int r = oldCount; r < n; ++r) m_items.append(next.at(r));
            endInsertRows();
            st.inserted = n - oldCount;
        } else if (n < oldCount) {
            beginRemoveRows(QModelIndex(), n, oldCount - 1);
            m_items.remove(n, oldCount - n);
            endRemoveRows();
            st.removed = oldCount - n;
        }
    }

    rebuildIds();
    if (n != oldCount)
        emit countChanged();
    return st;
}

int SearchModel::setPoster(const QString &key, const QString &url)
{
    if (key.isEmpty())
        return 0;
    int n = 0;
    for (int r = 0; r < m_items.size(); ++r) {
        Item &it = m_items[r];
        if (it.posterKey != key || it.poster == url)
            continue;
        it.poster = url;
        const QModelIndex ix = index(r);
        emit dataChanged(ix, ix, {PosterRole});
        ++n;
    }
    return n;
}

int SearchModel::replacePoster(const QString &key, const QString &from, const QString &to)
{
    if (key.isEmpty() || from == to)
        return 0;
    int n = 0;
    for (int r = 0; r < m_items.size(); ++r) {
        Item &it = m_items[r];
        if (it.posterKey != key || it.poster != from)
            continue;
        it.poster = to;
        const QModelIndex ix = index(r);
        emit dataChanged(ix, ix, {PosterRole});
        ++n;
    }
    return n;
}

bool SearchModel::showsPoster(const QString &key, const QString &url) const
{
    for (const Item &it : m_items)
        if (it.posterKey == key && it.poster == url)
            return true;
    return false;
}
