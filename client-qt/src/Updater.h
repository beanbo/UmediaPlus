#include <QDesktopServices>
#pragma once
#include "ClientIdentity.h"
#include "GatewayAuth.h"
// Debug-build OTA updater: the "Обновить" pill downloads the freshest APK from the gateway and hands
// it to the system package installer — replacing the USB-stick walk to the TV. Android-only at
// runtime; desktop builds compile the same class but report available=false so the pill never shows.
//
// Two things it learned since:
//   * it CHECKS before it offers. The pill used to sit on the home screen at all times, so the only
//     way to find out whether there was anything to install was to press it and wait through a
//     download. Now the manifest is fetched quietly at startup and `updateAvailable` says whether a
//     newer build exists; the home screen shows the pill only then, while Settings keeps it always
//     (that is where you go to ask the question deliberately).
//   * it picks the package for the DEVICE's ABI. The gateway may carry both an armeabi-v7a and an
//     arm64-v8a build; installing the wrong one fails with INSTALL_FAILED_NO_MATCHING_ABIS after the
//     whole file has come down the Wi-Fi. The manifest now lists packages per ABI, and the legacy
//     flat fields are still honoured so an older gateway (or an older client) keeps working.
#include <QObject>
#include <QString>
#include <QFile>
#include <QDir>
#include <QUrl>
#include <QTimer>
#include <QSysInfo>
#include <QStandardPaths>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QCoreApplication>
#include <QProcess>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QtQml/qqmlregistration.h>
#include <memory>
#include "GatewayAuth.h"
#include "config.h"
#include "DebugRelay.h"
#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QJniEnvironment>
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
    // True once a check has found a build newer than this one. Drives whether the home screen shows
    // the pill at all — false until proven otherwise, so a gateway that is down or has nothing to
    // offer leaves the home screen clean.
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY changed)
    // Version code on offer (0 = unknown / nothing). Shown next to the Settings row.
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
    explicit Updater(QObject *parent = nullptr) : QObject(parent)
    {
        // Ask quietly, shortly after startup: the answer decides whether the home screen shows the
        // pill, and the delay keeps this off the critical path of the first catalog load.
        QTimer::singleShot(4000, this, [this] { check(); });
    }

    bool available() const
    {
#ifdef Q_OS_ANDROID
        return true;
#else
        return false;
#endif
    }
    bool busy() const { return m_busy; }
    QString status() const { return m_status; }
    bool updateAvailable() const { return m_offered > UMP_VERSION_CODE; }
    int offeredVersion() const { return m_offered; }
    int currentVersion() const { return UMP_VERSION_CODE; }
    bool restarting() const { return m_restarting; }

    /**
     * Fetch the manifest and record what is on offer, without downloading anything. Safe to call
     * repeatedly; silent by design — a failed check leaves the pill hidden rather than putting an
     * error on the home screen for a question the user never asked.
     */
    Q_INVOKABLE void check() {}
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

private:
    // One package as the manifest describes it, already resolved for THIS device.
    struct Package {
        int versionCode = 0;
        QString file;
        QString sha256;
        QStringList abisSeen;   // every ABI the manifest offers (for a useful "no build for X")
    };

    // "armeabi-v7a" / "arm64-v8a" / "x86_64" — the names the packages are keyed by, derived from the
    // architecture this binary was built for (not the device's, which may run both).
    static QString deviceAbi()
    {
        const QString a = QSysInfo::buildCpuArchitecture();
        if (a == QLatin1String("arm"))    return QStringLiteral("armeabi-v7a");
        if (a == QLatin1String("arm64"))  return QStringLiteral("arm64-v8a");
        if (a == QLatin1String("x86_64")) return QStringLiteral("x86_64");
        if (a == QLatin1String("i386"))   return QStringLiteral("x86");
        return a;
    }

    QString gatewayIp() const
    {
        QSettings s;
        const bool use = (qgetenv("UMP_GATEWAY") == "1") || s.value("useGateway", UMP_DEFAULT_USE_GATEWAY != 0).toBool();
        if (!use) return {};
        QString ip = qEnvironmentVariable("UMP_SERVER_IP");
        if (ip.isEmpty()) ip = s.value("serverIp", UMP_DEFAULT_SERVER_IP).toString();
        return ip;
    }

    QNetworkRequest manifestRequest(const QString &ip) const
    {
        QNetworkRequest r(QUrl(umpGatewayOrigin(ip) + QStringLiteral("/dl/ump32.json")));
        applyGatewayAuth(r);
        return r;
    }

    // Manifest shape (both halves optional, so old and new gateways/clients interoperate):
    //   { "versionCode": 5, "sha256": "...", "file": "ump32-debug.apk",      <- legacy: the 32-bit build
    //     "abis": { "armeabi-v7a": {"versionCode":5,"file":"...","sha256":"..."},
    //               "arm64-v8a":   {"versionCode":5,"file":"...","sha256":"..."} } }
    static Package parseManifest(const QByteArray &body)
    {
        const QJsonObject o = QJsonDocument::fromJson(body).object();
        Package p;
        const QJsonObject abis = o.value(QStringLiteral("abis")).toObject();
        if (!abis.isEmpty()) {
            for (auto it = abis.begin(); it != abis.end(); ++it)
                p.abisSeen << it.key();
            const QJsonObject mine = abis.value(deviceAbi()).toObject();
            if (!mine.isEmpty()) {
                p.versionCode = mine.value(QStringLiteral("versionCode")).toInt();
                p.file        = mine.value(QStringLiteral("file")).toString();
                p.sha256      = mine.value(QStringLiteral("sha256")).toString().toLower();
            }
            // An ABI-aware manifest that lists nothing for us offers nothing — deliberately NOT
            // falling through to the flat fields below. Those describe the 32-bit package, and
            // reporting its version as "an update" would light up the button for a package this
            // device cannot install, which it would only discover after the whole download.
            return p;
        }
        // Legacy manifest, from a gateway that predates per-ABI publishing. It only ever described
        // the 32-bit build, so it is an answer for a 32-bit device and silence for anything else.
        if (deviceAbi() == QStringLiteral("armeabi-v7a")) {
            p.versionCode = o.value(QStringLiteral("versionCode")).toInt();
            p.sha256      = o.value(QStringLiteral("sha256")).toString().toLower();
            p.file        = o.value(QStringLiteral("file")).toString();
        }
        return p;
    }

    // expectedSha: lowercase hex sha256 from the manifest, or empty when the gateway published none.
    //
    // Streamed: each chunk goes to update.apk and into the hash as it arrives. The whole package used to sit in
    // the reply's buffer until the end, and then the GUI thread copied it (~50 MB), hashed it and wrote it out in
    // one go — likely the 2.9–3.5 s stalls logged at «update-installer-opened» (perf audit P10, not proven). Spread
    // over the download, each piece is a fraction of a millisecond. The checks are the same and in the same order; a
    // package that fails any of them is deleted, so the installer only ever sees one that passed them all.
    void downloadApk(const QString &ip, const QString &file, const QString &expectedSha)
    {
        setStatus(QStringLiteral("Качаю…"));
        UmpDebug::mark(QStringLiteral("update-start ") + file);
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(dir);
        const QString path = dir + QStringLiteral("/update.apk");
        struct Sink {
            QFile file;
            QCryptographicHash sha{QCryptographicHash::Sha256};
            qint64 bytes = 0;
            bool writeFailed = false;
        };
        const auto sink = std::make_shared<Sink>();
        sink->file.setFileName(path);
        // Nowhere to put it: say so now, not after the whole download.
        if (!sink->file.open(QIODevice::WriteOnly)) {
            m_busy = false;
            setStatus(QStringLiteral("Ошибка записи"));
            emit changed();
            return;
        }
        QNetworkRequest req(QUrl(umpGatewayOrigin(ip) + QStringLiteral("/dl/") + file));
        applyGatewayAuth(req);
        QNetworkReply *r = m_nam.get(req);
        // Every byte is hashed and counted; written while the disk takes it (a failed write is reported at the end).
        const auto take = [sink](const QByteArray &chunk) {
            if (chunk.isEmpty()) return;
            sink->sha.addData(chunk);
            sink->bytes += chunk.size();
            if (!sink->writeFailed && sink->file.write(chunk) != chunk.size())
                sink->writeFailed = true;
        };
        connect(r, &QNetworkReply::readyRead, this, [r, take] { take(r->readAll()); });
        connect(r, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 total) {
            if (total > 0) setStatus(QStringLiteral("Качаю %1%").arg(int(got * 100 / total)));
        });
        connect(r, &QNetworkReply::finished, this, [this, r, expectedSha, sink, take, path] {
            r->deleteLater();
            m_busy = false;
            take(r->readAll());   // whatever came with the end and no readyRead of its own
            if (!sink->file.flush())
                sink->writeFailed = true;
            sink->file.close();
            const auto fail = [this, &path](const QString &status) {
                QFile::remove(path);   // never a broken package left where the installer looks
                setStatus(status);
                emit changed();
            };
            if (r->error() != QNetworkReply::NoError) {
                UmpDebug::mark(QStringLiteral("update-dl-error ") + r->errorString());
                fail(QStringLiteral("Ошибка сети"));
                return;
            }
            if (sink->bytes < 1000000) {   // a 404 HTML page or truncated body must not reach the installer
                UmpDebug::mark(QStringLiteral("update-too-small %1").arg(sink->bytes));
                fail(QStringLiteral("Файл не найден на шлюзе"));
                return;
            }
            // Integrity. The size test above only rules out an error page; a download truncated by a
            // dropped Wi-Fi connection is still megabytes long, and handing that to the installer is
            // how a TV ends up with a half-written package it refuses to install. Skipped when the
            // gateway published no manifest, so an older gateway keeps working exactly as before.
            if (!expectedSha.isEmpty()) {
                const QString got = QString::fromLatin1(sink->sha.result().toHex());
                if (got != expectedSha) {
                    UmpDebug::mark(QStringLiteral("update-sha-mismatch want=%1 got=%2")
                                       .arg(expectedSha.left(12), got.left(12)));
                    fail(QStringLiteral("Файл повреждён при загрузке"));
                    return;
                }
            }
            if (sink->writeFailed) {
                fail(QStringLiteral("Ошибка записи"));
                return;
            }
            UmpDebug::mark(QStringLiteral("update-downloaded %1B").arg(sink->bytes));
            setStatus(QStringLiteral("Открываю установщик"));
            launchInstaller(path);
            emit changed();
        });
    }

signals:
    void changed();

private:
    void setStatus(const QString &s) { m_status = s; emit changed(); }

    void launchInstaller(const QString &path)
    {
#ifdef Q_OS_ANDROID
        // file:// URIs are banned since Android N — go through the androidx FileProvider Qt already
        // ships (authority "<pkg>.qtprovider", its paths cover the app files dir). ACTION_VIEW on the
        // package-archive MIME opens the system installer. Needs REQUEST_INSTALL_PACKAGES (manifest)
        // + the user's one-time "unknown apps" consent for THIS app on first use.
        QJniObject ctx = QNativeInterface::QAndroidApplication::context();
        const QJniObject pkg = ctx.callObjectMethod("getPackageName", "()Ljava/lang/String;");
        const QJniObject authority = QJniObject::fromString(pkg.toString() + QStringLiteral(".qtprovider"));
        const QJniObject file("java/io/File", "(Ljava/lang/String;)V",
                              QJniObject::fromString(path).object<jstring>());
        const QJniObject uri = QJniObject::callStaticObjectMethod(
            "androidx/core/content/FileProvider", "getUriForFile",
            "(Landroid/content/Context;Ljava/lang/String;Ljava/io/File;)Landroid/net/Uri;",
            ctx.object(), authority.object<jstring>(), file.object());
        QJniEnvironment().checkAndClearExceptions();
        if (!uri.isValid()) {
            setStatus(QStringLiteral("Ошибка FileProvider"));
            UmpDebug::mark(QStringLiteral("update-uri-fail"));
            return;
        }
        QJniObject intent("android/content/Intent", "(Ljava/lang/String;)V",
                          QJniObject::fromString(QStringLiteral("android.intent.action.VIEW")).object<jstring>());
        intent.callObjectMethod("setDataAndType",
                                "(Landroid/net/Uri;Ljava/lang/String;)Landroid/content/Intent;",
                                uri.object(),
                                QJniObject::fromString(QStringLiteral("application/vnd.android.package-archive")).object<jstring>());
        // FLAG_ACTIVITY_NEW_TASK (0x10000000) | FLAG_GRANT_READ_URI_PERMISSION (0x00000001)
        intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", jint(0x10000001));
        ctx.callMethod<void>("startActivity", "(Landroid/content/Intent;)V", intent.object());
        QJniEnvironment().checkAndClearExceptions();
        UmpDebug::mark(QStringLiteral("update-installer-opened"));
#else
        Q_UNUSED(path);
#endif
    }

    bool m_busy = false;
    bool m_checking = false;
    bool m_restarting = false;
    int  m_offered = 0;     // versionCode the gateway offers for our ABI (0 = not checked / none)
    QString m_status;
    QStringList m_deviceBuilds;
    bool m_buildCheck = false;
    QNetworkAccessManager m_nam;
};
