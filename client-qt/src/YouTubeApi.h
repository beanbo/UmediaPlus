#pragma once
// The YouTube tab's line to the gateway (docs/25-youtube.md): YouTube.get("search", {q: "…"}, cb) asks
// GET <gateway>/api/youtube/search?q=… and calls cb(ok, data, error) on the GUI thread — data is the
// parsed JSON answer (a page, a video), error a line to show. Metadata only: playing a video goes the
// ordinary way (the "ytv_<id>" card → /api/streams), never through here. Without a gateway every call
// answers ok:false at once — YouTube needs the PC (InnerTube + yt-dlp live there).
#include <QCryptographicHash>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "GatewayAuth.h"

class YouTubeApi : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(YouTube)
    QML_SINGLETON
    Q_PROPERTY(bool available READ available CONSTANT)
public:
    explicit YouTubeApi(QObject *parent = nullptr) : QObject(parent) {}

    bool available() const { return !umpGatewayBase().isEmpty(); }

    // path: "search" | "home" | "subs" | "channel" | "playlist" | "video" | "related" | "status".
    Q_INVOKABLE void get(const QString &path, const QVariantMap &query, const QJSValue &callback) {
        const QString base = umpGatewayBase();
        if (base.isEmpty()) { answer(callback, false, QVariant(), QStringLiteral("YouTube работает через шлюз на ПК")); return; }
        QUrl url(base + QStringLiteral("/api/youtube/") + path);
        // Encoded by hand: a continuation token carries "%3D" and "=" of its own, which QUrlQuery would
        // take for encoding and pass through as is.
        QString qs;
        for (auto it = query.constBegin(); it != query.constEnd(); ++it) {
            const QString v = it.value().toString();
            if (v.isEmpty()) continue;
            if (!qs.isEmpty()) qs += QLatin1Char('&');
            qs += it.key() + QLatin1Char('=') + QString::fromLatin1(QUrl::toPercentEncoding(v));
        }
        if (!qs.isEmpty()) url.setQuery(qs, QUrl::TolerantMode);
        QNetworkRequest req(url);
        applyGatewayAuth(req);
        req.setTransferTimeout(20000);
        QNetworkReply *reply = m_nam.get(req);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, callback] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (status == 200 && doc.isObject()) { answer(callback, true, doc.toVariant(), QString()); return; }
            QString err = doc.isObject() ? doc.object().value(QStringLiteral("error")).toString() : QString();
            if (err.isEmpty()) err = status > 0 ? QStringLiteral("YouTube не ответил (%1)").arg(status)
                                                : QStringLiteral("Шлюз на ПК не отвечает");
            answer(callback, false, QVariant(), err);
        });
    }

    Q_INVOKABLE void sponsorSegments(const QString &videoId, const QJSValue &callback) {
        static const QRegularExpression idPattern(QStringLiteral("\\A[A-Za-z0-9_-]{11}\\z"));
        if (!idPattern.match(videoId).hasMatch()) {
            QTimer::singleShot(0, this, [this, callback] {
                answer(callback, false, QVariant(), QStringLiteral("Не удалось определить ролик YouTube"));
            });
            return;
        }
        // SponsorBlock's hash lookup sends just a four-character prefix. Keep only the requested video locally.
        const QByteArray prefix = QCryptographicHash::hash(videoId.toLatin1(), QCryptographicHash::Sha256).toHex().left(4);
        const QUrl url(QStringLiteral("https://sponsor.ajay.app/api/skipSegments/") + QString::fromLatin1(prefix)
                       + QStringLiteral("?category=sponsor&category=selfpromo&actionType=skip"));
        QNetworkReply *reply = m_nam.get(QNetworkRequest(url));
        QTimer::singleShot(4000, reply, &QNetworkReply::abort);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, videoId, callback] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (status == 404) {
                answer(callback, true, QVariantList(), QString());
                return;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (reply->error() != QNetworkReply::NoError || status != 200 || !doc.isArray()) {
                answer(callback, false, QVariant(), QStringLiteral("Не удалось загрузить метки рекламы"));
                return;
            }
            const QJsonArray videos = doc.array();
            for (const QJsonValue &value : videos) {
                const QJsonObject video = value.toObject();
                if (video.value(QStringLiteral("videoID")).toString() == videoId) {
                    answer(callback, true, video.value(QStringLiteral("segments")).toArray().toVariantList(), QString());
                    return;
                }
            }
            answer(callback, true, QVariantList(), QString());
        });
    }

private:
    QNetworkAccessManager m_nam;

    void answer(QJSValue cb, bool ok, const QVariant &data, const QString &error) {
        if (!cb.isCallable()) return;
        QJSEngine *eng = qjsEngine(this);
        if (!eng) return;
        cb.call({QJSValue(ok), eng->toScriptValue(data), QJSValue(error)});
    }
};
