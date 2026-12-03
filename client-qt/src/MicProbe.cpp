#include "MicProbe.h"

#include <QCoreApplication>
#include <QVariantMap>
#include "DebugRelay.h"

#if defined(Q_OS_ANDROID)
#include <QJniEnvironment>
#include <QJniObject>
#include <QPermissions>
#include <jni.h>

// Every report line of the Java probe lands here, on the probe's own (Java) thread. UmpDebug::note
// is mutex-guarded, so no hop to the Qt thread is needed; the string is copied out through the env
// rather than a QJniObject so nothing outlives the call.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpMicProbe_nativeLog(JNIEnv *env, jclass, jstring line)
{
    if (!env || !line) return;
    const char *utf = env->GetStringUTFChars(line, nullptr);
    if (!utf) return;
    UmpDebug::note(QString::fromUtf8(utf));
    env->ReleaseStringUTFChars(line, utf);
}
#endif

void MicProbe::withPermission(const std::function<void()> &go)
{
#if defined(Q_OS_ANDROID)
    QMicrophonePermission mic;
    if (qApp->checkPermission(mic) == Qt::PermissionStatus::Granted) {
        go();
        return;
    }
    // The first time this shows the system dialog on the TV; it has to be accepted with the remote.
    UmpDebug::note(QStringLiteral("MIC asking for the RECORD_AUDIO permission"));
    qApp->requestPermission(mic, this, [go](const QPermission &p) {
        const bool ok = p.status() == Qt::PermissionStatus::Granted;
        UmpDebug::note(QStringLiteral("MIC permission %1").arg(ok ? QStringLiteral("granted")
                                                                  : QStringLiteral("DENIED")));
        if (ok) go();
    });
#else
    Q_UNUSED(go);
#endif
}

void MicProbe::survey(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    const int seconds = a.value(QStringLiteral("seconds"), 4).toInt();
    const bool clips = a.value(QStringLiteral("clips"), true).toBool();
    withPermission([seconds, clips] {
#if defined(Q_OS_ANDROID)
        QJniObject ctx = QNativeInterface::QAndroidApplication::context();
        if (!ctx.isValid()) return;
        QJniObject::callStaticMethod<void>("org/umediaplus/UmpMicProbe", "survey",
                                           "(Landroid/content/Context;IZ)V",
                                           ctx.object(), jint(seconds), jboolean(clips));
        QJniEnvironment().checkAndClearExceptions();
#else
        Q_UNUSED(seconds); Q_UNUSED(clips);
#endif
    });
}

void MicProbe::watch(const QVariant &arg)
{
    const QVariantMap a = arg.toMap();
    const int source = a.value(QStringLiteral("source"), 6).toInt();   // 6 = VOICE_RECOGNITION
    const int seconds = a.value(QStringLiteral("seconds"), 300).toInt();
    const double rise = a.value(QStringLiteral("rise"), 12.0).toDouble();
    const bool clips = a.value(QStringLiteral("clips"), true).toBool();
    withPermission([source, seconds, rise, clips] {
#if defined(Q_OS_ANDROID)
        QJniObject ctx = QNativeInterface::QAndroidApplication::context();
        if (!ctx.isValid()) return;
        QJniObject::callStaticMethod<void>("org/umediaplus/UmpMicProbe", "watch",
                                           "(Landroid/content/Context;IIDZ)V",
                                           ctx.object(), jint(source), jint(seconds), jdouble(rise),
                                           jboolean(clips));
        QJniEnvironment().checkAndClearExceptions();
#else
        Q_UNUSED(source); Q_UNUSED(seconds); Q_UNUSED(rise); Q_UNUSED(clips);
#endif
    });
}

void MicProbe::stop()
{
#if defined(Q_OS_ANDROID)
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpMicProbe", "stop", "()V");
    QJniEnvironment().checkAndClearExceptions();
#endif
}
