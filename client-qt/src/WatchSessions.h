#pragma once
#include <QObject>
#include <QHash>
#include <QVariantMap>
#include <algorithm>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSettings>
#include <QTimer>
#include <QUuid>
#include <QtQml/qqmlregistration.h>
#include "GatewayAuth.h"

class WatchSessions : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit WatchSessions(QObject *parent = nullptr) : QObject(parent) {
        pending_ = QJsonDocument::fromJson(settings_.value("watchSessionOutbox").toByteArray()).object();
        clock_.start();
        timer_.setInterval(20000);
        connect(&timer_, &QTimer::timeout, this, &WatchSessions::flush);
        timer_.start();
        QTimer::singleShot(3000, this, &WatchSessions::flush);
    }

    Q_INVOKABLE QString begin() const { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
    Q_INVOKABLE void record(const QString &session, const QVariantMap &info, bool playing, bool finish = false) {
        if (session.isEmpty() || info.value("id").toString().isEmpty()) return;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        auto &view = active_[session];
        auto row = QJsonObject::fromVariantMap(info);
        const auto elapsed = clock_.elapsed();
        if (!view.started) view.started = now;
        if (view.playing) view.watched += std::clamp<qint64>(elapsed - view.lastTick, 0, 15000);
        view.lastTick = elapsed;
        view.playing = playing;
        row["session"] = session;
        row["startMs"] = view.started;
        row["endMs"] = std::max(now, view.started);
        row["watchedMs"] = view.watched; row["closed"] = finish;
        row["rev"] = ++view.rev;
        view.last = row;
        pending_.insert(session, row);
        persist();
        if (finish) { active_.remove(session); flush(); }
    }
    Q_INVOKABLE void end(const QString &session) {
        const auto it = active_.constFind(session);
        if (it != active_.constEnd()) record(session, it->last.toVariantMap(), false, true);
    }
private:
    struct Active { QJsonObject last; qint64 started=0, lastTick=0, watched=0, rev=0; bool playing=false; };
    void persist() { settings_.setValue("watchSessionOutbox", QJsonDocument(pending_).toJson(QJsonDocument::Compact)); }

    void flush() {
        const auto base = umpGatewayBase();
        if (inFlight_ || pending_.isEmpty() || base.isEmpty() || umpGatewayDown()) return;
        const auto activeProfile = settings_.value("profileName", QStringLiteral("Зритель")).toString();
        QJsonArray batch;
        for (auto it=pending_.constBegin(); it!=pending_.constEnd() && batch.size()<32; ++it) {
            const auto row = it.value().toObject();
            if (row.value("profile").toString() == activeProfile) batch.append(row);
        }
        if (batch.isEmpty()) return;
        QNetworkRequest req(QUrl(base + QStringLiteral("/api/progress/sessions")));
        applyGatewayAuth(req); req.setTransferTimeout(8000);
        req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        inFlight_ = true;
        auto *reply = network_.post(req, QJsonDocument(batch).toJson(QJsonDocument::Compact));
        connect(reply, &QNetworkReply::finished, this, [this,batch,reply] {
            reply->deleteLater(); inFlight_ = false;
            if (reply->error() != QNetworkReply::NoError || !QJsonDocument::fromJson(reply->readAll()).object().value("ok").toBool()) return;
            for (const auto &v : batch) {
                const auto row = v.toObject();
                const auto key = row.value("session").toString();
                if (pending_.value(key).toObject().value("rev") == row.value("rev")) pending_.remove(key);
            }
            persist();
            if (batch.size()==32) QTimer::singleShot(0,this,&WatchSessions::flush);
        });
    }
    QSettings settings_;
    QJsonObject pending_;
    QHash<QString,Active> active_;
    QElapsedTimer clock_;
    QNetworkAccessManager network_;
    QTimer timer_;
    bool inFlight_=false;
};
