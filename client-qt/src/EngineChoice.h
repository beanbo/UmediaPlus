#pragma once
// WHICH ENGINE PLAYS — the one rule, shared by the player (VlcVideoItem::chooseEngine) and the stream
// request (Streams::playerEngine, which tells the gateway `&player=`). It used to be spelled twice and
// the copies drifted: an explicit "exo" with hwDecode off, or UMP_ENGINE=exo on the desktop, sent
// player=exo while libVLC played; and an APK built without the Java engine asked for exo on every
// episode (tv_debug.log: "engine: exo unavailable (… not in this APK)"), so the gateway withheld the
// H.264 copies of the CDN .avi files that the libVLC actually playing them needed. The gateway's
// choice of what to serve is only right if it is told what will really open the stream.
//
// Two levels, both cheap after the first call:
//   configured() — what the settings ask for: env UMP_ENGINE (also via ump_launch.env) if set, else
//                  QSettings "playerEngine" (default "auto"); "vlc" -> vlc; "auto"/"exo" -> exo on
//                  Android with hwDecode on (the TV video plane is ExoPlayer's only output), else vlc.
//                  Desktop: always vlc (the Media3 engine only exists on Android). Never touches JNI.
//   effective()  — what a playback started now will actually use: configured(), then the two vetoes
//                  that hold for EVERY media — a window that was opaque at startup (hwDecode switched
//                  on since; ExoPlayer under it would be sound over a black screen until a restart)
//                  and an APK without the Java engine (ExoEngine::available()).
// Per-media vetoes (a file ExoPlayer already failed on, a fallback in progress) stay in chooseEngine:
// the stream request is made before the answer — i.e. the file — is known.
#include <QSettings>
#include <QString>
#include <QSurfaceFormat>
#include "Settings.h"     // Settings::hwDecodeEnabled() — the one hwDecode default
#include "ExoEngine.h"    // (Android-only body; nothing on the desktop)

namespace EngineChoice {

// whyVlc: the reason when the answer is "vlc", in the wording the engine log lines have always used
// ("engine: vlc (<reason>)"); empty for "exo".
inline QString configured(QString *whyVlc = nullptr)
{
#ifdef Q_OS_ANDROID
    if (Settings::exoOnly()) {
        if (whyVlc) whyVlc->clear();
        return QStringLiteral("exo");
    }
    const QString env = qEnvironmentVariable("UMP_ENGINE").trimmed().toLower();
    const QString want = !env.isEmpty()
        ? env
        : QSettings().value(QStringLiteral("playerEngine"), QStringLiteral("auto")).toString().trimmed().toLower();
    QString why;
    if (want == QLatin1String("vlc"))
        why = !env.isEmpty() ? QStringLiteral("UMP_ENGINE=") + env : QStringLiteral("setting playerEngine=vlc");
    else if (!Settings::hwDecodeEnabled())
        why = QStringLiteral("hwDecode off");
    if (whyVlc) *whyVlc = why;
    return why.isEmpty() ? QStringLiteral("exo") : QStringLiteral("vlc");
#else
    if (whyVlc) *whyVlc = QStringLiteral("desktop build");
    return QStringLiteral("vlc");
#endif
}

inline QString effective(QString *whyVlc = nullptr)
{
    QString why;
    if (configured(&why) == QLatin1String("exo")) {
#ifdef Q_OS_ANDROID
        // main.cpp gives the window an alpha channel only when hwDecode was on at STARTUP.
        if (QSurfaceFormat::defaultFormat().alphaBufferSize() <= 0)
            why = QStringLiteral("window is opaque (hwDecode enabled after start; restart the app)");
        else if (!ExoEngine::available()) {   // first call builds the singleton (prewarm usually has)
            why = ExoEngine::unavailableReason();
            if (why.isEmpty()) why = QStringLiteral("ExoPlayer unavailable");
        }
#endif
    }
    if (whyVlc) *whyVlc = why;
    return why.isEmpty() ? QStringLiteral("exo") : QStringLiteral("vlc");
}

} // namespace EngineChoice
