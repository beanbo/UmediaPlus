#pragma once
// Gateway audio helpers for MusicPlayerScreen and PlayerScreen:
//   * AudioTools.fetchLyrics(title, artist, album, durationSec, cb(ok, data, error))
//       -> GET /api/lyrics (LRCLIB synced LRC / plain lyrics, cached on gateway; allowed in kids mode)
//   * AudioTools.recognizeTrack(params, cb(ok, data, error))
//       -> POST /api/recognize (digital-stream Shazam via gateway PyAV + shazamio; enriched with YT Music)
//   * AudioTools.proxyImg(url)
//       -> rewrites https cover URLs to <gateway>/api/img?u=... so desktop Qt without OpenSSL renders them
#include <QJSEngine>
#include <QJSValue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QObject>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

#include "GatewayAuth.h"

class AudioTools : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(AudioTools)
    QML_SINGLETON
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)
public:
    explicit AudioTools(QObject *parent = nullptr) : QObject(parent) {}

    bool available() const { return !umpGatewayBase().isEmpty(); }
    Q_INVOKABLE void refresh() { emit availableChanged(); }

signals:
    void availableChanged();

public:

    Q_INVOKABLE QString proxyImg(const QString &url) const {
        const QString u = url.trimmed();
        if (u.isEmpty()) return {};
        const QString base = umpGatewayBase();
        if (base.isEmpty()) return u;
        if (u.startsWith(base + QStringLiteral("/api/img"))) return u;
        if (u.startsWith(QStringLiteral("/api/img"))) return base + u;
        if (u.startsWith(QStringLiteral("http://")) || u.startsWith(QStringLiteral("https://")))
            return base + QStringLiteral("/api/img?u=") + QString::fromLatin1(QUrl::toPercentEncoding(u));
        return u;
    }

    Q_INVOKABLE void fetchLyrics(const QString &title, const QString &artist,
                                 const QString &album, int durationSec,
                                 const QJSValue &callback) {
        const QString base = umpGatewayBase();
        if (base.isEmpty()) {
            QTimer::singleShot(0, this, [this, callback] {
                answer(callback, false, QVariant(), QStringLiteral("Тексты песен работают через шлюз на ПК"));
            });
            return;
        }
        const QString t = title.trimmed();
        if (t.isEmpty()) {
            QTimer::singleShot(0, this, [this, callback] {
                answer(callback, false, QVariant(), QStringLiteral("Неизвестный трек"));
            });
            return;
        }
        QUrl url(base + QStringLiteral("/api/lyrics"));
        QString qs = QStringLiteral("title=") + QString::fromLatin1(QUrl::toPercentEncoding(t));
        const QString a = artist.trimmed();
        if (!a.isEmpty()) qs += QStringLiteral("&artist=") + QString::fromLatin1(QUrl::toPercentEncoding(a));
        const QString al = album.trimmed();
        if (!al.isEmpty()) qs += QStringLiteral("&album=") + QString::fromLatin1(QUrl::toPercentEncoding(al));
        if (durationSec > 0) qs += QStringLiteral("&duration=") + QString::number(durationSec);
        url.setQuery(qs, QUrl::TolerantMode);

        QNetworkRequest req(url);
        applyGatewayAuth(req);
        req.setTransferTimeout(15000);
        QNetworkReply *reply = m_nam.get(req);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, callback] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (status == 200 && doc.isObject()) {
                answer(callback, true, doc.toVariant(), QString());
                return;
            }
            QString err = doc.isObject() ? doc.object().value(QStringLiteral("error")).toString() : QString();
            if (err.isEmpty()) {
                err = status > 0 ? QStringLiteral("Не удалось загрузить текст (%1)").arg(status)
                                 : QStringLiteral("Шлюз на ПК не отвечает");
            }
            answer(callback, false, QVariant(), err);
        });
    }

    Q_INVOKABLE void recognizeTrack(const QVariantMap &params, const QJSValue &callback) {
        const QString base = umpGatewayBase();
        if (base.isEmpty()) {
            QTimer::singleShot(0, this, [this, callback] {
                answer(callback, false, QVariant(), QStringLiteral("Распознавание треков работает через шлюз на ПК"));
            });
            return;
        }
        QUrl url(base + QStringLiteral("/api/recognize"));
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        applyGatewayAuth(req);
        req.setTransferTimeout(32000);
        const QByteArray payload = QJsonDocument(QJsonObject::fromVariantMap(params)).toJson(QJsonDocument::Compact);
        QNetworkReply *reply = m_nam.post(req, payload);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, callback] {
            reply->deleteLater();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll());
            if (status == 200 && doc.isObject()) {
                QVariantMap data = doc.object().toVariantMap();
                const QString rawCover = data.value(QStringLiteral("cover")).toString();
                data.insert(QStringLiteral("rawCover"), rawCover);
                if (!rawCover.isEmpty())
                    data.insert(QStringLiteral("cover"), proxyImg(rawCover));
                const QString ytPoster = data.value(QStringLiteral("ytMusicPoster")).toString();
                if (!ytPoster.isEmpty())
                    data.insert(QStringLiteral("ytMusicPoster"), proxyImg(ytPoster));
                answer(callback, true, data, QString());
                return;
            }
            QString err = doc.isObject() ? doc.object().value(QStringLiteral("error")).toString() : QString();
            if (err.isEmpty()) {
                err = status == 403 ? QStringLiteral("Недоступно в этом режиме")
                    : status == 429 ? QStringLiteral("Уже распознаю трек, подождите секунду…")
                    : status > 0    ? QStringLiteral("Не удалось распознать трек (%1)").arg(status)
                                    : QStringLiteral("Шлюз на ПК не отвечает");
            }
            answer(callback, false, QVariant(), err);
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
