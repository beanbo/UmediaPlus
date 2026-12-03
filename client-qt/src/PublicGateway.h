#pragma once
#include "GatewayAuth.h"
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QtQml/qqmlregistration.h>

class PublicGateway : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit PublicGateway(QObject *parent = nullptr) : QObject(parent) {
        net.setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }
    Q_INVOKABLE void pair(const QString &address, const QString &pin) {
        const QHostAddress ip(address.trimmed());
        if (ip.protocol() != QAbstractSocket::IPv4Protocol || pin.trimmed().isEmpty()) {
            emit paired(false, "Введите IPv4-адрес и код из окна на компьютере."); return;
        }
        const QString host = ip.toString();
        QNetworkRequest req(QUrl(umpGatewayOrigin(host) + "/api/public/status"));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
        req.setRawHeader("X-UMP-Token", pin.trimmed().toUtf8());
        req.setTransferTimeout(6000);
        auto *reply = net.get(req);
        connect(reply,&QNetworkReply::finished,this,[=,this] {
            reply->deleteLater();
            const auto o = QJsonDocument::fromJson(reply->readAll()).object();
            if (reply->error() != QNetworkReply::NoError || o.value("app") != "UmediaPlus" || o.value("protocol").toInt() != 1) {
                emit paired(false,reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 401
                    ? "Код не подошёл. Сверьте его с окном на ПК." : "Шлюз не ответил. Проверьте адрес, сеть и брандмауэр ПК.");
                return;
            }
            QSettings s; s.setValue("serverIp",host); s.setValue("gatewayToken",pin.trimmed());
            s.setValue("mediaToken",o.value("mediaToken").toString());
            s.setValue("publicTmdb",o.value("tmdb").toBool()); s.setValue("useGateway",true);
            s.setValue("directMode","auto"); s.sync(); umpGatewayReport(true);
            emit paired(true,QString("ПК подключён. Трой %1. TMDB %2.").arg(o.value("troy").toBool()?"включён":"без ключа",
                o.value("tmdb").toBool()?"включён":"без ключа"));
        });
    }
    Q_INVOKABLE void ask(const QVariantList &messages) {
        if (umpGatewayBase().isEmpty()) { emit answered(false,"Сначала подключите ПК в этом окне."); return; }
        QNetworkRequest req(QUrl(umpGatewayBase() + "/api/public/troy"));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
        req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
        req.setTransferTimeout(55000);
        applyGatewayAuth(req);
        const QJsonObject body{{"messages",QJsonArray::fromVariantList(messages)}};
        auto *reply = net.post(req,QJsonDocument(body).toJson(QJsonDocument::Compact));
        connect(reply,&QNetworkReply::finished,this,[this,reply] {
            const auto o = QJsonDocument::fromJson(reply->readAll()).object();
            reply->deleteLater();
            const QString answer = o.value("answer").toString();
            if (reply->error() == QNetworkReply::NoError && !answer.isEmpty()) emit answered(true,answer);
            else emit answered(false,o.value("error").toString("Шлюз не ответил. Проверьте окно на компьютере."));
        });
    }
signals:
    void paired(bool ok, const QString &message);
    void answered(bool ok, const QString &message);
private:
    QNetworkAccessManager net;
};
