#include "Wanted.h"

#include "GatewayAuth.h"

#include <QJsonDocument>
#include <QDateTime>
#include <QLocale>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace {

// The gateway's reason ({"error": "…"}) from a failed reply, else Qt's.
QString errorOf(QNetworkReply *reply, const QByteArray &body)
{
    const QString msg = QJsonDocument::fromJson(body).object().value(QStringLiteral("error")).toString();
    if (!msg.isEmpty())
        return msg;
    if (reply->error() == QNetworkReply::OperationCanceledError || reply->error() == QNetworkReply::TimeoutError)
        return QStringLiteral("ПК не ответил");
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() > 0 ? reply->errorString()
                                                                                    : QStringLiteral("ПК недоступен");
}

} // namespace

Wanted::Wanted(QObject *parent) : QObject(parent)
{
    m_nam = new QNetworkAccessManager(this);
    m_poll = new QTimer(this);
    m_poll->setInterval(2000);
    connect(m_poll, &QTimer::timeout, this, &Wanted::refresh);
    // The first read a little after startup: the title pages want the list, the first frame does not.
    QTimer::singleShot(4000, this, &Wanted::refresh);
}

QString Wanted::base() const { return umpGatewayBase(); }

int Wanted::activeCount() const
{
    int n = 0;
    for (const QVariant &v : m_items) {
        const QString st = v.toMap().value(QStringLiteral("state")).toString();
        if (st == QLatin1String("starting") || st == QLatin1String("downloading"))
            ++n;
    }
    return n;
}

void Wanted::setWatching(bool on)
{
    if (m_watching == on)
        return;
    m_watching = on;
    emit watchingChanged();
    if (on) {
        refresh();
        m_poll->start();
    } else {
        m_poll->stop();
    }
}

QVariantMap Wanted::item(const QString &id) const
{
    for (const QVariant &v : m_items) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString() == id)
            return m;
    }
    return {};
}

QString Wanted::hddStatusText() const
{
    if (m_hddState == QLatin1String("checking")) return tr("Проверяем папку медиатеки…");
    if (m_hddState != QLatin1String("unavailable")) return m_scanMessage;
    QString text = tr("Сетевая папка недоступна");
    if (m_lastDiskSuccess > 0) text += tr(" · последнее чтение %1").arg(
        QLocale().toString(QDateTime::fromMSecsSinceEpoch(m_lastDiskSuccess), QLocale::ShortFormat));
    return text;
}

void Wanted::checkDisk()
{
    m_retryDisk = true;
    refresh();
    QTimer::singleShot(1500, this, &Wanted::refresh);
}

void Wanted::refresh()
{
    const QString b = base();
    if (b.isEmpty() || m_inFlight)
        return;
    if (umpGatewayDown()) {
        if (m_reachable) { m_reachable = false; emit changed(); }
        return;
    }
    m_inFlight = true;
    const QString path = m_retryDisk ? QStringLiteral("/api/wanted?checkDisk=1") : QStringLiteral("/api/wanted");
    m_retryDisk = false;
    QNetworkRequest req(QUrl(b + path));
    applyGatewayAuth(req);
    req.setTransferTimeout(6000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        m_inFlight = false;
        umpGatewayReport(umpReplyReachedGateway(reply));
        if (reply->error() != QNetworkReply::NoError) {
            if (m_reachable) { m_reachable = false; emit changed(); }
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
        if (doc.isObject())
            adopt(doc.object().toVariantMap());
    });
}

void Wanted::adopt(const QVariantMap &reply)
{
    const QVariantList items = reply.value(QStringLiteral("items")).toList();
    QSet<QString> ids, withSource;
    bool arrived = false;
    for (const QVariant &v : items) {
        const QVariantMap m = v.toMap();
        const QString id = m.value(QStringLiteral("id")).toString();
        ids.insert(id);
        // A source = the gateway's catalog plays it now: the rebuild after its download has published, or
        // the umedia film matcher found it on umedia. Seen turning so while this app runs: the catalog on
        // screen is behind — say so.
        if (!m.value(QStringLiteral("source")).toString().isEmpty()) {
            withSource.insert(id);
            if (m_loaded && !m_withSource.contains(id))
                arrived = true;
        }
    }
    const QVariantMap hdd = reply.value(QStringLiteral("hdd")).toMap();
    m_items = items;
    m_ids = ids;
    m_withSource = withSource;
    m_hddConfigured = hdd.value(QStringLiteral("configured")).toBool();
    m_hddDir = hdd.value(QStringLiteral("dir")).toString();
    m_freeAfter = hdd.value(QStringLiteral("freeAfterQueue"),-1).toDouble();
    m_reserved = hdd.value(QStringLiteral("reservedBytes"),0).toDouble();
    m_scanMessage = hdd.value(QStringLiteral("indexing")).toBool() ? tr("Идёт индексация HDD · %1 файлов").arg(hdd.value(QStringLiteral("scanFiles")).toInt()) :
        !hdd.value(QStringLiteral("scanError")).toString().isEmpty() ? tr("Обход HDD прерван · сохранён предыдущий каталог") : QString();
    m_hddFree = hdd.value(QStringLiteral("freeBytes"), -1).toDouble();
    m_hddState = hdd.value(QStringLiteral("state")).toString();
    m_lastDiskSuccess = hdd.value(QStringLiteral("lastSuccessMs")).toLongLong();
    m_loaded = true;
    m_reachable = true;
    emit changed();
    if (arrived)
        emit libraryUpdated();
}

void Wanted::post(const QString &path, const QVariantMap &body, const QString &id, bool refreshAfter)
{
    const QString b = base();
    if (b.isEmpty()) {
        QTimer::singleShot(0, this, [this, id] { emit actionDone(id, false, QStringLiteral("ПК-шлюз не настроен")); });
        return;
    }
    QNetworkRequest req(QUrl(b + path));
    applyGatewayAuth(req);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setTransferTimeout(10000);
    QNetworkReply *reply = m_nam->post(req, QJsonDocument(QJsonObject::fromVariantMap(body)).toJson(QJsonDocument::Compact));
    connect(reply, &QNetworkReply::finished, this, [this, reply, id, refreshAfter] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        const QByteArray raw = reply->readAll();
        const bool ok = reply->error() == QNetworkReply::NoError;
        emit actionDone(id, ok, ok ? QString() : errorOf(reply, raw));
        // Either way the gateway's list is the truth: an optimistic change it refused is put back by it.
        if (refreshAfter || !ok)
            QTimer::singleShot(0, this, &Wanted::refresh);
    });
}

void Wanted::add(const QVariantMap &t)
{
    const QString id = t.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        return;
    if (!has(id)) {   // on screen at once; the gateway's answer confirms (or takes it back)
        QVariantMap it;
        for (const char *k : {"title", "origTitle", "year", "type", "poster", "imdbId"})
            if (t.contains(QLatin1String(k))) it.insert(QLatin1String(k), t.value(QLatin1String(k)));
        it.insert(QStringLiteral("id"), id);
        it.insert(QStringLiteral("state"), QStringLiteral("wanted"));
        m_items.append(it);
        m_ids.insert(id);
        emit changed();
    }
    QVariantMap body{{QStringLiteral("id"), id}};
    for (const char *k : {"title", "origTitle", "poster", "imdbId", "type"}) {
        const QString v = t.value(QLatin1String(k)).toString();
        if (!v.isEmpty()) body.insert(QLatin1String(k), v);
    }
    if (const int y = t.value(QStringLiteral("year")).toInt(); y > 0)
        body.insert(QStringLiteral("year"), y);
    post(QStringLiteral("/api/wanted"), body, id, true);
}

void Wanted::remove(const QString &id)
{
    if (id.isEmpty())
        return;
    for (int i = 0; i < m_items.size(); ++i)
        if (m_items[i].toMap().value(QStringLiteral("id")).toString() == id) {
            m_items.removeAt(i);
            break;
        }
    m_ids.remove(id);
    m_withSource.remove(id);
    emit changed();
    post(QStringLiteral("/api/wanted"), {{QStringLiteral("id"), id}, {QStringLiteral("remove"), true}}, id, true);
}

void Wanted::toggle(const QVariantMap &title)
{
    const QString id = title.value(QStringLiteral("id")).toString();
    if (has(id)) remove(id);
    else add(title);
}

void Wanted::requestReleases(const QString &id)
{
    const QString b = base();
    if (b.isEmpty() || id.isEmpty()) {
        QTimer::singleShot(0, this, [this, id] { emit releasesReady(id, QStringLiteral("error"), {}); });
        return;
    }
    // Encoded by hand: a raw umedia ref as an id carries its own ?, = and &.
    const QUrl url = QUrl::fromEncoded((b + QStringLiteral("/api/wanted/releases?id=")).toUtf8()
                                       + QUrl::toPercentEncoding(id));
    QNetworkRequest req(url);
    applyGatewayAuth(req);
    // Two Jackett sweeps run in parallel on the gateway, each 10-30 s against a slow tracker.
    req.setTransferTimeout(90000);
    QNetworkReply *reply = m_nam->get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, id] {
        reply->deleteLater();
        umpGatewayReport(umpReplyReachedGateway(reply));
        const QByteArray raw = reply->readAll();
        if (reply->error() != QNetworkReply::NoError) {
            emit actionDone(id, false, errorOf(reply, raw));
            emit releasesReady(id, QStringLiteral("error"), {});
            return;
        }
        const QVariantMap m = QJsonDocument::fromJson(raw).object().toVariantMap();
        emit releasesReady(id, m.value(QStringLiteral("status")).toString(), m.value(QStringLiteral("items")).toList());
    });
}

void Wanted::download(const QString &id, const QString &link, const QString &release)
{
    post(QStringLiteral("/api/wanted/download"),
         {{QStringLiteral("id"), id}, {QStringLiteral("link"), link}, {QStringLiteral("release"), release},{QStringLiteral("preview"),true}}, id, true);
}

void Wanted::jobAction(const QString &id,const QString &action,const QString &jobId)
{
    if (action=="pause" || action=="resume" || action=="confirm")
        post(QStringLiteral("/api/wanted/")+action,{{QStringLiteral("id"),id},{QStringLiteral("jobId"),jobId}},id,true);
}

void Wanted::cancel(const QString &id)
{
    post(QStringLiteral("/api/wanted/cancel"), {{QStringLiteral("id"), id}}, id, true);
}
