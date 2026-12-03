#pragma once
#include <QObject>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSettings>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class Watchlist : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    explicit Watchlist(QObject *parent = nullptr);
    Q_INVOKABLE QStringList ids() const;
    Q_INVOKABLE bool has(const QString &id) const;
    Q_INVOKABLE QVariantMap card(const QString &id) const;
    Q_INVOKABLE void toggle(const QString &id, const QVariantMap &card = {});
    Q_INVOKABLE void sync();
    Q_INVOKABLE void rememberCards(const QVariantList &cards);
    Q_INVOKABLE QVariantMap hidden() const;
    Q_INVOKABLE void hideContinue(const QString &id, qint64 at);
    Q_INVOKABLE QVariantMap dismissedTitles() const;
    Q_INVOKABLE void dismiss(const QString &id, bool on = true);
    Q_INVOKABLE QStringList shelfOrder() const;
    Q_INVOKABLE void setShelfOrder(const QStringList &order);
signals:
    void changed();
private:
    QString scope() const;
    QJsonObject state(const QString &key) const;
    void write(const QString &key, const QJsonObject &s) const;
    void queue(QJsonObject op);
    static void apply(QJsonObject &s, const QJsonObject &op);
    mutable QSettings settings_;
    mutable QString cachedKey_;
    mutable QJsonObject cachedState_;
    QNetworkAccessManager network_;
    QString device_;
    bool busy_ = false;
};
