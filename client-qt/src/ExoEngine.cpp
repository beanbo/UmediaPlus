#include "ExoEngine.h"   // (pulls in <QtGlobal>, so Q_OS_ANDROID is known below)

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QGuiApplication>
#include <QJniEnvironment>
#include <QMetaObject>
#include <atomic>
#include <jni.h>
#include "DebugRelay.h"

namespace {

constexpr const char *kClass = "org/umediaplus/UmpExoPlayer";

// Global ref to the Java singleton (QJniObject keeps a global ref while it lives). Qt thread only.
QJniObject &playerRef()
{
    static QJniObject p;
    return p;
}

// -1 = not asked yet, 0 = no, 1 = yes.
int s_available = -1;
QString s_unavailableReason;

// ---- Java -> C++ event routing (see the header) ------------------------------------------------
std::atomic<QObject *> s_hub{nullptr};    // immortal; created on the Qt thread
std::atomic<int> s_pendingMask{0};        // kinds fired since the last drain
const void *s_sinkOwner = nullptr;        // Qt thread only
std::function<void(int)> s_sink;          // Qt thread only

QObject *hub()
{
    QObject *h = s_hub.load();
    if (!h) {
        h = new QObject;   // parentless and never deleted, by design: see the header
        s_hub.store(h);
    }
    return h;
}

void clearException()
{
    QJniEnvironment().checkAndClearExceptions();
}

// The singleton, created on first use. Returns an invalid object when the class is missing from the
// APK (a build without the Media3 engine) or its construction threw — callers then just no-op.
QJniObject player()
{
    QJniObject &p = playerRef();
    if (p.isValid() || s_available == 0)
        return p;
    hub();   // must exist before Java can call back (the constructor may already report a state)
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid()) {
        s_unavailableReason = QStringLiteral("no Android context");
        return p;
    }
    QJniEnvironment env;
    // findClass goes through Qt's application class loader, so it also works from the Qt GUI thread
    // (a native thread, where plain FindClass would only see the boot class path).
    if (!env.findClass(kClass)) {
        env.checkAndClearExceptions();
        s_available = 0;
        s_unavailableReason = QStringLiteral("org.umediaplus.UmpExoPlayer not in this APK");
        UmpDebug::note(QStringLiteral("engine: exo unavailable (%1)").arg(s_unavailableReason));
        return p;
    }
    p = QJniObject::callStaticObjectMethod(kClass, "get",
                                           "(Landroid/content/Context;)Lorg/umediaplus/UmpExoPlayer;",
                                           ctx.object());
    if (env.checkAndClearExceptions() || !p.isValid()) {
        // NoClassDefFoundError for androidx.media3.* lands here: the wrapper class is present but
        // the library it needs was not packaged (android/build.gradle without the dependency).
        p = QJniObject();
        s_available = 0;
        s_unavailableReason = QStringLiteral("UmpExoPlayer.get() failed (Media3 missing from the APK?)");
        UmpDebug::note(QStringLiteral("engine: exo unavailable (%1)").arg(s_unavailableReason));
        return p;
    }
    s_available = 1;
    return p;
}

// Getters (and stop / clearing the surface) never create the singleton: they only make sense for a
// player that exists, and building one (Media3 class loading + an ExoPlayer on its thread) just to
// answer "0" or to stop nothing is not free.
QJniObject existing() { return playerRef(); }

void callVoid(const char *name, bool create = true)
{
    QJniObject p = create ? player() : existing();
    if (!p.isValid()) return;
    p.callMethod<void>(name, "()V");
    clearException();
}

QString callString(const char *name)
{
    QJniObject p = existing();
    if (!p.isValid()) return QString();
    const QString s = p.callObjectMethod(name, "()Ljava/lang/String;").toString();
    clearException();
    return s;
}

template <typename T>
T callPrim(const char *name, const char *sig, T fallback)
{
    QJniObject p = existing();
    if (!p.isValid()) return fallback;
    const T v = p.callMethod<T>(name, sig);
    if (QJniEnvironment().checkAndClearExceptions()) return fallback;
    return v;
}

} // namespace

// Bound by name (see the header). Runs on the exo thread: it may only touch the atomics and post.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpExoPlayer_nativeEvent(JNIEnv *, jclass, jint kind)
{
    QObject *h = s_hub.load();
    if (!h || kind < 0 || kind > 30) return;
    const int bit = 1 << int(kind);
    // Only the first event of a burst posts; the rest ride along in the mask it drains.
    if (s_pendingMask.fetch_or(bit) != 0)
        return;
    QMetaObject::invokeMethod(h, [] {
        int mask = s_pendingMask.exchange(0);
        // A detach finished: telemetry of the teardown, nobody's playback event. It mostly arrives
        // after the player item that asked for it is gone, which is why it is answered here.
        constexpr int released = 1 << ExoEngine::EvSurfaceReleased;
        if (mask & released) {
            mask &= ~released;
            UmpDebug::note(QStringLiteral("teardown: exo detach %1 ms")
                               .arg(callPrim<jlong>("getLastDetachMs", "()J", -1)));
        }
        if (mask && s_sink) s_sink(mask);
    }, Qt::QueuedConnection);
}

bool ExoEngine::available()
{
    if (s_available < 0)
        player();
    return s_available == 1;
}

QString ExoEngine::unavailableReason() { return s_unavailableReason; }

void ExoEngine::setEventSink(const void *owner, std::function<void(int)> sink)
{
    hub();
    s_sinkOwner = owner;
    s_sink = std::move(sink);
}

void ExoEngine::clearEventSink(const void *owner)
{
    if (s_sinkOwner != owner) return;
    s_sinkOwner = nullptr;
    s_sink = nullptr;
}

bool ExoEngine::isEventSinkOwner(const void *owner)
{
    return owner && s_sinkOwner == owner;
}

void ExoEngine::setVideoView(const QJniObject &surfaceView)
{
    QJniObject p = surfaceView.isValid() ? player() : existing();
    if (!p.isValid()) return;
    p.callMethod<void>("setVideoView", "(Landroid/view/SurfaceView;)V",
                       surfaceView.isValid() ? surfaceView.object() : jobject(nullptr));
    clearException();
}

void ExoEngine::open(const QString &url, const QString &userAgent, const QString &referer,
                     const QStringList &subtitleUrls, qint64 startMs, const QString &optionsJson)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    QJniEnvironment env;
    jclass strCls = env.findClass("java/lang/String");
    jobjectArray subs = env->NewObjectArray(jsize(subtitleUrls.size()), strCls, nullptr);
    for (int i = 0; i < subtitleUrls.size(); ++i) {
        QJniObject s = QJniObject::fromString(subtitleUrls.at(i));
        env->SetObjectArrayElement(subs, jsize(i), s.object<jstring>());
    }
    p.callMethod<void>("open",
                       "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;JLjava/lang/String;)V",
                       QJniObject::fromString(url).object<jstring>(),
                       QJniObject::fromString(userAgent).object<jstring>(),
                       QJniObject::fromString(referer).object<jstring>(),
                       subs, jlong(startMs),
                       QJniObject::fromString(optionsJson).object<jstring>());
    env->DeleteLocalRef(subs);
    env.checkAndClearExceptions();
}

void ExoEngine::play()  { callVoid("play"); }
void ExoEngine::pause() { callVoid("pause"); }
void ExoEngine::stop()  { callVoid("stop", false); }
void ExoEngine::warmUp() { callVoid("warmUp"); }

void ExoEngine::seekTo(qint64 positionMs)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("seekTo", "(J)V", jlong(positionMs));
    clearException();
}

void ExoEngine::setRate(float rate)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("setRate", "(F)V", jfloat(rate));
    clearException();
}

void ExoEngine::setVolume(int volume0to125)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("setVolume", "(I)V", jint(volume0to125));
    clearException();
}

void ExoEngine::setAudioDelayMs(int ms)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("setAudioDelayMs", "(I)V", jint(ms));
    clearException();
}

void ExoEngine::setNormalize(bool on)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("setNormalize", "(Z)V", jboolean(on));
    clearException();
}

void ExoEngine::selectAudio(const QString &trackId)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("selectAudio", "(Ljava/lang/String;)V",
                       QJniObject::fromString(trackId).object<jstring>());
    clearException();
}

void ExoEngine::selectSubtitle(const QString &trackId)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("selectSubtitle", "(Ljava/lang/String;)V",
                       QJniObject::fromString(trackId).object<jstring>());
    clearException();
}

void ExoEngine::setScalingMode(int mode)
{
    QJniObject p = player();
    if (!p.isValid()) return;
    p.callMethod<void>("setScalingMode", "(I)V", jint(mode));
    clearException();
}

int     ExoEngine::state()                  { return callPrim<jint>("getState", "()I", 0); }
qint64  ExoEngine::positionMs()             { return callPrim<jlong>("getPositionMs", "()J", 0); }
qint64  ExoEngine::durationMs()             { return callPrim<jlong>("getDurationMs", "()J", 0); }
int     ExoEngine::bufferedPercent()        { return callPrim<jint>("getBufferedPercent", "()I", 0); }
bool    ExoEngine::isPlaying()              { return callPrim<jboolean>("isPlaying", "()Z", false); }
qint64  ExoEngine::audioStartWallMs() { return callPrim<jlong>("audioStartWallMs", "()J", 0); }
bool    ExoEngine::hasRenderedFirstFrame()  { return callPrim<jboolean>("hasRenderedFirstFrame", "()Z", false); }
QString ExoEngine::errorString()            { return callString("getErrorString"); }
bool    ExoEngine::isErrorBeforeFirstFrame(){ return callPrim<jboolean>("isErrorBeforeFirstFrame", "()Z", false); }
int     ExoEngine::videoWidth()             { return callPrim<jint>("getVideoWidth", "()I", 0); }
int     ExoEngine::videoHeight()            { return callPrim<jint>("getVideoHeight", "()I", 0); }
float   ExoEngine::pixelWidthHeightRatio()  { return callPrim<jfloat>("getPixelWidthHeightRatio", "()F", 1.0f); }
float   ExoEngine::frameRate()              { return callPrim<jfloat>("getFrameRate", "()F", 0.0f); }
int     ExoEngine::tracksVersion()          { return callPrim<jint>("getTracksVersion", "()I", 0); }
QString ExoEngine::tracksJson()             { return callString("getTracksJson"); }
int     ExoEngine::cueVersion()             { return callPrim<jint>("getCueVersion", "()I", 0); }
QString ExoEngine::cueText()                { return callString("getCueText"); }
QString ExoEngine::statsJson()              { return callString("getStatsJson"); }
int     ExoEngine::loadErrors()             { return callPrim<jint>("getLoadErrors", "()I", 0); }
QString ExoEngine::drainLog()               { return callString("drainLog"); }
#endif   // Q_OS_ANDROID
