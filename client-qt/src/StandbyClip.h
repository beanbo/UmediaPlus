#pragma once
#include "GatewayAuth.h"
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QtQml/qqmlregistration.h>

class StandbyClip : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    using QObject::QObject;
    Q_INVOKABLE QUrl local() const {
        const auto path = localPath();
        if (!QFileInfo::exists(path)) {
            QFile resource(QStringLiteral(":/assets/standby.mp4"));
            QSaveFile file(path);
            if (!resource.open(QIODevice::ReadOnly) || !file.open(QIODevice::WriteOnly)) return {};
            const auto body = resource.readAll();
            if (file.write(body) != body.size() || !file.commit()) return {};
            QSettings().remove("saver/standbyHash");
        }
        return QUrl::fromLocalFile(path);
    }

    Q_INVOKABLE void refresh(const QString &sha) {
        const auto base = umpGatewayBase();
        if (busy_ || base.isEmpty() || sha.size() != 64 || QByteArray::fromHex(sha.toLatin1()).size() != 32) return;
        if (QFileInfo::exists(localPath()) && QSettings().value("saver/standbyHash").toString() == sha) return;
        QNetworkRequest req(QUrl(base + QStringLiteral("/local/.saver/standby.mp4")));
        applyGatewayAuth(req); req.setTransferTimeout(10000);
        auto *reply = network_.get(req);
        busy_ = true;
        reply->setReadBufferSize(65536);
        connect(reply,&QNetworkReply::readyRead,this,[this,reply] {
            body_.append(reply->readAll());
            if (body_.size() > maxBytes) reply->abort();
        });
        connect(reply,&QNetworkReply::finished,this,[this,reply,sha] {
            reply->deleteLater(); busy_ = false;
            QByteArray bytes=std::move(body_); body_.clear(); bytes.append(reply->readAll());
            if (reply->error()!=QNetworkReply::NoError || bytes.size()<12 || bytes.size()>maxBytes ||
                bytes.mid(4,4)!="ftyp" || QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()!=sha.toLatin1()) return;
            QSaveFile file(localPath());
            if (file.open(QIODevice::WriteOnly) && file.write(bytes)==bytes.size() && file.commit())
                QSettings().setValue("saver/standbyHash",sha);
        });
    }
private:
    static constexpr int maxBytes = 8 * 1024 * 1024;
    static QString localPath() {
        auto d=qEnvironmentVariable("UMP_CACHE_DIR");
        if (d.isEmpty()) d=QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(d); return QDir(d).filePath("standby.mp4");
    }
    QNetworkAccessManager network_;
    QByteArray body_;
    bool busy_=false;
};
