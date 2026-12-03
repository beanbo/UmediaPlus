#include "Watchlist.h"
#include "GatewayAuth.h"
#include "KidsMode.h"
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QTimer>
#include <QUuid>

Watchlist::Watchlist(QObject *parent) : QObject(parent)
{
    device_ = settings_.value("viewerLibraryDevice").toString();
    if (device_.isEmpty()) {
        device_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
        settings_.setValue("viewerLibraryDevice", device_);
    }
    auto *poll = new QTimer(this);
    poll->setInterval(20000);
    connect(poll, &QTimer::timeout, this, &Watchlist::sync);
    poll->start();
    QTimer::singleShot(2000, this, &Watchlist::sync);
}

QString Watchlist::scope() const
{
    const bool child = KidsMode::activeNow();
    const auto name = settings_.value(child ? "kidsId" : "profileName", child ? QString() : QStringLiteral("Зритель")).toString();
    return QStringLiteral("viewerLibrary/") + (child ? "child-" : "adult-") + QUrl::toPercentEncoding(name);
}

QJsonObject Watchlist::state(const QString &key) const
{
    if (cachedKey_ == key) return cachedState_;
    auto s = QJsonDocument::fromJson(settings_.value(key).toByteArray()).object();
    if (s.isEmpty()) {
        const auto old = KidsMode::activeNow() ? QStringLiteral("kidsWatchlist") : QStringLiteral("watchlist");
        const QString marker = old + QStringLiteral("Migrated");
        QStringList ids;
        if (!settings_.value(marker, false).toBool()) ids = settings_.value(old).toStringList();
        QJsonArray pending;
        qint64 seq = 0;
        for (auto it = ids.crbegin(); it != ids.crend(); ++it)
            pending.append(QJsonObject{{"seq",++seq},{"kind","watch"},{"id",*it},{"on",true}});
        s = QJsonObject{{"ids",QJsonArray::fromStringList(ids)},{"pending",pending},{"seq",seq}};
        write(key, s);
        settings_.setValue(marker, true);
    }
    cachedKey_ = key;
    cachedState_ = s;
    return s;
}

void Watchlist::write(const QString &key, const QJsonObject &s) const
{
    settings_.setValue(key, QJsonDocument(s).toJson(QJsonDocument::Compact));
    settings_.sync();
    cachedState_ = s;
    cachedKey_ = key;
}

QStringList Watchlist::ids() const { return state(scope()).value("ids").toVariant().toStringList(); }
bool Watchlist::has(const QString &id) const { return !id.isEmpty() && ids().contains(id); }
QVariantMap Watchlist::card(const QString &id) const { return state(scope()).value("cards").toObject().value(id).toObject().toVariantMap(); }
QVariantMap Watchlist::hidden() const { return state(scope()).value("hidden").toObject().toVariantMap(); }
QVariantMap Watchlist::dismissedTitles() const { return state(scope()).value("dismissed").toObject().toVariantMap(); }
QStringList Watchlist::shelfOrder() const { return state(scope()).value("shelves").toVariant().toStringList(); }

void Watchlist::apply(QJsonObject &s, const QJsonObject &op)
{
    const auto kind = op.value("kind").toString(), id = op.value("id").toString();
    if (kind == QLatin1String("watch")) {
        auto ids = s.value("ids").toVariant().toStringList();
        auto cards = s.value("cards").toObject();
        if (op.value("on").toBool()) {
            if (!ids.contains(id)) ids.prepend(id);
            if (op.contains("card")) cards.insert(id, op.value("card"));
        } else { ids.removeAll(id); cards.remove(id); }
        s["ids"] = QJsonArray::fromStringList(ids);
        s["cards"] = cards;
    } else if (kind == QLatin1String("card")) {
        auto cards = s.value("cards").toObject();
        cards.insert(id, op.value("card")); s["cards"] = cards;
    } else if (kind == QLatin1String("shelves")) {
        s["shelves"] = op.value("order");
    } else {
        auto flags = s.value(kind).toObject();
        if (op.value("on").toBool()) flags.insert(id, std::max(flags.value(id).toInteger(), op.value("at").toInteger()));
        else flags.remove(id);
        s.insert(kind, flags);
    }
}

void Watchlist::queue(QJsonObject op)
{
    const QString key = scope();
    auto s = state(key);
    const qint64 seq = s.value("seq").toInteger() + 1;
    op["seq"] = seq;
    op["recordedMs"] = QDateTime::currentMSecsSinceEpoch();
    auto pending = s.value("pending").toArray();
    pending.append(op);
    s["seq"] = seq;
    s["pending"] = pending;
    apply(s, op);
    write(key, s);
    emit changed();
    sync();
}

void Watchlist::toggle(const QString &id, const QVariantMap &card)
{
    if (id.isEmpty()) return;
    QJsonObject snapshot;
    for (const char *k : {"title","origTitle","poster","year","type","imdbId"})
        if (card.contains(k)) snapshot[k] = QJsonValue::fromVariant(card.value(k));
    QJsonObject op{{"kind","watch"},{"id",id},{"on",!has(id)}};
    if (!snapshot.isEmpty()) op["card"] = snapshot;
    queue(op);
}

void Watchlist::rememberCards(const QVariantList &cards)
{
    const auto key = scope();
    auto s = state(key);
    auto pending = s.value("pending").toArray();
    qint64 seq = s.value("seq").toInteger();
    bool changedCards = false;
    for (const auto &v : cards) {
        const auto card = v.toMap();
        const auto id = card.value("id").toString();
        if (id.isEmpty() || s.value("cards").toObject().contains(id)) continue;
        QJsonObject metadata;
        for (const char *k : {"title","origTitle","poster","year","type","imdbId"})
            if (card.contains(k)) metadata[k] = QJsonValue::fromVariant(card.value(k));
        if (metadata.value("title").toString().isEmpty()) continue;
        QJsonObject op{{"kind","card"},{"id",id},{"seq",++seq},{"recordedMs",QDateTime::currentMSecsSinceEpoch()},{"card",metadata}};
        apply(s, op); pending.append(op); changedCards = true;
    }
    if (!changedCards) return;
    s["seq"] = seq; s["pending"] = pending;
    write(key, s); sync();
}

void Watchlist::hideContinue(const QString &id, qint64 at)
{
    if (id.isEmpty() || at <= 0 || hidden().value(id).toLongLong() >= at) return;
    queue({{"kind","hidden"},{"id",id},{"on",true},{"at",at}});
}
void Watchlist::dismiss(const QString &id, bool on)
{
    if (!id.isEmpty()) queue({{"kind","dismissed"},{"id",id},{"on",on},{"at",QDateTime::currentMSecsSinceEpoch()}});
}
void Watchlist::setShelfOrder(const QStringList &order)
{
    if (shelfOrder() != order) queue({{"kind","shelves"},{"id","home"},{"order",QJsonArray::fromStringList(order)}});
}

void Watchlist::sync()
{
    const QString base = umpGatewayBase();
    if (busy_ || base.isEmpty() || umpGatewayDown()) return;
    const auto key = scope();
    const auto old = state(key);
    const auto pending = old.value("pending").toArray();
    QJsonArray ops;
    for (qsizetype i = 0; i < std::min<qsizetype>(pending.size(), 200); ++i) ops.append(pending.at(i));
    const QString path = KidsMode::activeNow() ? QStringLiteral("/api/kids/library") : QStringLiteral("/api/viewer/library");
    QNetworkRequest req(QUrl(base + path));
    applyGatewayAuth(req);
    req.setTransferTimeout(7000);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    busy_ = true;
    auto *reply = network_.post(req, QJsonDocument(QJsonObject{{"device",device_},{"ops",ops}}).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, key, reply] {
        reply->deleteLater();
        busy_ = false;
        if (key != scope()) { sync(); return; }
        if (reply->error() != QNetworkReply::NoError) return;
        auto next = QJsonDocument::fromJson(reply->readAll()).object();
        if (!next.value("ids").isArray() || !next.value("ack").isDouble()) return;
        auto current = state(key);
        auto ack = next.take("ack").toInteger();
        next["seq"] = std::max(current.value("seq").toInteger(), ack);
        QJsonArray remaining;
        for (const auto &op : current.value("pending").toArray()) {
            if (op.toObject().value("seq").toInteger() <= ack) continue;
            remaining.append(op);
            apply(next, op.toObject());
        }
        next["pending"] = remaining;
        if (next != current) { write(key, next); emit changed(); }
        if (!remaining.isEmpty()) QTimer::singleShot(0, this, &Watchlist::sync);
    });
}
