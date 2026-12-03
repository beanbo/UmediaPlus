#pragma once
#include "KidsMode.h"
#include <QObject>
#include <QSettings>
#include <QUrl>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class MusicQueue : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QVariantList upcoming READ upcoming NOTIFY changed)
public:
    using QObject::QObject;
    QVariantList upcoming() const { return settings_.value(root()+"next").toList(); }
    Q_INVOKABLE void enqueue(const QVariantMap &track) {
        if (KidsMode::activeNow() || track.value("id").toString().isEmpty()) return;
        auto list=upcoming();
        list.append(track);
        settings_.setValue(root()+"next",list); settings_.sync(); emit changed();
    }
    Q_INVOKABLE QVariantMap advance(const QVariantMap &resume, bool inserted) {
        if (KidsMode::activeNow()) return {};
        const auto key=root();
        auto list=upcoming();
        if (list.isEmpty()) {
            if (!inserted) return {};
            auto next=settings_.value(key+"resume").toMap();
            settings_.remove(key+"resume"); settings_.sync();
            return next;
        }
        if (!inserted) settings_.setValue(key+"resume",resume);
        auto next=list.takeFirst().toMap();
        next["insertedTrack"]=true;
        settings_.setValue(key+"next",list); settings_.sync(); emit changed();
        return next;
    }
    Q_INVOKABLE QVariantMap saved(const QString &id) const {
        return settings_.value(root()+"album/"+QUrl::toPercentEncoding(id)).toMap();
    }
    Q_INVOKABLE void save(const QString &id, const QVariantMap &state) {
        if (id.isEmpty() || KidsMode::activeNow()) return;
        const auto key=root()+"album/"+QUrl::toPercentEncoding(id);
        if (settings_.value(key).toMap()==state) return;
        settings_.setValue(key,state);
        settings_.sync();
    }
signals:
    void changed();
private:
    QString root() const {
        return QStringLiteral("musicQueue/") + QUrl::toPercentEncoding(settings_.value("profileName",QStringLiteral("Зритель")).toString()) + "/";
    }
    mutable QSettings settings_;
};
