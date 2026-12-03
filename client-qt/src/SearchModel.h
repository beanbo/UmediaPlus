#pragma once
// The search overlay's results list (Search.results in QML). It exists for ONE reason: the old
// overlay handed the GridView a fresh JS array on every change, which reset the view and rebuilt
// every poster delegate — 25-33 of them per keystroke on the TV (L1). apply() diffs instead and
// never resets: typing a longer prefix only removes rows, a different list rebinds the rows that
// changed in place, and an identical list emits nothing, so no delegate is created while typing.
// Core-only (no QML includes) so tests/search_core can link it with QAbstractItemModelTester.
#include <QAbstractListModel>
#include <QHash>
#include <QList>
#include <QVariantMap>

#include "SearchCore.h"

class SearchModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Role {
        ItemIdRole = Qt::UserRole + 1,
        TitleRole,
        YearRole,
        GenreRole,
        PosterRole,
        ImdbRole,
        AvailableRole,
        TypeRole,
        SourceRole,
        G0Role,
        G1Role,
        PosterKeyRole,
    };
    Q_ENUM(Role)

    // What one apply() did, for the trace line and the tests.
    struct ApplyStats {
        int removed = 0;
        int inserted = 0;
        int changed = 0;        // rows whose displayed fields changed (dataChanged)
    };

    explicit SearchModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_items.size()); }
    // The whole title map of a row (what opening it needs); {} out of range.
    Q_INVOKABLE QVariantMap get(int row) const;
    // Row of the item with this id, -1 if absent.
    Q_INVOKABLE int indexOfId(const QString &id) const;

    const QList<SearchCore::Item> &items() const { return m_items; }

    // Make the model show `next`, with the cheapest update that gets there (see the file comment):
    //   1. `next` is an order-preserving subsequence of the rows (by id) → removeRows only;
    //   2. the rows are an order-preserving subsequence of `next` → insertRows only (Backspace);
    //   3. otherwise dataChanged over the changed runs of i < min(old,new), plus a tail insert/remove.
    // Rows equal on every displayed field emit nothing. Never beginResetModel().
    ApplyStats apply(const QList<SearchCore::Item> &next);

    // Poster backfill landed: set `poster` on every row with this posterKey (dataChanged only).
    // Returns the number of rows that changed.
    int setPoster(const QString &key, const QString &url);
    // A cover failed: rows with this posterKey that still show `from` get `to` (dataChanged only).
    // Returns the number of rows that changed.
    int replacePoster(const QString &key, const QString &from, const QString &to);
    // Whether a row with this posterKey shows `url` right now.
    bool showsPoster(const QString &key, const QString &url) const;

signals:
    void countChanged();

private:
    void emitChangedRuns(const QList<int> &rows);   // sorted row numbers → one dataChanged per run
    void rebuildIds();

    QList<SearchCore::Item> m_items;
    QHash<QString, int> m_rowById;
};
