#pragma once
// C++ face of org.umediaplus.UmpExoPlayer — the Media3/ExoPlayer engine that is the primary player on
// Android TV (VlcVideoItem routes to it; libVLC stays as the fallback and the desktop engine).
//
// The Java side is a process-wide singleton with its own looper thread ("ump-exo"); every mutator
// here only POSTS to that thread and returns at once, and every getter reads a volatile snapshot the
// Java side keeps up to date — so nothing in this file can block the Qt GUI thread on the player.
// C++ -> Java is plain JNI by name (no registerNativeMethods anywhere in the project, see
// android-platform-integration): a missing or renamed Java method is a runtime JNI error, not a
// compile error, so every call clears the exception it may leave behind.
//
// Java -> C++ is one static native method, UmpExoPlayer.nativeEvent(int kind), called on the exo
// thread. It is routed through an immortal hub QObject onto the Qt thread (the same pattern as the
// audio-focus/media-session callbacks in VlcVideoItem.cpp): the pointer to whoever consumes the
// events is only ever read and written on the Qt thread, so a player item being destroyed while an
// event is in flight can never be dereferenced. Bursts of events coalesce into one queued call
// carrying a bit mask of the kinds that fired.
#include <QtGlobal>   // defines Q_OS_ANDROID — the guard below is meaningless before it
#ifdef Q_OS_ANDROID
#include <QJniObject>
#include <QString>
#include <QStringList>
#include <functional>

class ExoEngine
{
public:
    // Event kinds as the Java side numbers them (UmpExoPlayer.nativeEvent). Delivered as a bit mask
    // (1 << kind) because several usually arrive together.
    // EvSurfaceReleased: a detach (setVideoView with no view) has let go of the Surface — answered in
    // ExoEngine.cpp with a "teardown: exo detach N ms" line, never passed to the event sink.
    enum Kind { EvState = 1, EvTracks = 2, EvCues = 3, EvError = 4, EvFirstFrame = 5, EvVideoSize = 6,
                EvSurfaceReleased = 7 };
    enum PlayerState { StIdle = 0, StBuffering = 1, StPlaying = 2, StPaused = 3, StEnded = 4, StError = 5 };

    // True when org.umediaplus.UmpExoPlayer is in the APK and its singleton could be built. Cached
    // after the first answer; the reason for a "no" is in unavailableReason() (and logged once).
    static bool available();
    static QString unavailableReason();

    // Qt thread only. One consumer at a time; `owner` makes clearing safe when a new player item
    // registered before the old one was destroyed (only the registered owner can clear it).
    static void setEventSink(const void *owner, std::function<void(int mask)> sink);
    static void clearEventSink(const void *owner);
    // Whether `owner` is the item that last claimed the engine (its setEventSink): only that one may
    // stop it or take its Surface — an old item torn down late must not stop the new item's media.
    static bool isEventSinkOwner(const void *owner);

    // ---- mutators (non-blocking: posted to the exo thread) ----
    // Invalid object = clear the surface. Posted like the rest (it used to wait up to 1 s for the
    // detach): whoever takes the plane next is queued behind it on the Java side — ExoPlayer's next
    // attach by the exo looper's order, libVLC's claim by UmpVout.claimForVlc.
    static void setVideoView(const QJniObject &surfaceView);
    static void open(const QString &url, const QString &userAgent, const QString &referer,
                     const QStringList &subtitleUrls, qint64 startMs, const QString &optionsJson);
    static void play();
    static void pause();
    static void stop();
    static void seekTo(qint64 positionMs);
    static void setRate(float rate);
    static void setVolume(int volume0to125);
    static void setAudioDelayMs(int ms);
    static void setNormalize(bool on);
    static void selectAudio(const QString &trackId);
    static void selectSubtitle(const QString &trackId);   // "" = subtitles off
    static void setScalingMode(int mode);                  // 0 fit, 1 fill (crop), 2 stretch
    // An open is coming soon (the music player, while the first track resolves): build the player, prime
    // the audio path once per process, connect to recent googlevideo hosts. See UmpExoPlayer.warmUp.
    static void warmUp();

    // ---- snapshot getters (thread-safe on the Java side, never touch ExoPlayer) ----
    static int state();
    static qint64 positionMs();
    static qint64 durationMs();
    static int bufferedPercent();
    static bool isPlaying();
    static bool hasRenderedFirstFrame();
    static qint64 audioStartWallMs();
    static QString errorString();
    static bool isErrorBeforeFirstFrame();
    static int videoWidth();
    static int videoHeight();
    static float pixelWidthHeightRatio();
    static float frameRate();
    static int tracksVersion();
    static QString tracksJson();
    static int cueVersion();
    static QString cueText();
    static QString statsJson();
    static int loadErrors();
    static QString drainLog();
};
#endif   // Q_OS_ANDROID
