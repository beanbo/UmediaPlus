#include "Launcher.h"

#include <algorithm>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QPointer>
#include <QThreadPool>
#include <QEvent>
#include <QJsonArray>
#include <QKeyEvent>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QVariantMap>
#include <QVector>
#include "DebugRelay.h"
#include "ScreenAwake.h"

#if defined(Q_OS_ANDROID)
#include <QJniEnvironment>
#include <QJniObject>
#include <jni.h>

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpApps_nativeNote(JNIEnv *env, jclass, jstring line)
{
    if (!env || !line) return;
    const char *utf = env->GetStringUTFChars(line, nullptr);
    if (!utf) return;
    UmpDebug::note(QString::fromUtf8(utf));
    env->ReleaseStringUTFChars(line, utf);
}
#endif

namespace {

QString norm(const QString &s)
{
    QString t = s.toLower();
    t.replace(QChar(0x0451), QChar(0x0435));
    t.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}]+")), QStringLiteral(" "));
    return t.simplified();
}

int lev(const QString &a, const QString &b)
{
    QVector<int> p(b.size() + 1), c(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j) p[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        c[0] = i;
        for (int j = 1; j <= b.size(); ++j)
            c[j] = std::min({p[j] + 1, c[j - 1] + 1, p[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(p, c);
    }
    return p[b.size()];
}

// Spoken names of apps whose labels are Latin: «ютуб» has to find «YouTube».
QString spoken(const QString &n)
{
    static const QList<QPair<QString, QString>> alias = {
        {QStringLiteral("ютуб"), QStringLiteral("youtube")}, {QStringLiteral("ютюб"), QStringLiteral("youtube")},
        {QStringLiteral("кинопоиск"), QStringLiteral("кинопоиск")}, {QStringLiteral("нетфликс"), QStringLiteral("netflix")},
        {QStringLiteral("твич"), QStringLiteral("twitch")}, {QStringLiteral("спотифай"), QStringLiteral("spotify")},
        {QStringLiteral("браузер"), QStringLiteral("browser")}, {QStringLiteral("кодик"), QStringLiteral("kodi")},
        {QStringLiteral("коди"), QStringLiteral("kodi")}, {QStringLiteral("плекс"), QStringLiteral("plex")},
        {QStringLiteral("иви"), QStringLiteral("ivi")}, {QStringLiteral("окко"), QStringLiteral("okko")},
        {QStringLiteral("вк видео"), QStringLiteral("vk видео")}, {QStringLiteral("настройки"), QStringLiteral("настройки")}};
    QString out = n;
    for (const auto &a : alias) out.replace(a.first, a.second);
    return out;
}

} // namespace

Launcher::Launcher(QObject *parent) : QObject(parent)
{
    m_idleTimer.setSingleShot(true);
    connect(&m_idleTimer, &QTimer::timeout, this, [this] { setIdle(true); });
    QCoreApplication::instance()->installEventFilter(this);
#if defined(Q_OS_ANDROID)
    // The app in front holds the screen for as long as it lives: the TV's own screensaver (its idle
    // timeout) must never come up over the app, ours included, whatever the TV's settings say. There is
    // no time limit any more (13.11.2026): after 3 h of our saver the launcher used to let go so that
    // «the TV may sleep», but this TV never slept — 2 h later its Yandex screensaver opened over ours
    // and Трой's microphone went quiet with the app paused under it (tv_debug.log 13.11 12:42 → 14:42).
    // Not on a PC: a client left open there must not keep the machine awake — the players hold it
    // while they are open, as before.
    UmpScreenAwake::hold(this, true);
#endif
    poke();
    QTimer::singleShot(2500, this, [this] { refresh(); });
}

int Launcher::saverMinutes() const
{
    return std::max(1, QSettings().value(QStringLiteral("launcher/saverMinutes"), 5).toInt());
}

bool Launcher::eventFilter(QObject *obj, QEvent *ev)
{
    switch (ev->type()) {
    case QEvent::KeyPress:
        if (m_idle || m_saverShown) {
            if (m_saverShown) emit saverKey(static_cast<QKeyEvent *>(ev)->key());
            poke();
            emit touched();
            if (m_saverShown) return true;   // this key only wakes the screen
        }
        poke();
        emit touched();
        break;
    case QEvent::KeyRelease:
        break;
    case QEvent::MouseButtonPress:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
        poke();
        emit touched();
        break;
    default:
        break;
    }
    return QObject::eventFilter(obj, ev);
}

void Launcher::poke()
{
    m_idleTimer.start(saverMinutes() * 60 * 1000);
    setIdle(false);
}

void Launcher::nudge()
{
    if (!m_saverShown) poke();   // a showing saver stays: a conversation over it needs no other screen
}

void Launcher::showSaverNow()
{
    m_idleTimer.stop();
    setIdle(true);
}

void Launcher::setIdle(bool on)
{
    if (m_idle == on) return;
    m_idle = on;
    emit idleChanged();
}

void Launcher::setSaverShown(bool on)
{
    if (m_saverShown == on) return;
    m_saverShown = on;
    UmpDebug::note(on ? QStringLiteral("LAUNCHER screensaver on") : QStringLiteral("LAUNCHER screensaver off"));
    emit saverShownChanged();
}

void Launcher::refresh()
{
#if defined(Q_OS_ANDROID)
    // The package manager query and the tile files it writes run on a pool thread (perf audit
    // 03.11.2026, P0/P10: it was a synchronous JNI call on the GUI thread, timed by nobody). One at a time.
    if (m_listing) return;
    m_listing = true;
    QPointer<Launcher> self(this);
    QThreadPool::globalInstance()->start([self] {
        QElapsedTimer took;
        took.start();
        QJniObject ctx = QNativeInterface::QAndroidApplication::context();
        QString json;
        if (ctx.isValid()) {
            json = QJniObject::callStaticObjectMethod("org/umediaplus/UmpApps", "list",
                                                      "(Landroid/content/Context;)Ljava/lang/String;",
                                                      ctx.object()).toString();
            QJniEnvironment().checkAndClearExceptions();
        }
        QVariantList out;
        for (const QJsonValue &v : QJsonDocument::fromJson(json.toUtf8()).array()) {
            QVariantMap m = v.toObject().toVariantMap();
            const QString tile = m.value(QStringLiteral("tile")).toString();
            m.insert(QStringLiteral("tileUrl"), tile.isEmpty() ? QString() : QStringLiteral("file://") + tile);
            out << m;
        }
        const qint64 ms = took.elapsed();
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, out, ms] {
            if (!self) return;
            self->m_listing = false;
            self->m_apps = out;
            QStringList names;
            for (const QVariant &v : self->m_apps) names << v.toMap().value(QStringLiteral("label")).toString();
            UmpDebug::note(QStringLiteral("LAUNCHER apps (%1) in %2 ms: %3").arg(self->m_apps.size()).arg(ms)
                               .arg(names.join(QStringLiteral(", "))));
            emit self->appsChanged();
        }, Qt::QueuedConnection);
    });
#endif
}

bool Launcher::launch(const QString &pkg)
{
#if defined(Q_OS_ANDROID)
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid()) return false;
    const bool ok = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpApps", "launch",
                                                           "(Landroid/content/Context;Ljava/lang/String;)Z",
                                                           ctx.object(), QJniObject::fromString(pkg).object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
    UmpDebug::note(QStringLiteral("LAUNCHER launch %1: %2").arg(pkg, ok ? QStringLiteral("ok") : QStringLiteral("FAILED")));
    return ok;
#else
    Q_UNUSED(pkg);
    return false;
#endif
}

QVariantMap Launcher::match(const QString &name) const
{
    const QString want = spoken(norm(name));
    if (want.isEmpty()) return {};
    QVariantMap best;
    int bestScore = 1 << 20;
    for (const QVariant &v : m_apps) {
        const QVariantMap a = v.toMap();
        const QString label = norm(a.value(QStringLiteral("label")).toString());
        if (label.isEmpty()) continue;
        int score;
        if (label == want) score = 0;
        else if (label.startsWith(want) || want.startsWith(label)) score = 1;
        else if (label.contains(want) || want.contains(label)) score = 2;
        else {
            const int d = lev(label, want);
            score = d <= std::max(1, int(want.size()) / 4) ? 3 + d : (1 << 20);
        }
        if (score < bestScore) { bestScore = score; best = a; }
    }
    return best;
}

QStringList Launcher::labels() const
{
    QStringList out;
    for (const QVariant &v : m_apps) out << v.toMap().value(QStringLiteral("label")).toString();
    return out;
}

void Launcher::probe()
{
#if defined(Q_OS_ANDROID)
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid()) return;
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpApps", "probe", "(Landroid/content/Context;)V", ctx.object());
    QJniEnvironment().checkAndClearExceptions();
#endif
}
