#include "Updater.h"
#include "KidsMode.h"

#include <QFutureWatcher>
#include <QGuiApplication>
#include <QStandardPaths>

#ifdef Q_OS_ANDROID
namespace {
constexpr char installer[] = "org/umediaplus/UmpUpdateInstaller";

QString inspectApk(const QString &path, const QString &version)
{
    const auto context = QNativeInterface::QAndroidApplication::context();
    const auto result = QJniObject::callStaticObjectMethod(installer, "inspect",
        "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", context.object(),
        QJniObject::fromString(path).object<jstring>(), QJniObject::fromString(version).object<jstring>());
    return result.isValid() ? result.toString() : QStringLiteral("Android не смог проверить обновление.");
}
}
#endif

Updater::Updater(QObject *parent) : QObject(parent)
{
#ifdef Q_OS_ANDROID
    const auto cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    const auto context = QNativeInterface::QAndroidApplication::context();
    const bool preferArmv7 = context.isValid() && QJniObject::callStaticMethod<jboolean>(
        installer, "prefersArmv7", "(Landroid/content/Context;)Z", context.object());
    const auto variant = preferArmv7 ? GitHubUpdate::ApkVariant::Armv7 : GitHubUpdate::ApkVariant::Universal;
    m_updates = std::make_unique<GitHubUpdate>(m_nam, QStringLiteral(UMP_VERSION_NAME),
        QDir(cache).filePath("updates"), inspectApk, variant);
    connect(m_updates.get(), &GitHubUpdate::changed, this, &Updater::changed);
    connect(m_updates.get(), &GitHubUpdate::notice, this, &Updater::updateNotice);
    connect(m_updates.get(), &GitHubUpdate::installRequested, this, [this](const QString &file, const QUrl &origin) {
        if (qGuiApp->applicationState() != Qt::ApplicationActive || KidsMode::activeNow()) {
            m_updates->installationMessage(tr("Обновление скачано. Нажмите «Установить», когда будете готовы."));
            return;
        }
        if (m_presenting) return;
        m_presenting = true;
        auto *watcher = new QFutureWatcher<QVariant>(this);
        connect(watcher, &QFutureWatcher<QVariant>::finished, this, [this, watcher] {
            m_presenting = false;
            watcher->deleteLater();
            if (!watcher->isCanceled()) m_updates->installationMessage(watcher->result().toString());
        });
        watcher->setFuture(QNativeInterface::QAndroidApplication::runOnAndroidMainThread([file, origin]() -> QVariant {
            const auto context = QNativeInterface::QAndroidApplication::context();
            const auto result = QJniObject::callStaticObjectMethod(installer, "open",
                "(Landroid/content/Context;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", context.object(),
                QJniObject::fromString(file).object<jstring>(), QJniObject::fromString(origin.toString()).object<jstring>());
            return result.isValid() ? result.toString() : QStringLiteral("Не удалось открыть установщик Android.");
        }));
    });
    auto *timer = new QTimer(this);
    timer->setInterval(6 * 60 * 60 * 1000);
    const auto checkWhenActive = [this] {
        if (qGuiApp->applicationState() == Qt::ApplicationActive) m_updates->check(false);
    };
    connect(timer, &QTimer::timeout, this, checkWhenActive);
    timer->start();
    QTimer::singleShot(4000, this, checkWhenActive);
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive)
            QTimer::singleShot(4000, this, [this] {
                if (qGuiApp->applicationState() == Qt::ApplicationActive) m_updates->check(false);
            });
    });
#endif
}


void Updater::update()
{
    if (m_updates && !m_presenting && !KidsMode::activeNow()) m_updates->activate();
}
