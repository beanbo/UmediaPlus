#pragma once
// Home's shelves as a model that changes row by row (perf audit 03.11.2026, P1 step 6).
//
// The shelves were a JS array bound to the Repeater: any change — one shelf gaining a card, the daily
// feed reshuffling one row, recommendations landing — handed the Repeater a new array, and it destroyed
// and rebuilt EVERY shelf with its strip and posters: ~2 s of the TV's GUI thread. apply() compares the
// new shelves with the shown ones by identity (the row's `key`) and content (`sig`, a string the caller
// builds from everything a shelf draws) and tells the view only what happened: a changed shelf is one
// dataChanged (its delegate stays, its strip takes the new cards), a new one an insert, a gone one a
// remove, a shelf that moved a move. Identical shelves cost nothing. Never a reset.
// Since 04.11.2026 every tab of Home goes through one (Музыка, YouTube, Фильмы/Сериалы, not only Главная),
// and a YouTube row's cards through one more, so its next page is an insert at the end. Any list of maps
// works: a row is identified by `key`, or by `id` when it has no `key` (a card).
// Core-only apart from the QML registration macro, so tests/shelf_model can drive it with
// QAbstractItemModelTester.
#include <QAbstractListModel>
#include <QList>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class ShelfModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Role { ShelfRole = Qt::UserRole + 1 };

    explicit ShelfModel(QObject *parent = nullptr) : QAbstractListModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_rows.size()); }
    // The shelf map at `row`; {} out of range.
    Q_INVOKABLE QVariantMap get(int row) const;

    // Show `shelves` (maps with `key` — or `id` — and `sig`; a shelf without `sig` is compared field by
    // field) with the cheapest updates that get there: removes, then — walking the new order — moves,
    // inserts and dataChanged; filling an empty model or emptying a full one is a single insert / remove.
    // Returns {removed, inserted, moved, changed}.
    Q_INVOKABLE QVariantMap apply(const QVariantList &shelves);

signals:
    void countChanged();

private:
    struct Row {
        QString id;        // the key, made unique by its occurrence ("rec", "rec#1"…)
        QString sig;
        QVariantMap data;
    };
    static bool sameContent(const Row &a, const Row &b);
    QList<Row> m_rows;
};
