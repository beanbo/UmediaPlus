#pragma once
#include "ClientIdentity.h"
#include "GatewayAuth.h"
#include "config.h"
#include "DebugRelay.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QProcess>
#include <QSettings>
#include <QTimer>
#include <QtQml/qqmlregistration.h>
#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#endif

class Updater : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(QString buildLabel READ buildLabel CONSTANT)
    Q_PROPERTY(QStringList deviceBuilds READ deviceBuilds NOTIFY changed)
    Q_PROPERTY(bool available READ available CONSTANT)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY changed)
    Q_PROPERTY(int offeredVersion READ offeredVersion NOTIFY changed)
    Q_PROPERTY(int currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(bool restarting READ restarting NOTIFY changed)   // restart() pressed: the app is going away
public:
    QString buildLabel() const { return QStringLiteral(UMP_VERSION_NAME " · " UMP_BUILD_ID " · " UMP_BUILT_AT); }
    QStringList deviceBuilds() const { return m_deviceBuilds; }
    Q_INVOKABLE void refreshBuilds() {
        const auto base = umpGatewayBase();
        if (base.isEmpty() || m_buildCheck) return;
        QNetworkRequest req(QUrl(base + QStringLiteral("/api/builds")));
        applyGatewayAuth(req); req.setTransferTimeout(4000);
        m_buildCheck = true;
        auto *r = m_nam.get(req);
        connect(r, &QNetworkReply::finished, this, [this,r] {
            r->deleteLater(); m_buildCheck = false;
            QStringList result;
            const auto d = QJsonDocument::fromJson(r->readAll()).object();
            const auto gw = d.value("gateway").toObject();
            if (gw.contains("build")) result << tr("Шлюз · %1 · %2").arg(gw.value("build").toString(),gw.value("builtAt").toString());
            for (const auto &v : d.value("devices").toArray()) {
                const auto dev = v.toObject();
                result << tr("%1 · %2 · %3 · %4").arg(dev.value("platform").toString() == "tv" ? tr("ТВ") : tr("ПК"),
                                                       dev.value("version").toString(),dev.value("build").toString(),dev.value("builtAt").toString());
            }
            if (result != m_deviceBuilds) { m_deviceBuilds = result; emit changed(); }
        });
    }
    explicit Updater(QObject *parent = nullptr) : QObject(parent) {}

    bool available() const
    {
#ifdef Q_OS_ANDROID
        return true;
#else
        return false;
#endif
    }
    bool busy() const { return false; }
    QString status() const { return m_status; }
    bool updateAvailable() const { return false; }
    int offeredVersion() const { return 0; }
    int currentVersion() const { return UMP_VERSION_CODE; }
    bool restarting() const { return m_restarting; }

    Q_INVOKABLE void update() {
        const bool opened = QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/beanbo/UmediaPlus/releases/latest")));
        setStatus(opened ? QStringLiteral("Открыта страница публичного релиза")
                         : QStringLiteral("Скачайте APK на github.com/beanbo/UmediaPlus/releases"));
    }

    Q_INVOKABLE void restart()
    {
        if (m_restarting) return;
        m_restarting = true;
        emit changed();
        UmpDebug::mark(QStringLiteral("restart by Settings"));
        QSettings().sync();
        QTimer::singleShot(400, this, [] {
#ifdef Q_OS_ANDROID
            QJniObject ctx = QNativeInterface::QAndroidApplication::context();
            QJniObject::callStaticMethod<void>("org/umediaplus/UmpActivity", "restart",
                                               "(Landroid/content/Context;)V", ctx.object());
            QJniEnvironment().checkAndClearExceptions();   // only back here when the launch intent was missing
#else
            QStringList args = QCoreApplication::arguments();
            if (!args.isEmpty()) args.removeFirst();
            if (QProcess::startDetached(QCoreApplication::applicationFilePath(), args, QDir::currentPath()))
                QCoreApplication::quit();
#endif
        });
    }

signals:
    void changed();

private:
    void setStatus(const QString &message) { m_status = message; emit changed(); }
    bool m_restarting = false;
    QString m_status;
    QStringList m_deviceBuilds;
    bool m_buildCheck = false;
    QNetworkAccessManager m_nam;
};
