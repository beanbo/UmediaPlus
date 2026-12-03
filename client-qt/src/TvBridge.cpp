#include "TvBridge.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include "DebugRelay.h"

#if defined(Q_OS_ANDROID)
#include <QCoreApplication>
#include <QMutex>
#include <QThreadPool>
#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/qnativeinterface.h>
#include <jni.h>

// The QML engine owns these singletons and creates them on first use, so the JNI callbacks — which
// carry no context — reach them through a pointer set at construction. QPointer, not a raw one: a
// callback arriving after teardown (an activity result delivered while the engine is going away)
// must find nothing rather than a dangling object.
static QPointer<Voice> s_voice;
static QPointer<TvHome> s_tvHome;

// Bound by JNI name lookup in our own .so — see the same pattern in VlcVideoItem.cpp. Both arrive on
// the Android UI thread and are marshalled onto the Qt thread before touching anything.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpVoice_nativeResult(JNIEnv *env, jclass, jstring text)
{
    Voice *v = s_voice.data();
    if (!v) return;
    const QString heard = text ? QJniObject(text).toString() : QString();
    QMetaObject::invokeMethod(v, [v, heard] { v->deliver(heard); }, Qt::QueuedConnection);
    Q_UNUSED(env);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpDeepLink_nativeOpen(JNIEnv *env, jclass, jstring id, jint season, jint episode)
{
    TvHome *h = s_tvHome.data();
    if (!h) return;
    const QString sid = id ? QJniObject(id).toString() : QString();
    if (sid.isEmpty()) return;
    QMetaObject::invokeMethod(h, [h, sid, season, episode] {
        h->openLink(sid, int(season), int(episode));
    }, Qt::QueuedConnection);
    Q_UNUSED(env);
}
// The remote's «Домой» (UmpKeys.java, on the Android main thread): Home, whatever is on screen.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpKeys_nativeHome(JNIEnv *, jclass)
{
    TvHome *h = s_tvHome.data();
    if (!h) return;
    QMetaObject::invokeMethod(h, [h] { emit h->homeKey(); }, Qt::QueuedConnection);
}

// A remote key that is not a plain D-pad / OK / Back / volume one: its codes into the telemetry, so a button the app
// does not know (the voice key of this remote) can be told apart without adb.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpKeys_nativeSeen(JNIEnv *, jclass, jint keyCode, jint scanCode, jint source, jboolean byGuard)
{
    UmpDebug::note(QStringLiteral("KEYS seen keycode %1 scancode %2 source 0x%3 (%4)")
                       .arg(int(keyCode)).arg(int(scanCode)).arg(uint(source), 0, 16)
                       .arg(byGuard ? QStringLiteral("the keys service") : QStringLiteral("the app")));
}
#endif   // Q_OS_ANDROID

// ---- Voice ---------------------------------------------------------------------------------------

Voice::Voice(QObject *parent) : QObject(parent)
{
#if defined(Q_OS_ANDROID)
    s_voice = this;
#endif
}

Voice::~Voice() = default;

bool Voice::available() const
{
#if defined(Q_OS_ANDROID)
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid())
        return false;
    const bool ok = QJniObject::callStaticMethod<jboolean>(
        "org/umediaplus/UmpVoice", "isAvailable", "(Landroid/content/Context;)Z", ctx.object());
    QJniEnvironment().checkAndClearExceptions();
    return ok;
#else
    return false;
#endif
}

void Voice::readAnswer(const QString &text)
{
#ifdef Q_OS_ANDROID
    auto ctx = QNativeInterface::QAndroidApplication::context();
    if (ctx.isValid()) QJniObject::callStaticMethod<void>("org/umediaplus/UmpVoice","readAnswer",
        "(Landroid/content/Context;Ljava/lang/String;)V",ctx.object(),QJniObject::fromString(text).object<jstring>());
#else
    Q_UNUSED(text)
#endif
}

void Voice::start(const QString &prompt)
{
#if defined(Q_OS_ANDROID)
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid())
        return;
    const bool started = QJniObject::callStaticMethod<jboolean>(
        "org/umediaplus/UmpVoice", "start", "(Landroid/app/Activity;Ljava/lang/String;)Z",
        activity.object(),
        QJniObject::fromString(prompt).object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
    if (!started) {
        UmpDebug::note(QStringLiteral("voice: recognizer refused to start"));
        emit cancelled();
        return;
    }
    m_listening = true;
    emit listeningChanged();
    UmpDebug::mark(QStringLiteral("voice-start"));
#else
    emit cancelled();
#endif
}

void Voice::deliver(const QString &text)
{
    if (m_listening) {
        m_listening = false;
        emit listeningChanged();
    }
    // An empty answer means the user backed out or the recognizer heard silence. Searching for ""
    // would wipe the query they had already typed, so it is a no-op with its own signal.
    if (text.trimmed().isEmpty()) {
        UmpDebug::note(QStringLiteral("voice: nothing recognized"));
        emit cancelled();
        return;
    }
    UmpDebug::note(QStringLiteral("voice: heard \"%1\"").arg(text));
    emit recognized(text);
}

// ---- TvHome --------------------------------------------------------------------------------------

TvHome::TvHome(QObject *parent) : QObject(parent)
{
#if defined(Q_OS_ANDROID)
    s_tvHome = this;
#endif
}

TvHome::~TvHome() = default;

void TvHome::publishContinue(const QVariantList &items)
{
#if defined(Q_OS_ANDROID)
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid())
        return;
    // One JSON blob instead of nine parallel arrays: crossing JNI once with a string is both less
    // code and less to get wrong than marshalling a struct-of-arrays.
    QJsonArray arr;
    for (const QVariant &v : items) {
        const QVariantMap m = v.toMap();
        if (m.value(QStringLiteral("id")).toString().isEmpty())
            continue;
        QJsonObject o;
        o[QStringLiteral("id")]            = m.value(QStringLiteral("id")).toString();
        o[QStringLiteral("title")]         = m.value(QStringLiteral("title")).toString();
        o[QStringLiteral("subtitle")]      = m.value(QStringLiteral("subtitle")).toString();
        o[QStringLiteral("poster")]        = m.value(QStringLiteral("poster")).toString();
        o[QStringLiteral("season")]        = m.value(QStringLiteral("season")).toInt();
        o[QStringLiteral("episode")]       = m.value(QStringLiteral("episode")).toInt();
        o[QStringLiteral("positionMs")]    = qint64(m.value(QStringLiteral("positionMs")).toLongLong());
        o[QStringLiteral("durationMs")]    = qint64(m.value(QStringLiteral("durationMs")).toLongLong());
        o[QStringLiteral("lastWatchedMs")] = qint64(m.value(QStringLiteral("lastWatchedMs")).toLongLong());
        o[QStringLiteral("movie")]         = m.value(QStringLiteral("movie")).toBool();
        arr.append(o);
    }
    const QByteArray json = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    // The same rows as the last publish of this run: nothing to do. «Продолжить» is rebuilt several times in the
    // first seconds (the cached catalog, the history sync, the live catalog), and each rebuild used to rewrite
    // the launcher's rows (03.11.2026, startup).
    static QByteArray lastJson;
    if (json == lastJson)
        return;
    lastJson = json;
    // The provider's delete + inserts on a pool thread (03.11.2026, startup): the TV provider is another
    // process, and a dozen round trips to it sat on the GUI thread a few seconds after every start, while the
    // viewer was already moving around Home. One at a time, in the order asked (a newer set waits behind).
    QThreadPool::globalInstance()->start([ctx, json, n = arr.size()] {
        static QMutex publishing;
        QMutexLocker lk(&publishing);
        const int written = QJniObject::callStaticMethod<jint>(
            "org/umediaplus/UmpWatchNext", "publish", "(Landroid/content/Context;Ljava/lang/String;)I",
            ctx.object(), QJniObject::fromString(QString::fromUtf8(json)).object<jstring>());
        QJniEnvironment().checkAndClearExceptions();
        UmpDebug::note(QStringLiteral("watch-next: published %1 of %2").arg(written).arg(n));
    });
#else
    Q_UNUSED(items);
#endif
}

void TvHome::deliverPendingLink()
{
#if defined(Q_OS_ANDROID)
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid())
        return;
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpDeepLink", "pending",
                                       "(Landroid/app/Activity;)V", activity.object());
    QJniEnvironment().checkAndClearExceptions();
#endif
}

bool TvHome::keysServiceOn() const
{
#if defined(Q_OS_ANDROID)
    const bool on = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpGuard", "enabled", "(Landroid/content/Context;)Z",
                                                           QNativeInterface::QAndroidApplication::context());
    QJniEnvironment().checkAndClearExceptions();
    return on;
#else
    return false;
#endif
}

bool TvHome::openKeysSettings()
{
#if defined(Q_OS_ANDROID)
    const bool ok = QJniObject::callStaticMethod<jboolean>("org/umediaplus/UmpGuard", "openSettings", "(Landroid/content/Context;)Z",
                                                           QNativeInterface::QAndroidApplication::context());
    QJniEnvironment().checkAndClearExceptions();
    return ok;
#else
    return false;
#endif
}

void TvHome::openLink(const QString &id, int season, int episode)
{
    UmpDebug::mark(QStringLiteral("deeplink %1 s%2e%3").arg(id).arg(season).arg(episode));
    emit openTitle(id, season, episode);
}
