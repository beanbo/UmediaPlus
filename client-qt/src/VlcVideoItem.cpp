#include "VlcVideoItem.h"

#include <cmath>

#include <QSGSimpleTextureNode>
#include <QQuickWindow>
#include <QSGTexture>
#include <QImage>
#include <QVariantMap>
#include <QUrl>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <vector>
#include <QDateTime>
#include <QSettings>
#include <QThread>
#include <QLibrary>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "DebugRelay.h"   // debug builds: stage breadcrumbs around the crash-prone libVLC bring-up
#include "Settings.h"     // Settings::hwDecodeEnabled() — the one hwDecode default
#include "EngineChoice.h" // which engine plays — the rule Streams tells the gateway too
#include "ScreenAwake.h"  // the screen-on hold, shared with the launcher's screensaver
#include "VideoCaps.h"    // umpVideoCapsPrewarm(): the decoder list asked off the GUI thread at startup

// Debug breadcrumb: set when the CURRENT media has delivered its first decoded frame (single active
// player in this app, so one flag suffices; reset in play()).
static std::atomic<bool> s_umpFirstFrame{false};

// Which decoder libVLC ACTUALLY opened for the current media. ":codec=mediacodec_ndk,all" is a
// preference, not a promise — when MediaCodec refuses a stream the ",all" fallback quietly hands it
// to avcodec, and the two need opposite surface handling (software frames want the buffer pinned to
// the video size, MediaCodec owns the buffer itself). Deciding from the option we PASSED left the
// fallback in a third state nobody had measured; this is the observed truth, set from libVLC's own
// module log. Reset in play().
static std::atomic<bool> s_umpSoftwareVideoDecoder{false};

#if defined(Q_OS_ANDROID)
#include <QJniObject>
#include <QJniEnvironment>
#include <QGuiApplication>
#include <QPointer>
#include <QThreadPool>
#include <jni.h>
#include <android/log.h>
#include <cstdarg>
#include <QSurfaceFormat>
#include "YuvVideoNode.h"
#include "ExoEngine.h"
// Route libVLC's log to Android logcat (tag "VLClog") — on Android libVLC otherwise logs to stderr,
// which is discarded. Lets us see the chosen audio-output / decoder module during diagnosis.
static void umpVlcLog(void *, int level, const libvlc_log_t *, const char *fmt, va_list args)
{
    const int prio = level >= LIBVLC_ERROR ? ANDROID_LOG_ERROR
                   : level >= LIBVLC_WARNING ? ANDROID_LOG_WARN : ANDROID_LOG_INFO;
    char buf[512];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(buf, sizeof(buf), fmt, copy);
    va_end(copy);
    __android_log_print(prio, "VLClog", "%s", buf);
    // Mirror only the module-selection lines into the gateway telemetry (no adb on the TV): they say
    // whether MediaCodec or the software avcodec is decoding — the difference behind "low fps".
    if (strstr(buf, "mediacodec") || strstr(buf, "avcodec") || strstr(buf, "Using ")
        || strstr(buf, "decoder") || strstr(buf, "hardware")
        // The lines that actually explain a broken picture: MediaCodec's reported geometry, the
        // converter chain, and pool exhaustion (frozen picture with audio still running).
        || strstr(buf, "output:") || strstr(buf, "stride") || strstr(buf, "crop")
        || strstr(buf, "Failed to adapt") || strstr(buf, "filter") || strstr(buf, "vmem")
        || strstr(buf, "pool") || strstr(buf, "planes"))
        UmpDebug::note(QStringLiteral("VLC: ") + QString::fromUtf8(buf));
}

// Always-on (debug builds) MODULE-SELECTION telemetry — the cheap sibling of the verbose log above.
// Every sharpness/lag round so far stalled on the same blind spot: not knowing which vout/decoder
// libVLC actually picked on the TV. The "using %s module \"%s\"" lines answer that in ~a dozen
// lines per media open; everything else is rejected on the FORMAT string alone (two strstr, no
// formatting), so the decode-thread cost the verbose log was retired for does not come back.
static void umpVlcModuleLog(void *, int level, const libvlc_log_t *, const char *fmt, va_list args)
{
    // Module picks answer half the question ("what did libVLC choose"). The vout's own resize
    // events answer the other half — what size it believes it is drawing into — and that is the
    // ENTIRE zoomed-corner class of bug: a display size larger than the pinned Surface buffer puts
    // a window-sized viewport into a 640×352 buffer, so the panel shows one magnified corner. Our
    // own "plane geom" line only proves what WE asked for; this one is libVLC answering.
    //
    // Plus every WARNING and ERROR libVLC raises, whatever module it comes from. The picture on the
    // TV can freeze for seconds while the sound keeps playing, and the 4-second stats line only says
    // THAT the decoder stopped producing frames, never why — the module's own complaint does, and
    // these old XviD rips give it plenty to complain about (975 seven-byte N-VOP frames per episode:
    // DivX packed bitstream, the thing Amlogic's MediaCodec is known to mishandle). Warnings are
    // rare, and the level is an int compare — cheaper than the strstr chain below, so this costs the
    // decode thread nothing in the normal case.
    const bool wanted = level >= LIBVLC_WARNING
                     || (strstr(fmt, "module") && strstr(fmt, "using"))
                     || strstr(fmt, "VoutDisplayEvent")     // "…'resize' %dx%d" — the display size
                     || strstr(fmt, "original format");     // source size the placement is fitted to
    if (!wanted)
        return;
    char buf[256];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(buf, sizeof(buf), fmt, copy);
    va_end(copy);
    // The one line that says which decoder really took the stream (see s_umpSoftwareVideoDecoder).
    if (strstr(buf, "video decoder module")) {
        if (strstr(buf, "avcodec"))
            s_umpSoftwareVideoDecoder.store(true);
        else if (strstr(buf, "mediacodec"))
            s_umpSoftwareVideoDecoder.store(false);
    }
    // Tag the two kinds apart in the log: a complaint is what you grep for when the picture froze.
    UmpDebug::note((level >= LIBVLC_ERROR    ? QStringLiteral("VLC ERR: ")
                  : level >= LIBVLC_WARNING  ? QStringLiteral("VLC WARN: ")
                                             : QStringLiteral("VLC module: "))
                   + QString::fromUtf8(buf));
}
#endif

#if defined(Q_OS_WIN) && defined(UMP_VLC4)
#include "D3D11VideoSink.h"
#include "VideoEnhance.h"
#include <QSettings>
#include <QSGRendererInterface>
#include <rhi/qrhi.h>
#include <private/qsgplaintexture_p.h>
#include <private/qquickwindow_p.h>
#endif

// libVLC 3.x vs 4.x shims for the calls/events that changed signature/name.
#if UMP_VLC4
#  define UMP_EVENT_END libvlc_MediaPlayerStopping     // 4.x: closest to 3.x EndReached
#else
#  define UMP_EVENT_END libvlc_MediaPlayerEndReached
#endif
namespace {
inline void umpStop(libvlc_media_player_t *mp) {
#if UMP_VLC4
    libvlc_media_player_stop_async(mp);   // 3.x libvlc_media_player_stop became async in 4.x
#else
    libvlc_media_player_stop(mp);
#endif
}
inline void umpSetTime(libvlc_media_player_t *mp, libvlc_time_t t) {
#if UMP_VLC4
    libvlc_media_player_set_time(mp, t, false);   // 4.x added a b_fast arg
#else
    libvlc_media_player_set_time(mp, t);
#endif
}
// The player events the item listens to — subscribed in setupMediaPlayer and, from the same list,
// unsubscribed before a player is handed to the reaper thread (retireVlcPlayer). One list on purpose:
// libvlc_event_detach() aborts the process on a listener that was never attached.
inline void umpEvents(libvlc_media_player_t *mp, libvlc_callback_t cb, void *opaque, bool attach) {
    static const libvlc_event_type_t kinds[] = {
        libvlc_MediaPlayerPlaying, libvlc_MediaPlayerPaused, libvlc_MediaPlayerBuffering,
        libvlc_MediaPlayerEncounteredError, UMP_EVENT_END };
    libvlc_event_manager_t *em = libvlc_media_player_event_manager(mp);
    for (const libvlc_event_type_t k : kinds) {
        if (attach)
            libvlc_event_attach(em, k, cb, opaque);
        else
            libvlc_event_detach(em, k, cb, opaque);   // returns once no callback of it is running
    }
}
#if UMP_VLC4
// Select a 4.x track by its psz_id via the POINTER API (libvlc_media_player_select_track). This is
// the canonical, reliable path — select_tracks_by_ids proved flaky in this vendored build (the UI
// updated but the track never actually switched). Walks the current tracklist for the matching id.
inline void umpSelectTrackById(libvlc_media_player_t *mp, libvlc_track_type_t type, const QString &id) {
    if (!mp) return;
    if (libvlc_media_tracklist_t *tl = libvlc_media_player_get_tracklist(mp, type, false)) {
        const size_t n = libvlc_media_tracklist_count(tl);
        for (size_t i = 0; i < n; ++i) {
            const libvlc_media_track_t *t = libvlc_media_tracklist_at(tl, i);
            if (t && t->psz_id && id == QString::fromUtf8(t->psz_id)) {
                libvlc_media_player_select_track(mp, t);
                break;
            }
        }
        libvlc_media_tracklist_delete(tl);
    }
}
#endif
} // namespace

#ifdef Q_OS_ANDROID
// The item that last claimed the shared video layer (attachAndroidSurface for libVLC, playExo for
// ExoPlayer). Qt thread only. Only that item may park the layer on its way out (see the destructor).
static const VlcVideoItem *&umpPlaneOwner()
{
    static const VlcVideoItem *owner = nullptr;
    return owner;
}
static bool umpMayReleaseMedia(const VlcVideoItem *item);   // with the audio-focus routing below

// ---- libVLC teardown off the GUI thread (perf-audit P4) -----------------------------------------
// libvlc_media_player_stop() joins the input, decoder and vout threads and lets go of MediaCodec and
// the AudioTrack — ~2 s on the TV for the music player ("music player closed in … ms" marks) — and
// the player's and the instance's releases follow. All of it ran on the GUI thread at every player
// exit. A player on the video plane goes to the reaper thread instead: ONE thread, so a player is
// always gone before its instance, and teardowns of several items run in the order they were asked.
//
// Until a retired player is gone it is still CONNECTED to the plane's Surface (its decoder or vout),
// and a Surface takes one producer at a time: every claim of the plane waits for umpVlcRetiring() to
// fall to 0 first — libVLC's in vlcPlaneWait()/attachAndroidSurface(), ExoPlayer's in play() — on a
// timer, never by blocking. Players with vmem callbacks are never retired (see m_mpVmem).
static std::atomic<int> s_umpVlcRetiring{0};

static int umpVlcRetiring() { return s_umpVlcRetiring.load(); }

static QThreadPool *umpReaper()
{
    static QThreadPool *pool = [] {
        auto *p = new QThreadPool;   // never deleted: a teardown may still be running at exit
        p->setMaxThreadCount(1);
        p->setExpiryTimeout(-1);     // one thread for good: libVLC attaches it to the JVM only once
        return p;
    }();
    return pool;
}

// Stops and releases `mp`, then releases `vlc` (either may be null), on the reaper thread. `awindow`
// is the AWindow reference the player was handed: libVLC may dereference it from its own threads
// until the player is gone (header note on m_awindow), so a copy rides along and is dropped on the
// Qt thread afterwards, where a JNIEnv is always at hand.
static void umpRetire(libvlc_media_player_t *mp, libvlc_instance_t *vlc, const QJniObject &awindow)
{
    if (!mp && !vlc)
        return;
    if (mp)
        s_umpVlcRetiring.fetch_add(1);   // only a player holds the plane; an instance alone does not
    auto *aw = new QJniObject(awindow);
    umpReaper()->start([mp, vlc, aw] {
        QElapsedTimer t;
        t.start();
        if (mp) {
            umpStop(mp);
            libvlc_media_player_release(mp);
            s_umpVlcRetiring.fetch_sub(1);
            UmpDebug::note(QStringLiteral("teardown: vlc stop %1 ms (reaper thread)").arg(t.elapsed()));
        }
        if (vlc)
            libvlc_release(vlc);
        if (QCoreApplication *app = QCoreApplication::instance())
            QMetaObject::invokeMethod(app, [aw] { delete aw; }, Qt::QueuedConnection);
        // (no app: the process is going away, and so does the reference)
    });
}

// The plane wait (vlcPlaneWait / planeWaitTick). The Surface gets kSurfaceWaitMs once no libVLC
// player holds the plane any more: the old blocking loop's 1 s plus room for ExoPlayer's detach,
// which libVLC's claim now queues behind instead of this thread waiting for it before. A player still
// stopping on the reaper thread is waited for up to kPlaneHeldMaxMs — a stop that never ends must not
// hold the next film forever.
static constexpr qint64 kSurfaceWaitMs = 1500;
static constexpr qint64 kPlaneHeldMaxMs = 5000;
#endif

VlcVideoItem::VlcVideoItem(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
    // Default buffer until format_cb learns the real source size (avoids an empty buffer if a frame
    // ever arrives first). Sized to source aspect in format_cb.
    m_vw = 1280; m_vh = 720;
    m_vlcBuf.resize(m_vw * m_vh * 4);
    m_imgBuf.resize(m_vw * m_vh * 4);

    m_poll.setInterval(250);
    connect(&m_poll, &QTimer::timeout, this, &VlcVideoItem::poll);
#ifdef Q_OS_ANDROID
    // The video layer is a separate View: follow this item whenever it moves or resizes (player ↔ PiP).
    connect(this, &QQuickItem::widthChanged, this, [this] { syncSurfaceGeometry(); emit videoRectChanged(); });
    connect(this, &QQuickItem::heightChanged, this, [this] { syncSurfaceGeometry(); emit videoRectChanged(); });
    connect(this, &QQuickItem::xChanged, this, [this] { syncSurfaceGeometry(); });
    connect(this, &QQuickItem::yChanged, this, [this] { syncSurfaceGeometry(); });
    // Hidden = PARKED, not setVisible(false) (perf audit 03.11.2026, P4): Main.qml hides the player item
    // as the page closes, just before destroying it, and View.GONE destroyed the shared layer's Surface
    // at every close — against the park() design (UmpVout.park) — so the next start waited for a
    // brand-new one through the Android UI thread ("video view attached (surface pending)" in 16 of 77
    // opens). Parked, the Surface stays alive under the opaque UI; shown again, the layer takes the
    // item's rectangle back.
    connect(this, &QQuickItem::visibleChanged, this, [this] {
        if (m_surfaceMode && m_vout.isValid()) {
            if (isVisible()) {
                m_vout.callMethod<void>("unpark", "()V");
                QJniEnvironment().checkAndClearExceptions();
                syncSurfaceGeometry();
            } else {
                m_vout.callMethod<void>("park", "()V");
                QJniEnvironment().checkAndClearExceptions();
            }
        }
    });
    // Leaving the app must stop the soundtrack: see applyAppState for why only Suspended/Hidden
    // count as "left" and Inactive deliberately does not.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, &VlcVideoItem::applyAppState);
    // exo -> vlc fallback: wait (without blocking) until ExoPlayer has let go of the Surface.
    m_fallbackTimer.setInterval(50);
    connect(&m_fallbackTimer, &QTimer::timeout, this, [this] {
        const qint64 el = m_fallbackClock.elapsed();
        // A Surface takes ONE connected producer. ExoPlayer releases its codec on its own threads
        // after stop(); libVLC's MediaCodec connecting before that fails to configure and silently
        // drops to the software decoder. 200 ms minimum, then idle-or-1.5 s.
        if (el < 200 || (el < 1500 && ExoEngine::state() != ExoEngine::StIdle))
            return;
        m_fallbackTimer.stop();
        play();   // m_vlcForNextPlay (and, for a file problem, umpExoFailed()) -> libVLC
    });
    m_planeWait.setInterval(20);
    connect(&m_planeWait, &QTimer::timeout, this, &VlcVideoItem::planeWaitTick);
#endif

    // Whole-scene frame rate: frameSwapped fires once per composited window frame. Comparing it with
    // the decode/paint counters separates "the video path drops frames" from "the entire UI renders
    // at 1 fps" — with copy/upload measured at ~1 ms, that distinction is the whole diagnosis.
    connect(this, &QQuickItem::windowChanged, this, [this](QQuickWindow *w) {
        if (!w) return;
#ifdef Q_OS_ANDROID
        // Main.qml SCALES a fixed 1920x1080 stage to the window, so a window resize (rotation, the
        // system bars, a display mode with another resolution) moves this item on screen without any
        // of its own x/y/width/height changing — and the plane stayed where the old window put it:
        // a 1077x604 view parked at y=897 of a 2400x1080 screen, three quarters of the picture off
        // screen (emulator, 23.09: the activity came up portrait and turned landscape). Queued, so
        // the stage's scale binding has caught up with the new size before the scene rect is read.
        const auto replace = [this] {
            QMetaObject::invokeMethod(this, [this] { syncSurfaceGeometry(); }, Qt::QueuedConnection);
        };
        connect(w, &QWindow::widthChanged, this, replace);
        connect(w, &QWindow::heightChanged, this, replace);
#endif
        connect(w, &QQuickWindow::frameSwapped, this, [this] {
            if (++m_winFrames >= 10) {
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (m_winMs > 0) {
                    const qint64 dt = now - m_winMs;
                    if (dt > 0) UmpDebug::state().winFps = int(m_winFrames * 1000 / dt);
                }
                m_winMs = now;
                m_winFrames = 0;
            }
        }, Qt::DirectConnection);
    });
}

VlcVideoItem::~VlcVideoItem()
{
    m_poll.stop();
    UmpScreenAwake::hold(this, false);
#ifdef Q_OS_ANDROID
    m_fallbackTimer.stop();
    m_planeWait.stop();
    if (umpMayReleaseMedia(this))
        releaseAudioFocus();  // hand the audio (and the transport keys) back before we disappear
    // ExoPlayer is a process-wide singleton that outlives this item: stop it and take the Surface
    // away from it BEFORE the layer is parked, and stop routing its events here (the next player
    // item registers itself on its own play()).
    // Both only while this item still owns them. QML's Loader deletes a page with deleteLater(), so
    // when one player page replaces another in a single pass (the video saver woken by «Трой, покажи
    // квартиру» -> the 3D player) this destructor ran AFTER the new item's play(): it stopped the live
    // stream just opened in the same ExoPlayer, took its Surface and parked the shared layer under it.
    // No frame for 30 s, then libVLC (tv_debug.log 27.10.2026 15:48, 18:52; at 19:46, with the saver
    // on libVLC and nothing to stop, the 3D showed its first frame in 0.27 s).
    const bool ownsPlane = umpPlaneOwner() == this;
    if (ownsPlane)
        umpPlaneOwner() = nullptr;
    if (exoActive() && ExoEngine::isEventSinkOwner(this)) {
        ExoEngine::stop();
        ExoEngine::setVideoView(QJniObject());
    } else if (exoActive()) {
        UmpDebug::note(QStringLiteral("player item gone after a newer one took ExoPlayer: its media and "
                                      "the video layer left alone"));
    }
    ExoEngine::clearEventSink(this);
    // The player's AWindow reference, taken before detachAndroidSurface() drops the member: a player
    // retired below is stopped later, on the reaper thread, and needs it valid until then.
    const QJniObject awindow = m_awindow;
    if (ownsPlane)
        detachAndroidSurface();   // remove the video layer before the player goes away
    if (m_mp && !m_mpVmem) {
        // On the plane: stopped and released off the GUI thread, the instance after it (umpRetire).
        umpEvents(m_mp, event_cb, this, false);   // nothing of it reaches this item from here on
        umpRetire(m_mp, m_vlc, awindow);
        m_mp = nullptr;
        m_vlc = nullptr;
    }
#endif
    if (m_mp) {
        QElapsedTimer stopClock;
        stopClock.start();
        umpStop(m_mp);
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
        if (m_gpuMode)
            D3D11VideoSink::detachOutput(m_mp);   // unhook before release so cleanup can't touch m_sink
        else
#endif
            libvlc_video_set_callbacks(m_mp, nullptr, nullptr, nullptr, nullptr);
        libvlc_media_player_release(m_mp);
        UmpDebug::note(QStringLiteral("teardown: vlc stop %1 ms (GUI thread)").arg(stopClock.elapsed()));
    }
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    releaseQtTextures();
    if (m_qtDev) { m_qtDev->Release(); m_qtDev = nullptr; }   // QI'd from Qt's device → we own this ref
    delete m_sink; m_sink = nullptr;
#endif
#ifndef Q_OS_ANDROID
    if (m_vlcWarm.valid())   // warmed up, never played: the instance is still ours to release
        if (libvlc_instance_t *warm = m_vlcWarm.get())
            libvlc_release(warm);
#else
    // The last reference to an instance unloads its modules: that, too, on the reaper thread — and
    // behind a player of ours that may still be stopping there (stop() retired it).
    if (m_vlc) {
        umpRetire(nullptr, m_vlc, QJniObject());
        m_vlc = nullptr;
    }
#endif
    if (m_vlc)
        libvlc_release(m_vlc);
}

// Stream CDNs are fetched directly by libVLC. If the environment sets an http(s) proxy that cannot
// route to them (e.g. a sandbox proxy), libVLC would hang — clear it before the instance exists so
// libVLC connects directly. The gateway is localhost (in no_proxy), so this does not affect it, and on
// a normal user machine there is no proxy set, making this a no-op.
static void umpClearProxyEnv()
{
    qunsetenv("http_proxy");  qunsetenv("https_proxy");
    qunsetenv("HTTP_PROXY");  qunsetenv("HTTPS_PROXY");
    qunsetenv("ALL_PROXY");   qunsetenv("all_proxy");
}

// The libVLC instance with the app's arguments. Called by ensurePlayer() and, on the desktop, on
// warmUp()'s worker thread: it touches nothing but its own locals.
//
// The compressor-* values tune «Ровная громкость» on libVLC (umpApplyLevel switches the filter itself on
// per player); they do nothing while the filter is off. Measured 06.11.2026 by running VLC 3.0.21 over
// 10-15 min of three films (I, Robot; The Wild Robot; Ford v Ferrari) and ffmpeg's ebur128 over the
// result: loudness range 14-18 LU -> 6-9 LU, the films 6.4 dB apart -> 2.1 dB, no clipping, and the same
// level as ExoPlayer's Leveller (-19..-21 LUFS), so a fall-back from one engine to the other does not jump
// in volume. normvol after it (tried) only made everything quieter.
static libvlc_instance_t *umpVlcNew(bool verbose, bool subtitleBox, int subtitleBottomPercent)
{
    QList<QByteArray> argv{ QByteArrayLiteral("--no-video-title-show"),
                            verbose ? QByteArrayLiteral("--verbose=2") : QByteArrayLiteral("--quiet"),
                            QByteArrayLiteral("--compressor-rms-peak=0"),         // RMS detector
                            QByteArrayLiteral("--compressor-attack=5"),
                            QByteArrayLiteral("--compressor-release=600"),
                            QByteArrayLiteral("--compressor-threshold=-32"),
                            QByteArrayLiteral("--compressor-ratio=10"),
                            QByteArrayLiteral("--compressor-knee=8"),
                            QByteArrayLiteral("--compressor-makeup-gain=12") };
    argv << QByteArray("--freetype-background-opacity=") + (subtitleBox ? "185" : "0")
         << QByteArray("--freetype-outline-thickness=") + (subtitleBox ? "1" : "3")
         << QByteArray("--sub-margin=") + QByteArray::number(1080 * qBound(2, subtitleBottomPercent, 22) / 100);
    // Diagnostic hook: extra libVLC instance arguments, space separated. The only way to try a vout
    // or codec option on a device without rebuilding — on Android it comes from ump_launch.env
    // (see main.cpp), which is how the android_display failure was narrowed down.
    for (const QByteArray &extra : qgetenv("UMP_VLC_ARGS").split(' '))
        if (!extra.trimmed().isEmpty())
            argv << extra.trimmed();
    std::vector<const char *> args;
    args.reserve(size_t(argv.size()));
    for (const QByteArray &a : argv)
        args.push_back(a.constData());
    return libvlc_new(int(args.size()), args.data());
}

// «Ровная громкость» on libVLC: VLC's compressor in the player's audio filter chain.
//
// libVLC 3 has no API for it, and the obvious ways do nothing (checked 06.11.2026 against libvlc.dll
// 3.0.21 with the verbose log): "--audio-filter" on the instance and ":audio-filter" on the media are both
// shadowed by the media player's own, empty "audio-filter" variable, which the audio output inherits. So
// the ":audio-filter=normvol" media option of the old «Нормализация звука» never did anything. What works
// is what libvlc_media_player_set_equalizer does inside: set that variable on the player (libvlccore's
// var_SetChecked; the player IS a vlc object), then have the audio output built again, because libVLC 3
// builds it in libvlc_media_player_new already, with the empty list: libvlc_audio_output_set drops it and
// builds a new one. Done with no input running (after set_media, before play), and only when the wanted
// state differs from the player's.
//
// libVLC 4 keeps another copy of the variable on its internal vlc_player, out of reach: there (the
// desktop's RTX build) the option is not available.
static void umpApplyLevel(libvlc_media_player_t *mp, bool on, int &applied)
{
    if (!mp || applied == int(on)) return;
#if defined(UMP_VLC4)
    if (on) UmpDebug::note(QStringLiteral("level: not available on libVLC 4"));
    applied = int(on);
#else
    union Value { int64_t i; bool b; float f; char *psz; void *p; struct { int32_t x, y; } coords; };
    using VarSetChecked = int (*)(void *, const char *, int, Value);
    constexpr int kVarString = 0x0040;   // VLC_VAR_STRING
#if defined(Q_OS_ANDROID)
    static const auto setVar = reinterpret_cast<VarSetChecked>(QLibrary::resolve(QStringLiteral("vlc"), "var_SetChecked"));
    QByteArray aout("android_audiotrack");   // what libVLC picks by itself there (tv_debug.log: every session)
#else
    static const auto setVar = reinterpret_cast<VarSetChecked>(QLibrary::resolve(QStringLiteral("libvlccore"), "var_SetChecked"));
    QByteArray aout("mmdevice");             // Windows' default
#endif
    const char *ver = libvlc_get_version();
    if (!setVar || !ver || ver[0] != '3') {
        UmpDebug::note(QStringLiteral("level: cannot set the audio filter (libVLC %1%2)")
                           .arg(QString::fromLatin1(ver ? ver : "?"),
                                setVar ? QString() : QStringLiteral(", no var_SetChecked")));
        applied = int(on);
        return;
    }
    // UMP_VLC_ARGS may pin another output (--aout=adummy in a silent test run): keep that one.
    for (const QByteArray &a : qgetenv("UMP_VLC_ARGS").split(' '))
        if (a.startsWith("--aout="))
            aout = a.mid(7);
    Value v{};
    v.psz = const_cast<char *>(on ? "compressor" : "");
    const int rc = setVar(mp, "audio-filter", kVarString, v);
    const int rcOut = rc == 0 ? libvlc_audio_output_set(mp, aout.constData()) : -1;
    UmpDebug::note(QStringLiteral("level: %1 (var %2, aout %3 %4)")
                       .arg(on ? QStringLiteral("compressor on") : QStringLiteral("off"))
                       .arg(rc).arg(QString::fromLatin1(aout)).arg(rcOut));
    applied = int(on);
#endif
}

void VlcVideoItem::ensurePlayer()
{
    if (m_vlc) {
        // The instance survives an ExoPlayer turn, the media player does not (releaseVlcForExo):
        // rebuild just that when libVLC gets the next media.
        if (!m_mp)
            setupMediaPlayer();
        return;
    }
    umpClearProxyEnv();
    UmpDebug::mark(QStringLiteral("vlc-ensure"));
    const QByteArray logPath = qgetenv("UMP_VLC_LOG");
#if defined(Q_OS_ANDROID)
    // Hand libVLC the JavaVM by loading libvlcjni (its JNI_OnLoad captures the VM into libvlccore), so
    // the native Android audio output (android_audiotrack) and MediaCodec hw decoder become usable —
    // the bare C-API path otherwise has no VM and falls back to no audio. Tolerate failure: software
    // video via the vmem path still works without it. Verbose → logcat so the aout choice is visible.
    QJniObject::callStaticMethod<void>("java/lang/System", "loadLibrary", "(Ljava/lang/String;)V",
                                       QJniObject::fromString("vlcjni").object<jstring>());
    QJniEnvironment().checkAndClearExceptions();
    UmpDebug::mark(QStringLiteral("vlcjni-loaded"));
    // libVLC's verbose log was on to find out which decoder was picked. That question is answered,
    // and every line costs a formatted string + a mutex on the decode thread — so it is back to
    // opt-in via UMP_VLC_LOG.
    const bool verbose = !logPath.isEmpty();
#else
    const bool verbose = !logPath.isEmpty();
#endif
#ifdef Q_OS_ANDROID
    m_vlc = umpVlcNew(verbose, m_subtitleBox, m_subtitleBottomPercent);
#else
    // warmUp() may have built it already, or be about to: one instance, never two.
    m_vlc = m_vlcWarm.valid() ? m_vlcWarm.get() : umpVlcNew(verbose, m_subtitleBox, m_subtitleBottomPercent);
#endif
    if (!m_vlc) { UmpDebug::mark(QStringLiteral("libvlc-NULL")); setStatus(QStringLiteral("libvlc_new FAILED")); return; }
    UmpDebug::mark(QStringLiteral("libvlc-ok"));

#if defined(Q_OS_ANDROID)
    if (verbose) libvlc_log_set(m_vlc, umpVlcLog, nullptr);   // libVLC log -> logcat + telemetry
    else
        // Installed unconditionally, not just with the debug tools on: besides the telemetry it is
        // where s_umpSoftwareVideoDecoder learns which decoder actually opened, and the surface path
        // needs that answer in every build. Everything is rejected on the format string alone.
        libvlc_log_set(m_vlc, umpVlcModuleLog, nullptr);
#endif
    if (verbose && !logPath.isEmpty()) {   // desktop: log to a file; Android: libVLC logs to logcat
        if (FILE *f = fopen(logPath.constData(), "w")) {
            setvbuf(f, nullptr, _IONBF, 0);   // unbuffered: logs hit disk even while the app runs
            libvlc_log_set_file(m_vlc, f);
        }
    }

    setupMediaPlayer();
}

// Create the media player and wire decode/GPU output + event callbacks. Factored out of ensurePlayer
// so reload() can rebuild the player when the user toggles RTX enhancement mid-stream (the GPU-vs-CPU
// decision lives here).
void VlcVideoItem::setupMediaPlayer()
{
    if (!m_vlc) return;
    m_mp = libvlc_media_player_new(m_vlc);
    m_vlcLevel = -1;   // its audio filter chain as libvlc_media_player_new left it: see umpApplyLevel
    UmpDebug::mark(m_mp ? QStringLiteral("mediaplayer-ok") : QStringLiteral("mediaplayer-NULL"));

#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    // GPU path (RTX): only if the user enabled "Улучшение видео (NVIDIA RTX)" AND the platform supports
    // it. libVLC then renders into a D3D11 texture we present via Qt's RHI (docs/19). Falls back to CPU
    // on any failure, so the working player is never at risk.
    if (QSettings().value(QStringLiteral("videoEnhance"), false).toBool() && VideoEnhance::supportsVsr()) {
        m_sink = new D3D11VideoSink();
        if (m_sink->init() && m_sink->attach(m_mp)) {
            m_gpuMode = true;
            emit gpuActiveChanged();
            m_sink->setFrameCallback([this] {
                QMetaObject::invokeMethod(this, [this] { update(); }, Qt::QueuedConnection);
            });
            setStatus(QStringLiteral("gpu"));
        } else {
            delete m_sink; m_sink = nullptr;
        }
    }
#endif

#ifdef Q_OS_ANDROID
    // Video-plane path: hand libVLC a real SurfaceView (via org.videolan.libvlc.AWindow) so decoded
    // frames go straight to the TV's video layer. That is what puts them through the panel's picture
    // engine / NPU, allows the decoder's own hardware path (MediaCodec direct rendering), and lets
    // the video run at the panel's native resolution instead of the upscaled UI layer.
    // Mutually exclusive with the vmem callbacks below — libVLC uses one output or the other.
    if (m_hwDecode) {
        m_surfaceMode = attachAndroidSurface();
        emit surfaceActiveChanged();
    }
#endif

    m_mpVmem = !m_gpuMode && !m_surfaceMode;
    if (m_mpVmem) {
        libvlc_video_set_callbacks(m_mp, lock_cb, unlock_cb, display_cb, this);
        // Decode into a source-aspect RGBA buffer (not a fixed 16:9 one) so non-16:9 video isn't squished.
        libvlc_video_set_format_callbacks(m_mp, format_cb, cleanup_cb);
    }

    umpEvents(m_mp, event_cb, this, true);
}

// Tear down and recreate the media player so a changed RTX-enhance setting takes effect. The caller
// (PlayerScreen) re-issues play() + resumes the saved position. Keeps the libVLC instance (m_vlc).
void VlcVideoItem::reload(bool renewSubtitleRenderer)
{
    if (exoActive()) return;   // a libVLC-player rebuild (RTX toggle, desktop); nothing to rebuild here
    if (!m_vlc) { ensurePlayer(); return; }
    // Preserve the user's audio/subtitle choice across the rebuild (same media, new player).
    m_pendingAudio = m_audioTrack;
    m_pendingSub = m_subtitleTrack;
    m_poll.stop();
    if (m_mp) {
        umpStop(m_mp);
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
        if (m_gpuMode)
            D3D11VideoSink::detachOutput(m_mp);   // unhook before release so cleanup can't touch m_sink
        else
#endif
            libvlc_video_set_callbacks(m_mp, nullptr, nullptr, nullptr, nullptr);
        libvlc_media_player_release(m_mp);
        m_mp = nullptr;
    }
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    releaseQtTextures();
    delete m_sink; m_sink = nullptr;
    if (m_gpuMode) { m_gpuMode = false; emit gpuActiveChanged(); }
#endif
#ifdef Q_OS_ANDROID
    // Release the video plane binding so setupMediaPlayer() re-decides surface-vs-vmem from the
    // CURRENT m_hwDecode (play() flips it per media for legacy .avi). Strictly after the player
    // release above — libVLC dereferences the AWindow from its own threads until then (see the
    // header note on m_awindow). detach parks the shared layer; its Surface stays alive for reuse.
    if (m_surfaceMode) {
        detachAndroidSurface();
        emit surfaceActiveChanged();   // QML paints the opaque background the texture path needs
    }
#endif
    if (renewSubtitleRenderer) {
        libvlc_release(m_vlc);
        m_vlc=umpVlcNew(!qgetenv("UMP_VLC_LOG").isEmpty(), m_subtitleBox, m_subtitleBottomPercent);
        if (!m_vlc) { setStatus(QStringLiteral("error")); return; }
    }
    setupMediaPlayer();
}

// ---- libVLC callbacks (libVLC thread) --------------------------------------

void *VlcVideoItem::lock_cb(void *opaque, void **planes)
{
    auto *self = static_cast<VlcVideoItem *>(opaque);
    if (self->m_yuvMode) {
        // Decode straight into the write slot of the NV12 triple buffer (Y plane + interleaved UV).
        // The slot index is handed back to libVLC as the picture token: display_cb receives EXACTLY
        // this value, so publishing is based on which buffer was actually filled instead of guessing
        // from m_writeIdx (a redisplay without a fresh lock used to publish an untouched slot).
        QMutexLocker lk(&self->m_mutex);
        const int idx = self->m_writeIdx;
        uchar *base = reinterpret_cast<uchar *>(self->m_yuvBuf[idx].data());
        planes[0] = base;
        planes[1] = base + qsizetype(self->m_yPitch) * self->m_vh;
        ++self->m_lockCalls;
        return reinterpret_cast<void *>(static_cast<intptr_t>(idx + 1));   // +1: nullptr is "no token"
    }
    planes[0] = self->m_vlcBuf.data();
    return nullptr;
}
void VlcVideoItem::unlock_cb(void *, void *, void *const *) {}

// Called by libVLC once the source format is known: pick an RV32 buffer that keeps the source aspect
// ratio (capped to bound memory/CPU). The QML side then letterboxes/pillarboxes the texture.
unsigned VlcVideoItem::format_cb(void **opaque, char *chroma, unsigned *width, unsigned *height,
                                 unsigned *pitches, unsigned *lines)
{
    auto *self = static_cast<VlcVideoItem *>(*opaque);
    const unsigned inW = *width ? *width : 1280u;
    const unsigned inH = *height ? *height : 720u;
    unsigned w = inW, h = inH;
    // Geometry policy. Rescaling here makes libVLC insert a converter chain — the only path where the
    // picture in our buffer is produced by a module OTHER than the decoder, and the prime suspect for
    // the duplicated / green / banded frames the hardware decoder produced on the TV. So with hardware
    // decoding we take the decoder's own geometry untouched. With the software decoder (the default)
    // that chain is well behaved and has been frame-exact for months, and a 1280 cap keeps a 1080p
    // source affordable on a 32-bit TV CPU — so the cap stays there.
    if (!self->m_hwDecode) {
        const unsigned cap = 1280u;
        if (w > cap) { h = static_cast<unsigned>(static_cast<double>(h) * cap / w + 0.5); w = cap; }
    }
    w &= ~3u;                                    // multiple of 4: GLES rows default to 4-byte alignment
    h &= ~1u;
    if (w < 4) w = 4;
    if (h < 2) h = 2;
#ifdef Q_OS_ANDROID
    // NV12 (Y plane + interleaved UV at half resolution). Pitch == width, with no extra alignment:
    // padded rows are a source of geometry mismatches (a stride the producer does not honour shows up
    // as a duplicated or sheared picture), and the packing step in YuvVideoNode copies row by row
    // anyway, so an aligned stride buys nothing here.
    std::memcpy(chroma, "NV12", 4);
    *width = w; *height = h;
    const unsigned yp = w;
    pitches[0] = yp;  lines[0] = h;
    pitches[1] = yp;  lines[1] = h / 2;          // UV row = w/2 pairs = w bytes
    {
        QMutexLocker lk(&self->m_mutex);
        self->m_vw = static_cast<int>(w);
        self->m_vh = static_cast<int>(h);
        self->m_yPitch = static_cast<int>(yp);
        self->m_cPitch = static_cast<int>(yp);
        self->m_visH = static_cast<int>(h);   // per-negotiation, NOT a running minimum across calls
        // Allocate with a 32-row margin: if a producer ever writes with an aligned slice height, the
        // spare rows absorb it instead of corrupting the heap.
        const int bytes = static_cast<int>(yp * (h + 32u) + yp * ((h + 32u) / 2));
        for (QByteArray &b : self->m_yuvBuf)
            b.resize(bytes);
        self->m_yuvMode = true;
        self->m_writeIdx = 0;
        self->m_readyIdx = -1;
        self->m_displayIdx = -1;
    }
    UmpDebug::note(QStringLiteral("NV12 negotiated in=%1x%2 out=%3x%4 pitch=%5")
                   .arg(inW).arg(inH).arg(w).arg(h).arg(yp));
#else
    // "RGBA" = explicit byte order R,G,B,A (unlike native-endian "RV32"); pairs with
    // QImage::Format_RGBA8888 in updatePaintNode. Avoids the R/B swap seen on libVLC 4.x.
    std::memcpy(chroma, "RGBA", 4);
    *width = w; *height = h;
    pitches[0] = w * 4;
    lines[0] = h;
    {
        QMutexLocker lk(&self->m_mutex);
        self->m_vw = static_cast<int>(w);
        self->m_vh = static_cast<int>(h);
        self->m_vlcBuf.resize(static_cast<int>(w * h * 4));
        self->m_imgBuf.resize(static_cast<int>(w * h * 4));
    }
#endif
    QMetaObject::invokeMethod(self, [self] { self->update(); }, Qt::QueuedConnection);
#ifdef Q_OS_ANDROID
    return 2;   // NV12: Y plane + interleaved UV plane
#else
    return 1;   // one picture buffer (packed RGBA)
#endif
}
#ifdef Q_OS_ANDROID
// ONE video layer for the whole app, kept alive across player instances. Creating a fresh
// SurfaceView per playback raced with the previous one being torn down: the second time round the
// decoder was still bound to the old (dying) surface, so nothing reached the screen at all.
static QJniObject &umpSharedVout()
{
    static QJniObject vout;
    return vout;
}

// Sources ExoPlayer could not show this run (exo->vlc fallback, Qt thread only). libVLC plays them
// from then on — process-wide, because every player screen is a fresh item, and without this the
// retry button or the next visit would walk ExoPlayer into the same wall and cost the same seconds.
static QStringList &umpExoFailed()
{
    static QStringList failed;
    return failed;
}

// Sources whose one ExoPlayer retry after «4 s without a video frame» is spent this run (exoRetryBlind).
static QStringList &umpExoBlindRetried()
{
    static QStringList tried;
    return tried;
}

// The TV video plane needs the setting AND a window it can show through: main.cpp gives the Qt
// surface its alpha channel only when hwDecode was on at STARTUP, and a window's format cannot change
// afterwards. Switched on since, libVLC would render to the plane under an opaque window — sound over
// a black picture until a restart (the same veto EngineChoice::effective applies to ExoPlayer). Until
// then the setting means the texture path, which an opaque window shows fine.
static bool umpPlaneUsable()
{
    return Settings::hwDecodeEnabled() && QSurfaceFormat::defaultFormat().alphaBufferSize() > 0;
}

// Create the shared video layer up front, long before anything is played, so its Surface already
// exists when the first player opens. Without this the very first playback (and every one after a
// close, before park() existed) paid a surface-creation round-trip through the Android UI thread —
// and lost the video plane whenever that thread was busy. Parked at 1x1; a player unparks it.
// No-op unless hardware decoding is on (and the window can show the plane: umpPlaneUsable), since
// the video plane is that path's output.
void VlcVideoItem::prewarmAndroidSurface()
{
    // The hardware decoders' list for /api/streams (VideoCaps.h), on a pool thread now: asked inside the first
    // play's resolve it was a MediaCodecList walk on the GUI thread (161 ms on the emulator, 03.11.2026).
    umpVideoCapsPrewarm();
    if (!umpPlaneUsable())
        return;
    // The ExoPlayer singleton too, when it is the engine the first playback will use: its looper
    // thread and player then exist before «Продолжить» is pressed. available() is also where a
    // build without the Media3 engine finds out (and says so in the log) — once, up front.
    if (resolvedEngineName() == QStringLiteral("exo"))
        ExoEngine::available();
    if (umpSharedVout().isValid())
        return;
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid())
        return;
    QJniObject vout("org/umediaplus/UmpVout", "(Landroid/app/Activity;)V", activity.object());
    QJniEnvironment().checkAndClearExceptions();
    if (!vout.isValid()) {
        UmpDebug::note(QStringLiteral("surface-prewarm: UmpVout ctor failed"));
        return;
    }
    vout.callMethod<void>("attach", "()V");   // adds the view; surfaceCreated() flips isReady()
    vout.callMethod<void>("park", "()V");     // 1x1 until a player claims it
    QJniEnvironment().checkAndClearExceptions();
    umpSharedVout() = vout;
    UmpDebug::mark(QStringLiteral("surface-prewarm"));
    // The panel's mode list, once per app start. It is the fact the whole judder question turns on
    // (is there any refresh rate 23.976 divides into?), and reporting it only from a playing film
    // meant it could not be answered without someone sitting in front of the TV.
    const QString modes = vout.callObjectMethod("describeModes", "()Ljava/lang/String;").toString();
    QJniEnvironment().checkAndClearExceptions();
    if (!modes.isEmpty())
        UmpDebug::note(modes);
}

// The shared layer, claimed for libVLC: unparked to the full window, any pin dropped, libVLC's views
// (re)attached. All of it is posted to the Android UI thread, so this returns at once and may run more
// than once for one play (vlcPlaneWait, then attachAndroidSurface). false: there is no layer to claim.
bool VlcVideoItem::claimPlaneForVlc()
{
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        UmpDebug::note(QStringLiteral("surface: no activity"));
        return false;
    }
    // m_vout is the shared layer or nothing: set only when unset (this runs twice per play, and
    // updatePaintNode reads the member from the render thread).
    if (!m_vout.isValid())
        m_vout = umpSharedVout();
    if (!m_vout.isValid()) {
        m_vout = QJniObject("org/umediaplus/UmpVout", "(Landroid/app/Activity;)V", activity.object());
        QJniEnvironment().checkAndClearExceptions();
        umpSharedVout() = m_vout;
    }
    if (!m_vout.isValid()) {
        UmpDebug::note(QStringLiteral("surface: UmpVout ctor failed"));
        return false;
    }
    // unpark, not setVisible: between playbacks the layer is parked at 1x1 with its Surface kept
    // alive (see UmpVout.park) — this restores the full-window rectangle, and syncSurfaceGeometry()
    // narrows it again for PiP.
    m_vout.callMethod<void>("unpark", "()V");
    umpPlaneOwner() = this;
    // The layer is SHARED across player instances, and a legacy-avi playback pins its buffer to the
    // video size — a fresh claim must always start layout-sized or the next title inherits a stale
    // 640×352 buffer (visible as sudden mush on a good source).
    m_vout.callMethod<void>("clearFixedSize", "()V");
    // …and the C++ mirror of the pin goes with it. Leaving m_fixedW set here (play()'s keepPin does
    // exactly that when the same file is opened again) made the two sides disagree: the buffer was
    // layout-sized while this side still letterboxed the VIEW for a 640×352 buffer and skipped the
    // re-pin, so the sharpness fix silently did nothing on every replay of the same episode.
    m_fixedW = m_fixedH = 0;
    m_pinnedFor.clear();
    QJniEnvironment().checkAndClearExceptions();
    m_vout.callMethod<void>("attach", "()V");
    // libVLC's views may have been handed off to ExoPlayer (UmpVout.releaseForExo) by an earlier
    // playback; take them back. A no-op when libVLC already owns them (the libVLC-only history).
    // Queued behind ExoPlayer's detach on the Java side, so isReady() also means ExoPlayer is off.
    m_vout.callMethod<void>("claimForVlc", "()V");
    QJniEnvironment().checkAndClearExceptions();
    return true;
}

// Build (or reuse) the SurfaceView-backed output and hand its AWindow to libVLC. Returns false on any
// failure, in which case the caller falls back to the software vmem path.
bool VlcVideoItem::attachAndroidSurface()
{
    if (!claimPlaneForVlc())   // usually made already by vlcPlaneWait; repeating it is harmless
        return false;
    m_awindow = m_vout.callObjectMethod("getAWindow", "()Lorg/videolan/libvlc/AWindow;");
    QJniEnvironment().checkAndClearExceptions();
    if (!m_awindow.isValid()) {
        UmpDebug::note(QStringLiteral("surface: AWindow null"));
        m_vout = QJniObject();
        return false;
    }
    // The Surface must actually exist before the window goes to libVLC: its android_display output
    // aborts the process (SIGABRT inside vlc_module_load) if the window has no live Surface. And no
    // libVLC player of an earlier playback may still be stopping on the reaper thread: it is still
    // connected to that Surface. The WAITING for both happened before, in playVlc() (vlcPlaneWait, a
    // timer); here it is one look. It used to be a 50 × 20 ms msleep loop right here, on the GUI
    // thread, that ran out on every libVLC start in tv_debug.log 01-02.11 (UI STALL 1.8-2.3 s).
    bool ready = umpVlcRetiring() == 0;
    if (ready) {
        ready = m_vout.callMethod<jboolean>("isReady", "()Z");
        QJniEnvironment().checkAndClearExceptions();
    }
    if (!ready) {
        // NOT the end of it: poll() keeps watching and switches onto the plane as soon as the Surface
        // exists (see m_surfaceRetry). This fallback used to be permanent, and on a TV that is still
        // finishing its own startup — which is exactly when someone presses «Продолжить» — it silently
        // condemned the whole episode to the texture path, i.e. 12-15 fps of a 24 fps film with the
        // translucent hw-decode window (tv_debug.log 2026-08-19 02:01). That is the "lags" the frame
        // counters could never explain: nothing was dropped, the frames simply were not being drawn.
        m_surfaceRetry = true;
        UmpDebug::note(QStringLiteral("surface: not ready in time — texture output for now, will switch when it is"));
        // PARK, not setVisible(false): hiding the view means View.GONE, and GONE destroys the Surface
        // (see UmpVout.park) — after which isReady() could never become true again and the retry
        // above never fired: 0 "surface became ready" lines in the whole log against 7+ "not ready in
        // time" (player-contract 0.1). Parked, the view keeps (or finishes creating) its Surface
        // under the opaque texture-path background, and the retry can find it.
        m_vout.callMethod<void>("park", "()V");
        QJniEnvironment().checkAndClearExceptions();
        m_vout = QJniObject();
        m_awindow = QJniObject();
        return false;
    }
    // m_awindow (a member) owns the global ref for as long as the player exists.
    libvlc_media_player_set_android_context(m_mp, m_awindow.object());
    m_lastSurfaceGeom = QRect();   // fresh claim → first syncSurfaceGeometry must go through
    m_surfaceRetry = false;
    UmpDebug::mark(QStringLiteral("surface-attached (TV video plane)"));
    return true;
}

// Player going away: just HIDE the shared layer. Tearing the SurfaceView down here is what broke
// re-entry — the next playback attached while the old surface was still dying, so the decoder ended
// up bound to a dead window and the screen stayed black.
void VlcVideoItem::detachAndroidSurface()
{
    if (!m_vout.isValid())
        return;
    // Park instead of hide: the shared layer keeps its Surface, so the NEXT playback attaches
    // instantly instead of racing a 2 s surface-creation budget it loses whenever the UI is busy.
    // Hand the panel back its own mode BEFORE parking: a TV left pinned at 24/48 Hz animates the
    // whole interface at that rate once the film is over.
    m_vout.callMethod<void>("clearPreferredMode", "()V");
    m_vout.callMethod<void>("park", "()V");
    QJniEnvironment().checkAndClearExceptions();
    m_vout = QJniObject();
    m_awindow = QJniObject();   // released only after the player is gone (see the header note)
    m_surfaceMode = false;
}

// playVlc() is about to bind a fresh libVLC player to the TV video plane (setupMediaPlayer ->
// attachAndroidSurface): true when it has to wait for the plane first, and the wait has started.
// The claim itself is made here (all of it posted to the Android UI thread); the waiting is the 20 ms
// m_planeWait timer instead of the msleep loop attachAndroidSurface used to run. That loop held this
// thread for its whole second and ran out on EVERY libVLC start in tv_debug.log 01-02.11 — even when
// the previous libVLC playback had used the plane two seconds earlier (21:06:42 -> 21:06:44) — with the
// Surface turning up a moment after the thread was let go. Whatever the Android UI thread needed from
// this one meanwhile, it now gets; "surface: ready after N ms" says how long it really takes.
bool VlcVideoItem::vlcPlaneWait()
{
    const bool decided = m_planeReady || m_planeGaveUp;   // back from planeWaitTick: attachAndroidSurface decides
    m_planeReady = m_planeGaveUp = false;
    if (decided || !m_hwDecode || (m_mp && m_surfaceMode))
        return false;   // ...or the texture path, or a player already bound to the plane is reused
    if (!claimPlaneForVlc())
        return false;   // no layer at all: attachAndroidSurface says why and takes the texture path
    bool ready = umpVlcRetiring() == 0;
    if (ready) {
        ready = m_vout.callMethod<jboolean>("isReady", "()Z");
        QJniEnvironment().checkAndClearExceptions();
    }
    if (ready) {
        UmpDebug::note(QStringLiteral("surface: ready after 0 ms"));
        return false;
    }
    // A texture-path player of the previous media plays on until reload() replaces it; its numbers must
    // not be read as the new media's meanwhile (playVlc starts the poll again).
    m_poll.stop();
    startPlaneWait(PlaneWaitVlc);
    return true;
}

void VlcVideoItem::startPlaneWait(PlaneWaitFor what)
{
    m_planeWaitFor = what;
    m_planeWaitClock.start();
    m_planeSurfaceClock.start();
    m_planeWait.start();
}

// The plane wait's tick (GUI thread, every 20 ms, never blocking). ExoPlayer waits until no libVLC
// player is stopping on the reaper thread any more; libVLC until then AND for the Surface to be
// attached to its AWindow (UmpVout.isReady, which the Java side also holds back until ExoPlayer has let
// go), kSurfaceWaitMs for the latter counted from the moment no libVLC player held the plane.
void VlcVideoItem::planeWaitTick()
{
    const bool held = umpVlcRetiring() > 0;
    if (held)
        m_planeSurfaceClock.restart();
    const qint64 waited = m_planeWaitClock.elapsed();
    const bool capped = waited >= kPlaneHeldMaxMs;
    if (m_planeWaitFor == PlaneWaitExo) {
        if (held && !capped)
            return;
        m_planeWait.stop();
        m_planeWaitFor = PlaneWaitNone;
        UmpDebug::note(held ? QStringLiteral("plane: libVLC still stopping after %1 ms - ExoPlayer opens anyway").arg(waited)
                            : QStringLiteral("plane: ExoPlayer waited %1 ms for libVLC to let go").arg(waited));
        m_planeExoAnyway = held;   // or play() would only start the same wait over again
        play();   // lands on ExoPlayer again (see play())
        return;
    }
    if (m_planeWaitFor != PlaneWaitVlc) {
        m_planeWait.stop();
        return;
    }
    bool ready = false;
    if (!held && m_vout.isValid()) {
        ready = m_vout.callMethod<jboolean>("isReady", "()Z");
        QJniEnvironment().checkAndClearExceptions();
    }
    if (!ready && !capped && m_planeSurfaceClock.elapsed() < kSurfaceWaitMs)
        return;
    m_planeWait.stop();
    m_planeWaitFor = PlaneWaitNone;
    if (ready) {
        UmpDebug::note(QStringLiteral("surface: ready after %1 ms").arg(waited));
        m_planeReady = true;
    } else {
        UmpDebug::note(QStringLiteral("surface: not ready after %1 ms%2").arg(waited)
                           .arg(held ? QStringLiteral(" (a libVLC player is still stopping)") : QString()));
        m_planeGaveUp = true;   // attachAndroidSurface looks once more, then the texture path
    }
    playVlc();
}

// This item's libVLC player — one WITHOUT vmem callbacks (m_mpVmem) — stopped and released on the
// reaper thread (umpRetire). Its events are unhooked first, so from here on nothing of it reaches the
// item; m_mp is free for the next play() to build a fresh player.
void VlcVideoItem::retireVlcPlayer()
{
    if (!m_mp || m_mpVmem)
        return;
    umpEvents(m_mp, event_cb, this, false);
    umpRetire(m_mp, nullptr, m_awindow);
    m_mp = nullptr;
}

// The video layer is a sibling View under the Qt surface, so it has to be positioned by hand to
// match wherever this item sits on screen (fullscreen player, or the small PiP rectangle).
void VlcVideoItem::syncSurfaceGeometry()
{
    if (!m_surfaceMode || !m_vout.isValid() || !window())
        return;
    const qreal dpr = window()->devicePixelRatio();
    // The SCENE rectangle, not the item's own one. Main.qml lays the whole UI out on a fixed
    // 1920×1080 "stage" and SCALES that stage to fit the window, so size() here is 1920×1080 no
    // matter how large the Android surface actually is — while mapToScene() does account for the
    // scale. Feeding the mismatched pair to the compositor asked it to put the video layer into a
    // rectangle twice the size of the TV's surface: it scaled the (pinned 640×352) buffer to match
    // and clipped, so the panel showed the magnified top-left quarter of the frame. It only became
    // visible with the buffer pin, because that is what made this function get called at all on the
    // surface path (updatePaintNode never runs there, so the layer had simply stayed MATCH_PARENT).
    // Measured: TV asked for 3840×2112 device px against a 1920×1080 surface; the phone emulator for
    // 5040×2835 against 1080×2400 (SurfaceFlinger confirmed scale ×7.875 on a 640×352 buffer).
    const QRectF scene = mapRectToScene(QRectF(QPointF(0, 0), size()));
    QRect geom(int(scene.x() * dpr), int(scene.y() * dpr),
               int(scene.width() * dpr), int(scene.height() * dpr));
    // Belt and braces: never hand out a rectangle larger than the surface it is composited into.
    const QRect surfaceRect(0, 0, int(window()->width() * dpr), int(window()->height() * dpr));
    geom = geom.intersected(surfaceRect);
    if (geom.isEmpty())
        return;
    int bufW = m_fixedW, bufH = m_fixedH;   // what the log line reports as the buffer
    if (exoActive()) {
        // ExoPlayer: MediaCodec scales its buffer over the WHOLE Surface (the scaling mode only picks
        // stretch vs. crop), so letterboxing has to come from the view rectangle — fit = the picture's
        // aspect (display aspect: width × pixel aspect ratio) fitted inside the item's rectangle;
        // fill/stretch = the whole rectangle, cropped or stretched by the scaling mode (setFitMode).
        // This is also what finally makes fitMode work on the video plane: libVLC's plane path
        // ignored it (player-contract 0.2).
        bufW = m_exoVideoW; bufH = m_exoVideoH;
        if (m_fitMode == 0 && m_exoVideoW > 0 && m_exoVideoH > 0 && geom.width() > 0 && geom.height() > 0) {
            const double ar = double(m_exoVideoW) * (m_exoPar > 0.0 ? m_exoPar : 1.0) / m_exoVideoH;
            const double s = std::min(double(geom.width()) / ar, double(geom.height()));
            const int fw = int(s * ar + 0.5), fh = int(s + 0.5);
            geom = QRect(geom.x() + (geom.width() - fw) / 2, geom.y() + (geom.height() - fh) / 2, fw, fh);
        }
    } else
    // Video-sized buffer (legacy avi): the vout fills the buffer completely, so the VIEW itself must
    // be the aspect-fitted rectangle inside the item — otherwise a 1.82:1 frame stretches to 16:9.
    if (m_fixedW > 0 && m_fixedH > 0 && geom.width() > 0 && geom.height() > 0) {
        const double s = std::min(double(geom.width()) / m_fixedW, double(geom.height()) / m_fixedH);
        const int fw = int(m_fixedW * s), fh = int(m_fixedH * s);
        geom = QRect(geom.x() + (geom.width() - fw) / 2, geom.y() + (geom.height() - fh) / 2, fw, fh);
    }
    // Only when it actually MOVED: this is called from every updatePaintNode pass, and an
    // unconditional call was a JNI hop + a new LayoutParams + requestLayout (a full Android layout
    // pass, on the UI thread the decoder competes with) + a libVLC vout resize — per render frame.
    if (geom == m_lastSurfaceGeom)
        return;
    m_lastSurfaceGeom = geom;
    m_vout.callMethod<void>("setGeometry", "(IIII)V",
                            jint(geom.x()), jint(geom.y()), jint(geom.width()), jint(geom.height()));
    QJniEnvironment().checkAndClearExceptions();
    // Numbers over guesswork: the zoomed-corner class of bug is a disagreement between this VIEW
    // rectangle, the pinned BUFFER, and what AWindow reports — one line makes it diagnosable from
    // the gateway log instead of by eyeballing photos of the TV.
    if (UmpDebug::state().enabled)
        UmpDebug::note(QStringLiteral("plane geom %1,%2 %3x%4 buf %5x%6 win %7x%8 dpr %9")
                       .arg(geom.x()).arg(geom.y()).arg(geom.width()).arg(geom.height())
                       .arg(bufW).arg(bufH)
                       .arg(surfaceRect.width()).arg(surfaceRect.height()).arg(dpr));
    // (No videoRectChanged here: this also runs from updatePaintNode on the RENDER thread, where
    // emitting would evaluate QML bindings off the GUI thread. The GUI-thread causes — size, fit
    // mode, video size — emit it themselves.)
}
#endif

// Paired with format_cb: libVLC is done with our buffers. Leaving m_yuvMode set meant the scene
// graph kept a YUV node bound to the previous stream's geometry after a stop/track change.
void VlcVideoItem::cleanup_cb(void *opaque)
{
    auto *self = static_cast<VlcVideoItem *>(opaque);
    if (!self) return;
    QMutexLocker lk(&self->m_mutex);
    self->m_readyIdx = -1;
    self->m_displayIdx = -1;
    self->m_writeIdx = 0;
}

void VlcVideoItem::presentation(bool sound, qint64 at)
{
    const qint64 start = m_mediaAction.load();
    if (!start) return;
    if ((sound ? m_soundMeasured : m_pictureMeasured).exchange(true)) return;
    const auto elapsed = (at > 0 ? at : UmpDebug::actionClock()) - start;
    if (elapsed < 0 || elapsed > 180000) return;
    UmpDebug::mark(QStringLiteral("continue-%1 %2 ms request=%3")
                   .arg(sound ? QStringLiteral("sound") : QStringLiteral("picture")).arg(elapsed).arg(start));
}

void VlcVideoItem::display_cb(void *opaque, void *picture)
{
    auto *self = static_cast<VlcVideoItem *>(opaque);
    if (!s_umpFirstFrame.exchange(true)) {
        UmpDebug::mark(QStringLiteral("first-frame"));
        self->presentation(false);
        if (!self->m_outputSeen.exchange(true)) emit self->firstOutput();
    }
    {
        QMutexLocker lock(&self->m_mutex);
        if (self->m_yuvMode) {
            ++self->m_displayCalls;
            // Publish the slot libVLC actually wrote (token from lock_cb); fall back to the write
            // index only if a display ever arrives without a token.
            const int tok = int(reinterpret_cast<intptr_t>(picture)) - 1;
            self->m_readyIdx = (tok >= 0 && tok < 3) ? tok : self->m_writeIdx;
            // Next decode goes to the remaining slot — never the one the renderer owns nor the
            // one queued as ready. No copy here.
            for (int i = 0; i < 3; ++i) {
                if (i != self->m_readyIdx && i != self->m_displayIdx) { self->m_writeIdx = i; break; }
            }
            if (++self->m_decFrames >= 30) {   // fps sample every 30 decoded frames
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (self->m_fpsMs > 0) {
                    const qint64 dt = now - self->m_fpsMs;
                    if (dt > 0) {
                        UmpDebug::state().decFps = int(self->m_decFrames * 1000 / dt);
                        UmpDebug::note(QStringLiteral("decode fps %1 (%2x%3)")
                                       .arg(UmpDebug::state().decFps).arg(self->m_vw).arg(self->m_vh));
                    }
                }
                self->m_fpsMs = now;
                self->m_decFrames = 0;
            }
        } else {
            memcpy(self->m_imgBuf.data(), self->m_vlcBuf.constData(), self->m_imgBuf.size());
        }
    }
    QMetaObject::invokeMethod(self, [self] { self->update(); }, Qt::QueuedConnection);
}

void VlcVideoItem::event_cb(const libvlc_event_t *e, void *opaque)
{
    auto *self = static_cast<VlcVideoItem *>(opaque);
    QString s;
    int playing = -1;
    int buffering = -1;   // 0..100 cache fill, only set on the Buffering event (#11)
    switch (e->type) {
    case libvlc_MediaPlayerPlaying:          s = QStringLiteral("playing");    playing = 1; buffering = 100; break;
    case libvlc_MediaPlayerPaused:           s = QStringLiteral("paused");     playing = 0; break;
    case libvlc_MediaPlayerBuffering:        s = QStringLiteral("buffering");  buffering = int(e->u.media_player_buffering.new_cache); break;
    case libvlc_MediaPlayerEncounteredError: s = QStringLiteral("error");      playing = 0; break;
    case UMP_EVENT_END:                      s = QStringLiteral("ended");      playing = 0; break;
    default: return;
    }
    QMetaObject::invokeMethod(self, [self, s, playing, buffering] {
        // A mid-stream cache refill ends with new_cache == 100 and NO further Playing event, so a
        // plain "buffering" here stuck for the rest of the film. Anything gated on status then stayed
        // wedged — the player's chrome auto-hide is, which is why the controls never went away.
        self->setStatus(buffering >= 100 && self->m_playing ? QStringLiteral("playing") : s);
        if (playing != -1) self->setPlaying(playing == 1);
        if (buffering != -1 && buffering != self->m_bufferingPercent) {
            self->m_bufferingPercent = buffering;
            emit self->bufferingPercentChanged();
        }
    }, Qt::QueuedConnection);
}

// ---- scene graph (render thread) -------------------------------------------

QSGNode *VlcVideoItem::updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *)
{
#ifdef Q_OS_ANDROID
    if (m_surfaceMode) {
        // Video lives on the TV's own layer beneath us — draw nothing, just keep that layer aligned
        // with this item (and leave a transparent hole so it shows through).
        syncSurfaceGeometry();
        delete oldNode;
        m_nodeIsYuv = false;
        return nullptr;
    }
#endif
    if (++m_paintCalls >= 10) {   // how often the scene graph asks this item to paint
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (m_paintMs > 0) {
            const qint64 dt = now - m_paintMs;
            if (dt > 0) UmpDebug::state().paintFps = int(m_paintCalls * 1000 / dt);
        }
        m_paintMs = now;
        m_paintCalls = 0;
    }
#ifdef Q_OS_ANDROID
    // I420 fast path (YuvVideoNode): three R8 plane textures + GPU YUV→RGB shader. Active as soon as
    // format_cb negotiated I420; the generic RGBA path below only ever serves the pre-play placeholder.
    if (m_yuvMode) {
        bool frameWaiting;
        {
            QMutexLocker lock(&m_mutex);
            frameWaiting = (m_readyIdx >= 0 || m_displayIdx >= 0);
        }
        // Switch to the YUV node only once the first decoded frame is here — before that the
        // placeholder path below keeps the item black (a YUV node with empty textures would spam
        // "no QSGTexture" sampler warnings every frame).
        if (m_nodeIsYuv || frameWaiting) {
            YuvVideoNode *yn = m_nodeIsYuv ? static_cast<YuvVideoNode *>(oldNode) : nullptr;
            if (!yn) {
                delete oldNode;
                yn = new YuvVideoNode();
                m_nodeIsYuv = true;
            }
            int vw = 0, vh = 0;
            {
                QMutexLocker lock(&m_mutex);
                vw = m_vw; vh = m_vh;
                // NV12 buffer = Y plane (pitch × h) + interleaved UV plane (pitch × h/2).
                // The size test comes FIRST and the frame is only consumed when it can actually be
                // uploaded: consuming it up front meant that any mismatch (e.g. a re-negotiation
                // between decode and paint) dropped every frame silently — picture frozen on the
                // first frame while audio and all the counters kept running.
                const qsizetype needed = qsizetype(m_yPitch) * vh + qsizetype(m_yPitch) * (vh / 2);
                if (m_readyIdx >= 0 && vw > 0 && vh > 0) {
                    const QByteArray &rd = m_yuvBuf[m_readyIdx];
                    if (rd.size() >= needed) {
                        m_displayIdx = m_readyIdx;
                        m_readyIdx = -1;
                        yn->setColorSpace(vh, false);   // SD→BT.601, HD→BT.709; limited range
                        yn->setPlanes(reinterpret_cast<const uchar *>(rd.constData()),
                                      vw, vh, m_yPitch, m_cPitch, m_visH);
                        ++m_uploadCalls;
                        // Rendered-frame accounting: decode fps is already at content rate, so the
                        // gap between these two numbers is what the user sees as "low fps".
                        if (++m_renFrames >= 10) {
                            const qint64 now = QDateTime::currentMSecsSinceEpoch();
                            if (m_renMs > 0) {
                                const qint64 dt = now - m_renMs;
                                if (dt > 0) {
                                    UmpDebug::state().renFps = int(m_renFrames * 1000 / dt);
                                    UmpDebug::note(QStringLiteral("render fps %1  (lock %2 / display %3 / upload %4)")
                                                   .arg(UmpDebug::state().renFps)
                                                   .arg(m_lockCalls).arg(m_displayCalls).arg(m_uploadCalls));
                                }
                            }
                            m_renMs = now;
                            m_renFrames = 0;
                        }
                    } else {
                        m_readyIdx = -1;   // unusable; never fail silently
                        UmpDebug::note(QStringLiteral("FRAME DROPPED: buf %1 < needed %2 (%3x%4 pitch %5)")
                                       .arg(rd.size()).arg(needed).arg(vw).arg(vh).arg(m_yPitch));
                    }
                }
            }
            yn->setRect(fitRect(vw, vh));
            return yn;
        }
        // yuv negotiated but no frame yet → placeholder path below renders black this frame
    }
    if (m_nodeIsYuv) { delete oldNode; oldNode = nullptr; m_nodeIsYuv = false; }
#endif
    auto *node = static_cast<QSGSimpleTextureNode *>(oldNode);
    if (!node) {
        node = new QSGSimpleTextureNode();
        node->setOwnsTexture(true);
        node->setFiltering(QSGTexture::Linear);
    }
    int vw = 0, vh = 0;
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    if (m_gpuMode) {
        const QSize s = presentGpuFrame(node);   // sets node texture from the shared D3D11 frame
        vw = s.width(); vh = s.height();
    } else
#endif
    {
        QImage img;
        {
            QMutexLocker lock(&m_mutex);
            vw = m_vw;
            vh = m_vh;
            if (vw > 0 && vh > 0 && m_imgBuf.size() >= vw * vh * 4)
                img = QImage(reinterpret_cast<const uchar *>(m_imgBuf.constData()),
                             vw, vh, vw * 4, QImage::Format_RGBA8888).copy();
        }
        if (!img.isNull() && window())
            node->setTexture(window()->createTextureFromImage(img));
    }

    // The scene graph warns ("No QSGTexture provided from updateSampledImage") if it samples a
    // textureless node — which happens for the frame(s) before the first decode/GPU frame arrives.
    // Give the node a 1×1 transparent placeholder so it always has a texture; the first real frame
    // replaces it. (Harmless and invisible while we wait.)
    if (!node->texture() && window()) {
        QImage ph(1, 1, QImage::Format_RGBA8888);
        ph.fill(Qt::transparent);
        node->setTexture(window()->createTextureFromImage(ph));
    }
    node->setRect(fitRect(vw, vh));
    return node;
}

// Fit the source frame within the item bounds per m_fitMode (#26): 0 fit (letterbox/pillarbox), 1 fill
// (cover — the item clips the overflow), 2 stretch. Shared by the RGBA node and the Android YUV node.
QRectF VlcVideoItem::fitRect(int vw, int vh) const
{

    // Fit the source frame within our bounds per m_fitMode (#26): 0 fit (letterbox/pillarbox, never
    // crop), 1 fill (cover — fill the bounds and crop the overflow, the item clips), 2 stretch (ignore
    // aspect, fill exactly). Default 0 preserves the original behaviour.
    QRectF br = boundingRect();
    QRectF dst = br;
    if (vw > 0 && vh > 0 && br.width() > 0 && br.height() > 0 && m_fitMode != 2) {
        const double ar = static_cast<double>(vw) / vh;
        const double bar = br.width() / br.height();
        const bool wide = ar > bar;
        // fit: the wider-than-bounds frame is limited by WIDTH; fill: it's limited by HEIGHT (cover).
        const bool limitByWidth = (m_fitMode == 0) ? wide : !wide;
        if (limitByWidth) {
            const double hh = br.width() / ar;
            dst = QRectF(br.x(), br.y() + (br.height() - hh) / 2.0, br.width(), hh);
        } else {
            const double ww = br.height() * ar;
            dst = QRectF(br.x() + (br.width() - ww) / 2.0, br.y(), ww, br.height());
        }
    }
    return dst;
}

void VlcVideoItem::setAudioOnly(bool on)
{
    if (m_audioOnly == on)
        return;
    m_audioOnly = on;
    emit audioOnlyChanged();
}

void VlcVideoItem::setFitMode(int m)
{
    if (m < 0 || m > 2) m = 0;
    if (m == m_fitMode) return;
    m_fitMode = m;
    setClip(m == 1);    // fill/cover draws beyond the item bounds → clip the overflow
    update();           // repaint with the new rect
#ifdef Q_OS_ANDROID
    if (exoActive()) {
        // On the plane the mode is two things: the view rectangle (fit = the picture's own aspect)
        // and MediaCodec's scaling mode inside it (crop for fill, stretch otherwise).
        ExoEngine::setScalingMode(m);
        m_lastSurfaceGeom = QRect();
        syncSurfaceGeometry();
        emit videoRectChanged();
    }
#endif
    emit fitModeChanged();
}

// ---- playback control (GUI thread) -----------------------------------------

void VlcVideoItem::play()
{
    m_mediaAction.store(m_actionStart);
    m_outputSeen.store(false);
#ifdef Q_OS_ANDROID
    // An explicit (re)open supersedes an exo->vlc fallback that is still waiting for the Surface, and
    // a play of its own still waiting for the video plane (planeWaitTick re-enters through here too).
    m_fallbackTimer.stop();
    m_planeWait.stop();
    m_planeWaitFor = PlaneWaitNone;
    m_planeReady = m_planeGaveUp = false;
    const bool exoAnyway = m_planeExoAnyway;   // planeWaitTick ran out of patience (see there)
    m_planeExoAnyway = false;
    // Read BEFORE ensurePlayer(): setupMediaPlayer() decides between the TV video plane and the
    // texture path from this flag, and it runs inside ensurePlayer().
    //
    m_hwDecode = umpPlaneUsable();
    if (!m_hwDecode && Settings::hwDecodeEnabled())
        UmpDebug::note(QStringLiteral("hwDecode is on but the window is opaque (enabled after start) "
                                      "-> software decode, texture path until the app restarts"));
    // A failed resolve (PlayerScreen.finishOpen with no URL): nothing to open, and the OLD media must
    // stop reporting. ExoPlayer keeps it loaded until told otherwise, so its ENDED snapshot overwrote
    // this "error" on the next poll tick and fired auto-next again — a resolve that kept failing
    // walked the rest of the season, saving each episode as watched with the previous one's
    // position and duration (also what Back on the error overlay saved). exoDeactivate(), not just
    // ExoEngine::stop(): stop() is only POSTED to ExoPlayer's thread, and with the engine back on
    // vlc pollExo() no longer runs, so a tick that still reads ENDED before the stop lands cannot
    // reopen the freshness gate (its 3 s clock started at the old media's open). The retry's play()
    // with a URL claims the plane again through playExo(). A libVLC media is left as it was (its
    // time/length read -1 once ended; a failed quality switch keeps the old stream).
    if (m_source.isEmpty()) {
        if (exoActive()) {
            exoDeactivate();
            m_poll.stop();   // m_mp is gone too (releaseVlcForExo): nothing left to poll
            // Zeroed BEFORE setPlaying(false): QML saves on that edge, and these are the old media's.
            if (m_positionMs != 0) { m_positionMs = 0; emit positionMsChanged(); }
            if (m_durationMs != 0) { m_durationMs = 0; emit durationMsChanged(); }
            setPlaying(false);
        }
        m_startMs = 0;
        setOpenedAt(0);
        setStatus(QStringLiteral("error"));
        return;
    }
    // Engine for THIS media (see resolvedEngineName / chooseEngine). ExoPlayer returns here; the
    // libVLC path below is the unchanged one, entered with ExoPlayer already off the plane.
    {
        QString why;
        if (chooseEngine(&why) == EngineExo) {
            // A deliberate (re)open gets a fresh mid-stream recovery budget (see exoHandleError).
            m_exoRecoverFor.clear();
            m_exoRecoveries = 0;
            // libVLC must be off the plane before ExoPlayer connects (one producer per Surface). This
            // item's own player from an earlier media (a fallback) goes to the reaper thread now —
            // releaseVlcForExo() would stop it right here, on the GUI thread — and the open waits on
            // the plane timer until no libVLC player is stopping any more: this one, or the previous
            // screen's (its stop() retires it the same way). The timer then calls play() again, which
            // lands here again: chooseEngine()'s one-shot flags were not set, or it would say libVLC.
            if (m_mp && !m_mpVmem) {
                m_poll.stop();
                retireVlcPlayer();
            }
            if (umpVlcRetiring() > 0 && !exoAnyway) {
                startPlaneWait(PlaneWaitExo);
                return;
            }
            // A fallback libVLC could not finish (it failed too — the network was down) still owes
            // its position: the retry that brings this media back to ExoPlayer starts there, as the
            // libVLC retry did (injected 404 at 25:00: the ExoPlayer retry restarted at 0:00).
            // Spent only once ExoPlayer has it: if playExo() cannot take the plane, libVLC below
            // resumes there instead (poll()).
            // Otherwise where QML asked to open it (startMs: the screensaver's minute, a resume point).
            const int start = m_pendingFallbackSeekMs > 0 ? m_pendingFallbackSeekMs : m_startMs;
            if (playExo(start)) {
                m_pendingFallbackSeekMs = 0;
                m_startMs = 0;
                setOpenedAt(start);
                return;
            }
            // playExo() logged why it could not take the plane; libVLC plays this one.
        }
        if (exoActive())
            exoDeactivate();
    }
#endif
    // libVLC opens at the top; QML's first-duration seek takes it to startMs as before.
    m_startMs = 0;
    setOpenedAt(0);
    playVlc();
}

void VlcVideoItem::setStartMs(int ms)
{
    ms = qMax(0, ms);
    if (ms == m_startMs)
        return;
    m_startMs = ms;
    emit startMsChanged();
}

void VlcVideoItem::playVlc()
{
#ifdef Q_OS_ANDROID
    // The TV video plane first, without blocking this thread (vlcPlaneWait): planeWaitTick() calls
    // playVlc() again once the Surface is there or the wait has run out.
    if (vlcPlaneWait())
        return;
    // NOT routed by content: with hw decode on, EVERY media goes to the TV video plane, including the
    // B-frame .avi rips this build software-decodes (see the codec block below). Sending those to the
    // vmem/texture path instead was tried and measured WORSE on this TV: the plane's own gles2 vout
    // showed 21-24 fps, the texture path 12-15 (tv_debug.log 2026-08-18, same file, same minute:
    // `render fps 12 (lock 182 / display 182 / upload 110)` - the decoder delivered 22 fps and two
    // frames in five never reached the screen). The reason is the window, not the decoder: hw decode
    // makes the Qt surface TRANSLUCENT and a media overlay so the plane can show through it, and this
    // box cannot composite a translucent 1080p QML scene at 24 fps. On the plane the QML layer stays
    // idle and libVLC renders straight into the SurfaceView. (The texture path IS fast with hw decode
    // OFF - opaque window - which is what the 2026-08-04 23 fps measurement was.)
    //
    // A long-lived player carries the PREVIOUS session's output binding (surface vs vmem callbacks).
    // If the user toggled the setting since, the binding no longer matches - rebuild the player so
    // setupMediaPlayer() re-decides (before this check, the toggle only took effect after an app
    // restart). reload() detaches the surface as needed.
    if (m_mp && m_surfaceMode != m_hwDecode)
        reload();
#endif
    ensurePlayer();
    // Empty source = the gateway couldn't resolve a stream → show the player's error overlay (with its
    // retry), not a silent black screen.
    if (!m_mp || m_source.isEmpty()) { setStatus(QStringLiteral("error")); return; }
#ifdef Q_OS_ANDROID
    UmpDebug::note(QStringLiteral("decoder: ")
                   + (m_hwDecode ? QStringLiteral("hardware (MediaCodec)") : QStringLiteral("software (avcodec)"))
                   + (m_surfaceMode ? QStringLiteral(" · output: TV video plane")
                                    : QStringLiteral(" · output: texture")));
#endif
    // Host only — a full URL can carry per-source auth tokens, which must not land in shipped logs.
    UmpDebug::mark(QStringLiteral("play host=") + QUrl(m_source).host());
    s_umpFirstFrame.store(false);
    {
        QMutexLocker lk(&m_mutex);
        m_visH = 0;   // new media → re-learn the visible height from its format negotiations
    }

#if UMP_VLC4
    libvlc_media_t *media = libvlc_media_new_location(m_source.toUtf8().constData());
#else
    libvlc_media_t *media = libvlc_media_new_location(m_vlc, m_source.toUtf8().constData());
#endif
    if (!media) { UmpDebug::mark(QStringLiteral("media-NULL")); setStatus(QStringLiteral("bad media")); return; }
    UmpDebug::mark(QStringLiteral("media-ok"));
    // Old XviD/DivX .avi rips (all the LostFilm-era umedia content, e.g. «Сверхъестественное»)
    // need a different demuxer than VLC's own, because VLC's avi demuxer is catastrophic on an
    // HTTP source. It seeks the stream to every chunk it reads; each seek reopens the request as an
    // open-ended "Range: N-", the prefetch filter then downloads the rest of the file at line speed
    // until the next chunk seek throws all of it away, and libVLC redoes the DNS lookup and the TCP
    // handshake each time because the previous keep-alive socket is already gone ("http debug:
    // connection failed" in its log). Measured through libVLC against the real file on
    // cdn7.umedia.click (s07e01, 720×400 XviD, 1.17 Mbit/s, 43 min), 30 s of playback:
    //
    //     VLC's avi demuxer   350 MB read from the network, 14 new connections per 20 s
    //     libavformat          29 MB read, one connection, no reopens at all
    //
    // 350 MB per 30 s is ~93 Mbit/s of demand to play a 1.17 Mbit/s file — this PC's link swallows
    // it and nothing looks wrong, but the TV's Wi-Fi cannot, so it re-downloads and discards while
    // the bytes that are actually due arrive just in time or not at all. That is the multi-second
    // stall at a scene cut (where the bitrate spikes hardest), and why the ffmpeg-based players on
    // the same box play these rips without a hiccup. Scoped to .avi: mkv/mp4 don't have the problem
    // (verified on a umedia .mkv — VLC's mkv demuxer streams linearly, zero reopens), and their
    // native demuxers are the better-tested path. ",any" keeps VLC's own demuxer as a fallback if
    // avformat ever declines a file. Track ids and names come out identical either way ("Track 1"/
    // "Track 2"), so watch history — which keys on the dub — is unaffected by the switch.
    const bool isAvi = QUrl(m_source).path().toLower().endsWith(QStringLiteral(".avi"));
    if (isAvi)
        libvlc_media_add_option(media, ":demux=avformat,any");
    // 1.5 s of slack was fine for the SD rips but leaves nothing for a heavy 1080p stream off the
    // CDN: a dip in delivery during a busy scene shows up as a burst of dropped frames (measured on
    // the TV: 11–27 lost per 4 s while the average frame rate stayed at the content's 24). Three
    // seconds costs a little more before playback starts and after each seek.
    //
    // The .avi rips get much more than that, because their bitrate is spiky in exactly the places
    // that hurt: the same episode averages 1.17 Mbit/s but a scene cut costs 8 Mbit/s for a second
    // and 5.7 Mbit/s across five (three consecutive 170 KB frames at t≈33:13). Three seconds of
    // cache is ~450 KB there — less than one such burst. Ten seconds is still only ~1.5 MB of RAM
    // and a fraction of a second of extra wait on start/seek at these bitrates, and it covers the
    // burst plus any connection hiccup underneath it.
    libvlc_media_add_option(media, isAvi ? ":network-caching=10000" : ":network-caching=3000");
    // When the decoder does fall behind anyway, avcodec's "hurry up" reflex is what turns a short
    // stall into a long freeze: it starts skipping frames and ends up waiting for the next keyframe
    // — and these rips carry a 240-frame GOP, i.e. up to 10 s (2.5 s on average) with nothing to
    // show. Switch it off for them: 720×400 XviD is trivial to decode, so after a hiccup the
    // backlog is caught up in milliseconds, which beats holding the last frame until the next I.
    // Left on everywhere else, where the CPU really can be the bottleneck.
    if (isAvi)
        libvlc_media_add_option(media, ":no-avcodec-hurry-up");
    // Seeking in these rips is expensive and it shows: ONE press of «назад» makes libavformat walk
    // backwards in 10-second steps looking for a keyframe (their GOP runs up to 240 frames), and each
    // step restarts the HTTP read and refills the prefetch filter's buffer — 16 MB of it by default.
    // Measured on the TV (tv_debug.log 2026-08-19 02:10, one rewind): 44 DEMUX_SET_TIME steps pulling
    // ~54 MB at 110 Mbit/s, playback down to 9.8 fps with 15 pictures lost, several seconds to settle.
    // 2 MB is still ~13 s of read-ahead at these bitrates — more than the 10 s of network caching
    // above ever needs — while making each backward step cost a fraction of what it did.
    if (isAvi)
        libvlc_media_add_option(media, ":prefetch-buffer-size=2048");   // KiB
#ifdef Q_OS_ANDROID
    // Hardware decoding (MediaCodec) is OFF by default and opt-in via Settings ("Аппаратное
    // декодирование"). On the Amlogic TV it decodes, but the frames it hands to libVLC's vmem output
    // do not match the geometry we negotiate: depending on the stream the picture came out
    // duplicated left/right, green with black bands, or frozen on the first frame while audio kept
    // playing. The software decoder produces byte-exact frames through the same path (verified
    // frame-perfect on the emulator and previously on the TV at full content frame rate), so it is
    // the safe default; the toggle is there for anyone who wants to retry hw on another device.
    // Legacy AVI (old XviD/DivX SD rips): decoded in SOFTWARE — the Amlogic MPEG-4 block mangles
    // them and chokes on DivX packed bitstream — but rendered onto the TV's VIDEO PLANE through the
    // GPU vout (gles2 into the attached Surface). This is the third iteration of this path, each
    // step forced by evidence:
    //  - MediaCodec to the plane: dirty decode (user's complaint, packed-bitstream file);
    //  - avcodec via android_display to the plane: stuttered — that vout writes CPU pixels into
    //    uncached gralloc under a blocking vsync lock (libVLC flags it is_slow);
    //  - avcodec via the vmem/GPU-texture path: smooth 25/25, but OFF the video plane — and the
    //    user's side-by-side photos vs VLC showed the real quality lever for SD is the TV's own
    //    NPU upscaler, which only processes the video plane. VLC-Android is sharp because its GL
    //    vout renders into a SurfaceView; :vout=gles2 is that same output.
    //  - avcodec via gles2 to the plane: smooth (TV telemetry 25/25 fps) and correctly framed once
    //    the layer geometry was fixed — but still soft, because gles2 hands the SurfaceView an
    //    RGBX buffer. An RGB layer is graphics to the panel; its video engine (the scaler and the
    //    picture processing that make VLC-Android sharp on these rips) only runs on layers fed YUV
    //    at the picture's own size. Hence --vout=android_display for this path: it does exactly
    //    that, and its CPU blit is trivial at SD sizes. The stutter of the very first attempt on
    //    this vout came from the per-frame setGeometry/requestLayout storm, which
    //    syncSurfaceGeometry's change-guard has since eliminated.
    const bool legacyAvi = isAvi;
#ifdef Q_OS_ANDROID
    // Sharpness lever for the surface path (how VLC-Android does it): pin the Surface BUFFER to the
    // video's native size once dimensions are known (poll() below), so the vout — gles2 included;
    // the module telemetry proved a per-media ":vout=" override is silently ignored — renders 1:1
    // and the TV's scaler upscales native pixels. Reset per media: a following non-avi (or the hw
    // path) must get its layout-sized buffer back.
    // Candidate only. Whether the buffer actually gets pinned is decided in poll() from the decoder
    // libVLC really opened, because ":codec=mediacodec_ndk,all" silently falls back to avcodec on a
    // stream MediaCodec refuses — and that fallback needs the pin exactly like the software path.
    m_legacyAviActive = legacyAvi;
    s_umpSoftwareVideoDecoder.store(false);
    m_declaredFps = 0.0;   // new media: its own rate has to be declared to the display again
    // libVLC's stats belong to the media object, so a new media starts its counters at 0 — while the
    // "previous" totals here still held the last media's. The deltas went negative or absurd
    // ("plane fps -14038.1 (… dec -117914 …)", "plane fps 57305.8", tv_debug.log 21-23.09), and the
    // clock kept running across the gap between media (hours, for the first line after a pause).
    m_planeStatsTick = 0;
    m_planeShownPrev = m_planeLostPrev = m_planeDecodedPrev = 0;
    m_planeStatsClock.start();
    // Keep the pin ONLY across the pin-restart of the same source (see poll(): the buffer must be
    // pinned BEFORE the vout exists, so learning the size forces one stop+play — this play() call).
    // Any other media change clears it, or the next title inherits a 640×352 buffer.
    const bool keepPin = legacyAvi && m_fixedW > 0 && m_source == m_pinnedFor;
    if (!keepPin) {
        if (m_fixedW > 0 && m_surfaceMode && m_vout.isValid()) {
            m_vout.callMethod<void>("clearFixedSize", "()V");
            QJniEnvironment().checkAndClearExceptions();
        }
        m_fixedW = m_fixedH = 0;
        m_pinnedFor.clear();
    }
    // PIN UP FRONT when the gateway already told us the picture size (/api/streams "video" — it read
    // the file's own header before we opened it). The poll() path below can only learn the size from
    // a RUNNING vout, and the buffer has to be pinned BEFORE the vout exists — so it pins, stops and
    // replays, which costs a second network open and a visible hitch at the start of every episode
    // ("surface buffer pinned … restarting" twice per play in tv_debug.log). With the size known here
    // there is nothing to learn: pin now, play once. Only for the rips we already decided to software
    // decode — for anything else the pin still waits for poll() to see which decoder really opened.
    if (!keepPin && legacyAvi && m_surfaceMode && m_vout.isValid()
        && m_sourceHints.value(QStringLiteral("bframes")).toBool()) {
        const int hw = m_sourceHints.value(QStringLiteral("width")).toInt();
        const int hh = m_sourceHints.value(QStringLiteral("height")).toInt();
        if (hw > 0 && hh > 0) {
            m_fixedW = hw; m_fixedH = hh;
            m_pinnedFor = m_source;
            m_vout.callMethod<void>("setFixedSize", "(II)V", jint(hw), jint(hh));
            QJniEnvironment().checkAndClearExceptions();
            m_lastSurfaceGeom = QRect();   // force the aspect-fitted geometry pass
            syncSurfaceGeometry();
            UmpDebug::note(QStringLiteral("surface buffer pre-pinned to %1x%2 from the gateway probe")
                               .arg(hw).arg(hh));
        }
    }
    // Declare the content's frame rate BEFORE playback whenever the gateway's probe already read it
    // out of the file. Asking the panel for a matching mode recreates the Surface (see
    // UmpVout.applyPreferredMode), and doing that a second into the film means doing it under a live
    // decoder — here it lands while the player is still on its loading spinner, before libVLC has
    // attached any output. poll() still handles everything the probe cannot describe (mkv/mp4, direct
    // mode), where the rate is only known once the stream is parsed.
    if (m_surfaceMode && m_vout.isValid()) {
        const double hintFps = m_sourceHints.value(QStringLiteral("fps")).toDouble();
        if (hintFps > 1.0 && hintFps < 480.0)
            declareFrameRate(hintFps, true);   // poll() reads the panel back a few seconds from now
    }
#endif
    // Not every legacy .avi belongs on the hardware decoder. The gateway probes the head of the file
    // (/api/streams "video", see server aviProbeFor) and tells B-frame encodes apart from I/P-only
    // ones: on the TV, MediaCodec + libVLC's mediacodec timing turn XviD WITH B-frames (VirtualDubMod
    // rips such as «Отчаянные домохозяйки», packed-bitstream DivX) into a judder — every picture
    // arrives ~250 ms "too late" and about half are dropped (tv_debug.log 2026-08-18: `plane fps
    // 13–24, lost 45/4s` on a 23.976 fps file), while the I/P-only LostFilm rips play flawlessly.
    // So a B-frame rip is SOFTWARE-decoded (avcodec) while staying on the video plane, whose buffer
    // is pinned to the picture's own size up front (see the pin block above) so the vout renders 1:1
    // and starts ONCE. What such a rip loses is the panel's picture engine, which only processes
    // decoder-produced buffers — a fair trade for a picture that does not judder. No hint (direct
    // mode / older gateway) = hardware, exactly as before.
    const bool aviBFrames = legacyAvi && m_sourceHints.value(QStringLiteral("bframes")).toBool();
    if (m_hwDecode && m_surfaceMode && !aviBFrames) {
        // Full hardware chain: MediaCodec decodes and renders DIRECTLY into the TV's video surface.
        // Direct rendering is what we had to switch off for the texture path (its opaque pictures
        // cannot be read back); with a real Surface it is exactly what we want — zero copies, and
        // the panel's picture engine gets the frames.
        //
        // Legacy AVI used to be excluded here and forced onto the software decoder. That exclusion
        // is what kept these rips soft: on Amlogic a layer only reaches the video plane (and with it
        // the panel's scaler and picture processing) when its buffers come from the DECODER — the
        // vendor gralloc flag is set by MediaCodec, never by a CPU-filled or GL-rendered buffer. So
        // no amount of vout or buffer-size work on the software path could ever match VLC-Android,
        // which hardware-decodes by default. If MediaCodec declines the stream, ",all" falls back to
        // avcodec and the software pin path above takes over as before.
        libvlc_media_add_option(media, ":codec=mediacodec_ndk,all");
        libvlc_media_add_option(media, ":mediacodec-dr");
        if (legacyAvi)
            UmpDebug::note(QStringLiteral("legacy .avi -> hardware decode onto the video plane"));
    } else if (m_hwDecode && !aviBFrames) {
        libvlc_media_add_option(media, ":codec=mediacodec_ndk,all");
        libvlc_media_add_option(media, ":no-mediacodec-dr");   // opaque pictures can't reach vmem
    } else {
        libvlc_media_add_option(media, ":codec=avcodec");
        if (aviBFrames)
            UmpDebug::note(QStringLiteral("legacy .avi with B-frames (%1 %2x%3) -> software decode, %4")
                               .arg(m_sourceHints.value(QStringLiteral("fourcc")).toString())
                               .arg(m_sourceHints.value(QStringLiteral("width")).toInt())
                               .arg(m_sourceHints.value(QStringLiteral("height")).toInt())
                               .arg(m_surfaceMode ? QStringLiteral("surface path") : QStringLiteral("texture path")));
    }
#endif
    // «Ровная громкость» is not a media option (that never worked): umpApplyLevel, after set_media below.
#ifdef Q_OS_ANDROID
    // Digital audio: hand AC3/E-AC3/DTS to the TV or receiver as a bitstream instead of decoding and
    // downmixing them here. Opt-in ("Цифровой звук" in Settings), because a receiver that cannot
    // decode the format produces silence rather than an error, and there is no way to detect that
    // from our side. Read per playback so the toggle needs no restart.
    if (QSettings().value(QStringLiteral("audioPassthrough"), false).toBool()) {
        libvlc_media_add_option(media, ":spdif");
        UmpDebug::note(QStringLiteral("audio: passthrough (spdif) requested"));
    }
#endif
#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    // GPU path: decode on the GPU (NVDEC via D3D11VA) so frames stay as D3D11 textures for RTX VSR.
    if (m_gpuMode)
        libvlc_media_add_option(media, ":avcodec-hw=d3d11va");
#endif
    // CDN headers (Umedia gates on these). libVLC reads them as per-media options.
    if (!m_httpUserAgent.isEmpty())
        libvlc_media_add_option(media, QByteArray(":http-user-agent=" + m_httpUserAgent.toUtf8()).constData());
    if (!m_httpReferrer.isEmpty())
        libvlc_media_add_option(media, QByteArray(":http-referrer=" + m_httpReferrer.toUtf8()).constData());
    libvlc_media_player_set_media(m_mp, media);
    libvlc_media_release(media);
    // «Ровная громкость»: the previous input is gone now, so the audio output may be rebuilt. Off on a
    // fresh player = nothing to do (it has no filter).
    if (m_vlcLevel == -1 && !m_audioNormalize) m_vlcLevel = 0;
    umpApplyLevel(m_mp, m_audioNormalize, m_vlcLevel);

    // Tracks belong to the previous media; clear until the new ones are enumerated (poll()).
    if (m_positionMs != 0) { m_positionMs = 0; emit positionMsChanged(); }
    if (m_durationMs != 0) { m_durationMs = 0; emit durationMsChanged(); }
    if (m_loadErrorCount != 0) { m_loadErrorCount = 0; emit loadErrorCountChanged(); }
    if (!m_audioTracks.isEmpty()) { m_audioTracks.clear(); emit audioTracksChanged(); }
    if (!m_audioTrack.isEmpty()) { m_audioTrack.clear(); emit audioTrackChanged(); }
    if (!m_subtitleTracks.isEmpty()) { m_subtitleTracks.clear(); emit subtitleTracksChanged(); }
    if (!m_subtitleTrack.isEmpty()) { m_subtitleTrack.clear(); emit subtitleTrackChanged(); }
    m_audioUserSel = false;   // new media → let the poll pick up its default track again
    m_subUserSel = false;

    // Attach slaves BEFORE play (libVLC wants slaves added before playback starts): the external audio
    // dub, then any sidecar subtitle files. Subtitles are passive (select=false) — they show up in the
    // menu but stay off until the user picks one.
    if (!m_audioSlave.isEmpty()) {
        if (libvlc_media_player_add_slave(m_mp, libvlc_media_slave_type_audio,
                                          m_audioSlave.toUtf8().constData(), true) != 0)
            std::fprintf(stderr, "VlcVideoItem: failed to add audio slave\n");
    }
    for (const QString &sub : m_subtitleSlaves) {
        if (libvlc_media_player_add_slave(m_mp, libvlc_media_slave_type_subtitle,
                                          sub.toUtf8().constData(), false) != 0)
            std::fprintf(stderr, "VlcVideoItem: failed to add subtitle slave: %s\n", sub.toUtf8().constData());
    }

#if defined(Q_OS_ANDROID)
    // Claim the audio (and with it the transport keys) BEFORE the first sample is rendered, so
    // whatever else was making noise is asked to stop first rather than mixed with for a moment.
    m_lastTransportMs = QDateTime::currentMSecsSinceEpoch();   // see togglePlay()
    m_pausedByFocus = false;
    m_pausedByBackground = false;
    acquireAudioFocus();
#endif
    libvlc_media_player_play(m_mp);
    UmpDebug::mark(QStringLiteral("play-called"));
#if defined(Q_OS_ANDROID)
    // The volume is the item's, not the media player's: a player built fresh — after an ExoPlayer
    // turn (releaseVlcForExo), or a reload() — starts at libVLC's 100, and poll() then reported THAT
    // to the HUD and m_volume: a fallback after the user turned it down (or during a duck) started
    // loud. libVLC 3 keeps the value on the player's audio output, which exists from the player's
    // creation, so it holds for the stream that is starting. A no-op for a reused player.
    libvlc_audio_set_volume(m_mp, m_volume);
#endif
    setAudioDelayMs(m_audioDelayMs);   // delay resets on media change → re-apply
    if (m_playbackRate != 1.0) libvlc_media_player_set_rate(m_mp, static_cast<float>(m_playbackRate));
#if UMP_VLC4
    if (m_subtitleScale != 1.0) libvlc_video_set_spu_text_scale(m_mp, static_cast<float>(m_subtitleScale));
#endif
    m_poll.start();
}

void VlcVideoItem::setPlaybackRate(qreal r)
{
    if (r < 0.25) r = 0.25; else if (r > 4.0) r = 4.0;
    if (qFuzzyCompare(r, m_playbackRate)) return;
    m_playbackRate = r;
    if (m_mp) libvlc_media_player_set_rate(m_mp, static_cast<float>(r));
#ifdef Q_OS_ANDROID
    if (exoActive()) ExoEngine::setRate(float(r));
#endif
    emit playbackRateChanged();
}

void VlcVideoItem::setAudioNormalize(bool on)
{
    if (on == m_audioNormalize) return;
    m_audioNormalize = on;   // libVLC: from the next play() (umpApplyLevel)
#ifdef Q_OS_ANDROID
    if (exoActive()) ExoEngine::setNormalize(on);   // ExoPlayer applies it live
#endif
    emit audioNormalizeChanged();
}

void VlcVideoItem::setSubtitleScale(qreal s)
{
    if (s < 0.25) s = 0.25; else if (s > 5.0) s = 5.0;
    if (qFuzzyCompare(s, m_subtitleScale)) return;
    m_subtitleScale = s;
#if UMP_VLC4
    if (m_mp) libvlc_video_set_spu_text_scale(m_mp, static_cast<float>(s));   // live; 3.x build no-ops
#endif
    emit subtitleScaleChanged();
}

void VlcVideoItem::setChapter(int index)
{
    if (m_mp && index >= 0) libvlc_media_player_set_chapter(m_mp, index);
}
void VlcVideoItem::nextChapter()  { if (m_mp) libvlc_media_player_next_chapter(m_mp); }
void VlcVideoItem::prevChapter()  { if (m_mp) libvlc_media_player_previous_chapter(m_mp); }

// ---- keep the screen awake while a player is open -----------------------------------------------
// Watching a film is the one thing a user does that produces no key presses, so the TV's own idle
// timer (and Windows' screensaver) blanks the picture mid-scene. The screens hold it for as long as
// they are open (PlayerScreen / MusicPlayerScreen); stop() and the destructor let go. Each item holds
// in its own name (ScreenAwake.h): one player closing, or the launcher's screensaver going away, no
// longer takes the screen from another that still wants it.
void VlcVideoItem::setKeepScreenOn(bool on) { UmpScreenAwake::hold(this, on); }

// The first song after an app start took 1.9 s from link to sound, the next ones 0.5-0.9 s (tv_debug.log
// 19.10): that open built ExoPlayer and used the audio path for the first time. The music player calls
// this while the gateway resolves the link (~3 s), so the work is done by then (docs/24).
void VlcVideoItem::warmUp()
{
#if defined(Q_OS_ANDROID)
    if (EngineChoice::effective() == QLatin1String("exo"))
        ExoEngine::warmUp();
#else
    // The desktop's engine is libVLC, and each player item builds its own instance: libvlc_new (the
    // plugins) took 0.55 s of the 1.06 s from link to sound. Built on a worker thread meanwhile.
    if (m_vlc || m_vlcWarm.valid())
        return;
    umpClearProxyEnv();
    const bool verbose = !qgetenv("UMP_VLC_LOG").isEmpty();
    // QSettings belongs to the GUI thread. Copy the already-bound style before the
    // worker starts so the first frame never waits for a second settings backend.
    const bool box = m_subtitleBox;
    const int bottom = m_subtitleBottomPercent;
    m_vlcWarm = std::async(std::launch::async, [verbose, box, bottom] { return umpVlcNew(verbose, box, bottom); });
#endif
}

// ---- platform media integration (Android) --------------------------------------------------------
// Two things the app owed the system and never paid: audio focus and a media session.
//
// Without focus we are simply deaf to the rest of the box — the assistant answers over the film, a
// notification chimes into the dialogue, another player starts and both stream at once. And because
// nothing was ever told that playback stopped, leaving for the home screen left the soundtrack
// running behind the launcher, over a Surface that Android had already destroyed.
//
// The session is the other half: it is what keeps the remote's transport keys working when our
// window is not the one holding input focus, and what lets the platform know a film is playing at
// all. Both live here rather than in QML because the decisions belong next to the player state.
#if defined(Q_OS_ANDROID)
// The callbacks arrive from the Android UI thread with no context of their own, so they are routed
// to whichever item is currently playing. One player exists at a time (the player screen is a
// Loader).
//
// The routing deliberately does NOT hand the player object itself across the thread boundary. A
// pointer read on the UI thread and dereferenced by invokeMethod is a use-after-free waiting to
// happen: the Qt thread can finish ~VlcVideoItem in the gap between the two, and a QPointer would
// not help — it is not thread-safe either. So the callbacks post to a HUB object that is created
// once and never destroyed, and the lookup of the current player happens inside the lambda, on the
// Qt thread, where the pointer is only ever written.
static VlcVideoItem *s_umpMediaOwner = nullptr;          // Qt thread only
static std::atomic<QObject *> s_umpMediaHub{nullptr};    // immortal; created on the Qt thread

// The focus and the session are process-wide too: an item torn down after a newer one took them must
// not abandon them under it (see the destructor).
static bool umpMayReleaseMedia(const VlcVideoItem *item)
{
    return !s_umpMediaOwner || s_umpMediaOwner == item;
}

static QObject *umpMediaHub()
{
    QObject *hub = s_umpMediaHub.load();
    if (!hub) {
        hub = new QObject;   // parentless and never deleted, by design: see above
        s_umpMediaHub.store(hub);
    }
    return hub;
}

// Bound by name, not registerNativeMethods: the JNI signature lookup finds these in our own .so,
// which Qt's loader has already pulled in by the time any Java here can run.
extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpAudioFocus_nativeFocusChange(JNIEnv *, jclass, jint change)
{
    QObject *hub = s_umpMediaHub.load();
    if (!hub) return;   // nothing has played yet, so there is nothing this could be about
    QMetaObject::invokeMethod(hub, [change] {
        if (s_umpMediaOwner) s_umpMediaOwner->onAudioFocusChange(int(change));
    }, Qt::QueuedConnection);
}

extern "C" JNIEXPORT void JNICALL
Java_org_umediaplus_UmpMediaSession_nativeTransport(JNIEnv *, jclass, jint action, jlong arg)
{
    QObject *hub = s_umpMediaHub.load();
    if (!hub) return;
    QMetaObject::invokeMethod(hub, [action, arg] {
        if (s_umpMediaOwner) s_umpMediaOwner->onTransportAction(int(action), qint64(arg));
    }, Qt::QueuedConnection);
}

// Mirrors of the Java-side constants (UmpAudioFocus / UmpMediaSession).
enum { UMP_FOCUS_GAIN = 1, UMP_FOCUS_LOSS = 2, UMP_FOCUS_LOSS_TRANSIENT = 3, UMP_FOCUS_DUCK = 4,
       UMP_FOCUS_REFUSED = 5 };
enum { UMP_ACT_PLAY = 1, UMP_ACT_PAUSE = 2, UMP_ACT_TOGGLE = 3, UMP_ACT_STOP = 4, UMP_ACT_SEEK = 5,
       UMP_ACT_NEXT = 6, UMP_ACT_PREV = 7, UMP_ACT_FF = 8, UMP_ACT_REW = 9 };

void VlcVideoItem::acquireAudioFocus()
{
    s_umpMediaOwner = this;
    umpMediaHub();   // build the routing target before any Java below can call back into it
    QJniObject ctx = QNativeInterface::QAndroidApplication::context();
    if (!ctx.isValid()) return;
    // Fire and forget (03.11.2026): the request runs on UmpAudioFocus's own thread, and a refusal comes back
    // as UMP_FOCUS_REFUSED through onAudioFocusChange. Waiting for its answer here held the GUI thread
    // ~125 ms, up to 1.5 s, on every play (the stall sampler's STALL JAVA lines).
    QJniObject::callStaticMethod<jboolean>(
        "org/umediaplus/UmpAudioFocus", "request", "(Landroid/content/Context;)Z", ctx.object());
    QJniEnvironment().checkAndClearExceptions();
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpMediaSession", "create",
                                       "(Landroid/app/Activity;)V", ctx.object());
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpMediaSession", "setActive", "(Z)V",
                                       jboolean(true));
    QJniEnvironment().checkAndClearExceptions();
    setNowPlaying(m_nowTitle, m_nowSubtitle);   // (re)publish whatever the player screen gave us
}

void VlcVideoItem::releaseAudioFocus()
{
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpAudioFocus", "abandon", "()V");
    // Released, not just deactivated: the session holds a strong reference to the Activity it was
    // built with, and an inactive one left behind for the life of the process would keep a stale
    // Activity alive. play() builds a fresh one.
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpMediaSession", "release", "()V");
    QJniEnvironment().checkAndClearExceptions();
    m_pausedByFocus = false;
    m_pausedByBackground = false;
    if (m_ducked) { setVolume(m_volumeBeforeDuck); m_ducked = false; }
    if (s_umpMediaOwner == this) s_umpMediaOwner = nullptr;
}

void VlcVideoItem::onAudioFocusChange(int change)
{
    // A duck must be undone on the way out of every branch, not only on GAIN: if the chime that
    // ducked us is followed by a real loss, the film would come back at a quarter of its volume and
    // stay there — the same libVLC player is reused across media, so it survives the next episode too.
    const auto unduck = [this] { if (m_ducked) { setVolume(m_volumeBeforeDuck); m_ducked = false; } };

    switch (change) {
    case UMP_FOCUS_LOSS:
        // Someone took over for good. Pause and stay paused — resuming behind the user's back when
        // they have deliberately started something else would be the wrong guess.
        m_pausedByFocus = false;
        unduck();
        if (m_playing) { pause(); emit interrupted(); }
        UmpDebug::note(QStringLiteral("audio focus lost - paused"));
        break;
    case UMP_FOCUS_LOSS_TRANSIENT:
        // A short interruption (the assistant, a call). The user never asked to stop, so remember to
        // pick it back up.
        unduck();
        if (m_playing) { m_pausedByFocus = true; pause(); emit interrupted(); }
        UmpDebug::note(QStringLiteral("audio focus lost briefly - paused"));
        break;
    case UMP_FOCUS_DUCK:
        // A chime that expects us to get quieter, not to stop. Normally unreachable: the request is
        // built with setWillPauseWhenDucked(false), so the platform attenuates our stream itself and
        // sends no code — which is what a film wants. Kept as a safety net for a device that
        // delivers one regardless, since the alternative is a soundtrack stuck at a quarter volume.
        if (!m_ducked) { m_volumeBeforeDuck = m_volume; setVolume(m_volume / 4); m_ducked = true; }
        break;
    case UMP_FOCUS_GAIN:
        unduck();
        // Only undo OUR pause, and only if nothing else is still holding playback down.
        //
        // The application state is asked for directly rather than trusted to m_pausedByBackground:
        // that flag is only set when the app is backgrounded WHILE PLAYING, so a film already paused
        // by this very focus loss leaves it clear — and without this check, the assistant finishing
        // its sentence would start the film behind the launcher, which is exactly the bug the
        // background pause exists to prevent.
        //
        // set_pause(0), not togglePlay(): m_playing is written from libVLC's event callback, so it
        // still reads "playing" for a moment after we asked for a pause. A toggle gated on it would
        // land the wrong way round whenever focus came back inside that window; an explicit resume
        // cannot, and is a no-op if playback is already running.
        if (m_pausedByFocus && !m_pausedByBackground) {
            if (qGuiApp->applicationState() == Qt::ApplicationActive) {
                setPausedInternal(false);
                UmpDebug::note(QStringLiteral("audio focus back - resumed"));
            } else {
                // We paused it and we still owe the resume — just not now. Hand the debt to the
                // background flag so coming back to the app picks the film up where it left off.
                m_pausedByBackground = true;
                UmpDebug::note(QStringLiteral("audio focus back while away - resume deferred"));
            }
        }
        m_pausedByFocus = false;
        break;
    case UMP_FOCUS_REFUSED:
        // The request runs on UmpAudioFocus's own thread now and answers here. A refusal is not a reason
        // to deny the user their film: someone else owns the audio right now and the platform mixes us in.
        UmpDebug::note(QStringLiteral("audio focus refused"));
        break;
    default:
        break;
    }
}

void VlcVideoItem::onTransportAction(int action, qint64 arg)
{
    // The same key press can reach us twice (see m_lastTransportMs). Toggles are the pair that
    // cancel out, so they are the ones gated.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool isToggle = (action == UMP_ACT_PLAY || action == UMP_ACT_PAUSE || action == UMP_ACT_TOGGLE);
    if (isToggle && now - m_lastTransportMs < 400) return;
    if (isToggle) m_lastTransportMs = now;

    switch (action) {
    // Explicit set_pause rather than a toggle gated on m_playing: that flag lags libVLC's own event
    // by a moment, so a toggle can land the wrong way round. These two are also emphatically NOT
    // play(), which reloads the media from the top and would throw the position away.
    case UMP_ACT_PLAY:   setPausedInternal(false);     break;
    case UMP_ACT_PAUSE:  setPausedInternal(true);      break;
    case UMP_ACT_TOGGLE: togglePlay();                 break;
    case UMP_ACT_STOP:   stop();                       break;
    case UMP_ACT_SEEK:   seek(int(arg));               break;
    case UMP_ACT_FF:     nudge(30000);                 break;
    case UMP_ACT_REW:    nudge(-30000);                break;
    // Next/previous episode is the player screen's business (it owns the episode list), so they are
    // surfaced as ordinary media keys there rather than being invented here.
    case UMP_ACT_NEXT:   nudge(60000);                 break;
    case UMP_ACT_PREV:   seek(0);                      break;
    default: break;
    }
}

void VlcVideoItem::sessionSync(bool force)
{
    if (!force && ++m_sessionTick < 4) return;   // poll runs at 250 ms; once a second is plenty
    m_sessionTick = 0;
    QJniObject::callStaticMethod<void>("org/umediaplus/UmpMediaSession", "setPlaybackState", "(ZJF)V",
                                       jboolean(m_playing), jlong(m_positionMs),
                                       jfloat(float(m_playbackRate)));
    QJniEnvironment().checkAndClearExceptions();
}

void VlcVideoItem::applyAppState(Qt::ApplicationState st)
{
    // Deliberately NOT ApplicationInactive: Android reports that for anything that merely covers the
    // window — a system dialog, the volume overlay, the package installer our own updater opens —
    // and pausing the film for those would be wrong. Suspended/Hidden is the state that means the
    // user actually left, and it is also when the video Surface goes away underneath us.
    const bool away = (st == Qt::ApplicationSuspended || st == Qt::ApplicationHidden);
    if (away || st == Qt::ApplicationActive)
        m_planeStatsRebase = true;   // see the member: the stats window must not span the absence
    if (away) {
        if (m_playing) {
            m_pausedByBackground = true;
            pause();
            emit interrupted();   // the process may not survive the background; persist now
            UmpDebug::note(QStringLiteral("app backgrounded - paused"));
        }
    } else if (st == Qt::ApplicationActive && m_pausedByBackground) {
        m_pausedByBackground = false;
        // Explicit resume rather than a toggle — see the note in onAudioFocusChange. Skipped while
        // something else still holds playback down (the assistant is talking).
        if (!m_pausedByFocus && hasMedia()) {
            setPausedInternal(false);
            UmpDebug::note(QStringLiteral("app foregrounded - resumed"));
        }
    }
}
#endif   // Q_OS_ANDROID

void VlcVideoItem::setNowPlaying(const QString &title, const QString &subtitle)
{
    m_nowTitle = title;
    m_nowSubtitle = subtitle;
#if defined(Q_OS_ANDROID)
    QJniObject::callStaticMethod<void>(
        "org/umediaplus/UmpMediaSession", "setMetadata", "(Ljava/lang/String;Ljava/lang/String;J)V",
        QJniObject::fromString(title).object<jstring>(),
        QJniObject::fromString(subtitle).object<jstring>(), jlong(m_durationMs));
    QJniEnvironment().checkAndClearExceptions();
#endif
}

// The one place that pauses/resumes whatever engine holds the media. libVLC: explicit set_pause, never
// the toggle (see onAudioFocusChange). ExoPlayer: play()/pause() plus our own record of the intent,
// because the snapshot the getters read lags the request by a hop through its thread.
void VlcVideoItem::setPausedInternal(bool paused)
{
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        m_exoWantPlay = !paused;
        m_exoCmdClock.restart();
        if (paused) ExoEngine::pause(); else ExoEngine::play();
        return;
    }
#endif
    if (m_mp) libvlc_media_player_set_pause(m_mp, paused ? 1 : 0);
}

bool VlcVideoItem::hasMedia() const
{
    return exoActive() || m_mp != nullptr;
}

void VlcVideoItem::pause()
{
#if defined(Q_OS_ANDROID)
    m_lastTransportMs = QDateTime::currentMSecsSinceEpoch();
#endif
    setPausedInternal(true);
}
void VlcVideoItem::resume()
{
#if defined(Q_OS_ANDROID)
    m_lastTransportMs = QDateTime::currentMSecsSinceEpoch();   // see togglePlay()
#endif
    // Nothing loaded, or the media is over: "play" can only mean start it — which is what the
    // Play key did before, and the only case where that was right.
    if (!hasMedia() || m_status == QStringLiteral("ended") || m_status == QStringLiteral("idle")) {
        play();
        return;
    }
    setPausedInternal(false);
}
void VlcVideoItem::togglePlay()
{
#if defined(Q_OS_ANDROID)
    // Stamped in every transport entry point QML can reach (play/pause/togglePlay), not only here:
    // when a media key arrives at the focused window first, one of these is the call that happens,
    // and the media session's copy of the same key must be the one dropped. The player screen maps
    // the dedicated Play and Pause keys to resume()/pause() rather than to the toggle.
    m_lastTransportMs = QDateTime::currentMSecsSinceEpoch();
    if (exoActive()) { setPausedInternal(m_exoWantPlay); return; }   // toggle OUR intent, not the snapshot
#endif
    if (!m_mp) { play(); return; }
    libvlc_media_player_pause(m_mp);
}
void VlcVideoItem::stop()
{
#if defined(Q_OS_ANDROID)
    m_fallbackTimer.stop();
    m_planeWait.stop();   // a play still waiting for the plane is called off with the rest
    m_planeWaitFor = PlaneWaitNone;
    if (exoActive()) {
        if (ExoEngine::isEventSinkOwner(this))   // not a newer item's media (see the destructor)
            ExoEngine::stop();   // the Surface stays ExoPlayer's until the item goes (destructor)
        m_exoFresh = false;  // the idle snapshot that follows is not news for the properties
        if (!m_subtitleText.isEmpty()) { m_subtitleText.clear(); emit subtitleTextChanged(); }
    }
    // On the plane the player is stopped AND released on the reaper thread (both player screens call
    // this on their way out: the music player measured libVLC 3's stop at ~2 s here). The next play()
    // builds a fresh one, after it is gone (vlcPlaneWait).
    if (m_mp && !m_mpVmem) {
        m_poll.stop();
        retireVlcPlayer();
    }
#endif
    if (m_mp) {
        QElapsedTimer stopClock;
        stopClock.start();
        umpStop(m_mp);
        UmpDebug::note(QStringLiteral("teardown: vlc stop %1 ms (GUI thread)").arg(stopClock.elapsed()));
    }
    m_poll.stop();
    // No Stopped event is subscribed, so nothing else would ever drop the hold on the way out.
    UmpScreenAwake::hold(this, false);
#if defined(Q_OS_ANDROID)
    releaseAudioFocus();
    // Give the panel its own refresh rate back. This has to happen HERE and not only in
    // detachAndroidSurface(): leaving the player does not detach — the layer is parked on purpose so
    // the next playback attaches instantly — so a film that switched the TV to 24/48 Hz would
    // otherwise leave the whole interface animating at that rate long after it ended.
    if (m_vout.isValid()) {
        m_vout.callMethod<void>("clearPreferredMode", "()V");
        QJniEnvironment().checkAndClearExceptions();
    }
    m_declaredFps = 0.0;   // the next media declares its own rate (and re-picks a mode) from scratch
    m_fpsVerifyTick = -1;
#endif
}

void VlcVideoItem::seek(int ms)
{
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        m_exoLastSeekMs = ms < 0 ? 0 : ms;   // where a fallback to libVLC has to land
        ExoEngine::seekTo(m_exoLastSeekMs);
        return;
    }
#endif
    if (m_mp) umpSetTime(m_mp, ms < 0 ? 0 : ms);
}
void VlcVideoItem::seekFraction(qreal f)
{
    if (hasMedia() && m_durationMs > 0) seek(int(f * m_durationMs));
}
void VlcVideoItem::nudge(int ms) { seek(m_positionMs + ms); }

void VlcVideoItem::changeVolume(int delta)
{
#if defined(Q_OS_ANDROID)
    // ExoPlayer's volume only ever changes through setVolume() below, so m_volume IS its volume.
    if (exoActive()) { setVolume(m_volume + delta); return; }
#endif
    if (!m_mp) return;
    setVolume(libvlc_audio_get_volume(m_mp) + delta);
}

void VlcVideoItem::setVolume(int v)
{
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        v = qBound(0, v, 125);   // same scale as libVLC: >100 is a boost
        ExoEngine::setVolume(v);
        if (v != m_volume) { m_volume = v; emit volumeChanged(); }
        return;
    }
#endif
    if (!m_mp) return;
    if (v < 0) v = 0;
    if (v > 125) v = 125;          // 0..100 nominal; libVLC allows boosting to ~125
    libvlc_audio_set_volume(m_mp, v);
    if (v != m_volume) { m_volume = v; emit volumeChanged(); }   // #37: HUD binds to this
}

#if defined(Q_OS_ANDROID)
// Frames ExoPlayer LOST, in libVLC's sense (too late, thrown away): dropped output buffers plus input
// dropped to catch up to a keyframe. NOT its "skipped" count — those are the decode-only frames
// between the keyframe and a seek target, every seek has them, and counting them made each resume
// read "lost 158" in the log and in the stats overlay on a perfectly clean run (emulator, 23.09).
static qint64 exoLostFrames(const QJsonObject &o)
{
    if (o.contains(QStringLiteral("droppedTotal")))
        return o.value(QStringLiteral("droppedTotal")).toInteger();
    return o.value(QStringLiteral("dropped")).toInteger();
}
#endif

QVariantMap VlcVideoItem::stats() const
{
    QVariantMap m;
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        // Same keys the overlay reads for libVLC, from ExoPlayer's decoder counters; plus which
        // engine/decoder is doing the work, which is the first thing to know on a bad picture.
        const QJsonObject o = QJsonDocument::fromJson(ExoEngine::statsJson().toUtf8()).object();
        m["fps"] = double(ExoEngine::frameRate());
        m["width"] = m_exoVideoW;
        m["height"] = m_exoVideoH;
        m["demuxBitrateKbps"] = o.value(QStringLiteral("bitrateKbps")).toInt();
        m["inputBitrateKbps"] = o.value(QStringLiteral("bitrateKbps")).toInt();
        m["decodedVideo"] = o.value(QStringLiteral("queuedInput")).toVariant();
        m["displayedPictures"] = o.value(QStringLiteral("rendered")).toVariant();
        m["lostPictures"] = exoLostFrames(o);
        m["demuxCorrupted"] = 0;
        m["engine"] = QStringLiteral("exo");
        m["videoDecoder"] = o.value(QStringLiteral("videoDecoder")).toString();
        m["audioDecoder"] = o.value(QStringLiteral("audioDecoder")).toString();
        m["hw"] = o.value(QStringLiteral("hw")).toBool();
        return m;
    }
#endif
    if (!m_mp) return m;
#ifndef UMP_VLC4
    m["fps"] = libvlc_media_player_get_fps(m_mp);   // removed from the libVLC 4.x public API
#else
    m["fps"] = 0.0;
#endif
    m["width"] = m_vw;
    m["height"] = m_vh;
    libvlc_media_t *media = libvlc_media_player_get_media(m_mp);
    if (media) {
        libvlc_media_stats_t st;
        if (libvlc_media_get_stats(media, &st)) {
            m["demuxBitrateKbps"] = qRound(st.f_demux_bitrate * 8000.0);   // MB/s float → kbit/s
            m["inputBitrateKbps"] = qRound(st.f_input_bitrate * 8000.0);
            m["decodedVideo"] = st.i_decoded_video;
            m["displayedPictures"] = st.i_displayed_pictures;
            m["lostPictures"] = st.i_lost_pictures;
            m["demuxCorrupted"] = st.i_demux_corrupted;
        }
        libvlc_media_release(media);   // get_media() took a ref
    }
    return m;
}

void VlcVideoItem::applyAudioSlave()
{
    if (!m_mp || m_audioSlave.isEmpty()) return;
    libvlc_media_player_add_slave(
        m_mp, libvlc_media_slave_type_audio, m_audioSlave.toUtf8().constData(), true);
    setAudioDelayMs(m_audioDelayMs);
}

void VlcVideoItem::setSubtitleSlaves(const QVariantList &urls)
{
    m_subtitleSlaves.clear();
    for (const QVariant &u : urls) {
        const QString s = u.toString();
        if (!s.isEmpty()) m_subtitleSlaves.push_back(s);
    }
}

void VlcVideoItem::poll()
{
#ifdef Q_OS_ANDROID
    if (exoActive()) {
        pollExo();
        if (m_mediaAction.load() && !m_soundMeasured.load()) {
            const qint64 at = ExoEngine::audioStartWallMs();
            if (at > 0) presentation(true, UmpDebug::actionClock() - std::max<qint64>(0,QDateTime::currentMSecsSinceEpoch()-at));
        }
        return;
    }
#endif
    if (!m_mp) return;
    if ((m_wantOutput && !m_outputSeen.load()) || (m_mediaAction.load() && (!m_soundMeasured.load() || !m_pictureMeasured.load()))) {
        if (auto *media=libvlc_media_player_get_media(m_mp)) {
            libvlc_media_stats_t samples{};
            if (libvlc_media_get_stats(media,&samples)) {
                if ((samples.i_played_abuffers || samples.i_displayed_pictures) && !m_outputSeen.exchange(true)) emit firstOutput();
                if (samples.i_played_abuffers > 0) presentation(true);
                if (samples.i_displayed_pictures > 0) presentation(false);
            }
            libvlc_media_release(media);
        }
    }
    const int pos = int(libvlc_media_player_get_time(m_mp));
    const int dur = int(libvlc_media_player_get_length(m_mp));
    if (pos != m_positionMs) { m_positionMs = pos; emit positionMsChanged(); }
    if (dur != m_durationMs) { m_durationMs = dur; emit durationMsChanged(); }
    const int chCount = libvlc_media_player_get_chapter_count(m_mp);
    if (chCount != m_chapterCount) { m_chapterCount = chCount; emit chaptersChanged(); }
    const int chCur = libvlc_media_player_get_chapter(m_mp);
    if (chCur != m_currentChapter) { m_currentChapter = chCur; emit currentChapterChanged(); }
    const int vol = libvlc_audio_get_volume(m_mp);   // reflect external volume changes in the HUD (#37)
    if (vol >= 0 && vol != m_volume) { m_volume = vol; emit volumeChanged(); }
    refreshAudioTracks();   // embedded tracks become known once the stream is parsed/playing
    refreshSubtitleTracks();
#ifdef Q_OS_ANDROID
    sessionSync();          // keep the system's playhead in step with ours (once a second)
    // Native-size surface buffer for legacy AVI (see play()): the dimensions only become known once
    // the demux has parsed the stream, so apply from here the first time they show up. Also narrows
    // the surface to the ASPECT-fitted rectangle — with a video-sized buffer the vout fills it
    // edge-to-edge, so letterboxing must come from the view geometry, not from bars in the buffer.
    if (m_surfaceMode && m_legacyAviActive && m_fixedW == 0 && m_vout.isValid()
        && s_umpSoftwareVideoDecoder.load()) {
        unsigned w = 0, h = 0;
        if (libvlc_video_get_size(m_mp, 0, &w, &h) == 0 && w > 0 && h > 0) {
            m_fixedW = int(w); m_fixedH = int(h);
            m_pinnedFor = m_source;
            m_vout.callMethod<void>("setFixedSize", "(II)V", jint(w), jint(h));
            QJniEnvironment().checkAndClearExceptions();
            m_lastSurfaceGeom = QRect();   // force the fitted-geometry pass below
            syncSurfaceGeometry();
            // Pinning under a LIVE vout leaves gles2 rendering into a dead EGL surface — frames
            // count as displayed but the screen stays black (caught on the emulator by screenshot
            // vs telemetry disagreement). The vout must be CREATED against the pinned buffer, so
            // restart playback once: stop here, queued play() re-opens everything; keepPin in
            // play() preserves the pin, and the position survives via m_pendingPinSeekMs.
            const libvlc_time_t t = libvlc_media_player_get_time(m_mp);
            m_pendingPinSeekMs = t > 3000 ? int(t) : 0;
            umpStop(m_mp);
            m_vlcRestart = true;   // the same media on the same engine: chooseEngine must not flip it
            QMetaObject::invokeMethod(this, [this] { play(); }, Qt::QueuedConnection);
            UmpDebug::note(QStringLiteral("surface buffer pinned to %1x%2 - restarting on it").arg(w).arg(h));
        }
    }
    // Late claim of the video plane. The Surface can take seconds to exist when the app is still
    // starting up, and giving up on it costs the whole episode (see attachAndroidSurface). Watch for
    // it and rebuild the player onto the plane the moment it is there — once per media, only while
    // actually playing, and never during the pin-restart. The position is restored through the same
    // m_pendingPinSeekMs the pin-restart uses, so the user sees one short reload instead of a film
    // that never runs at its own frame rate.
    if (m_surfaceRetry && m_hwDecode && !m_surfaceMode && m_playing && m_pendingPinSeekMs == 0) {
        QJniObject vout = umpSharedVout();
        // (and no libVLC player of an earlier playback still stopping on the plane: see umpRetire)
        if (umpVlcRetiring() == 0 && vout.isValid() && vout.callMethod<jboolean>("isReady", "()Z")) {
            QJniEnvironment().checkAndClearExceptions();
            m_surfaceRetry = false;
            const libvlc_time_t t = libvlc_media_player_get_time(m_mp);
            m_pendingPinSeekMs = t > 3000 ? int(t) : 0;
            UmpDebug::note(QStringLiteral("surface became ready — switching to the TV video plane"));
            reload();
            m_vlcRestart = true;   // see the pin-restart above
            QMetaObject::invokeMethod(this, [this] { play(); }, Qt::QueuedConnection);
            return;
        }
        QJniEnvironment().checkAndClearExceptions();
    }
    // Frame-rate matching (Android 11+). 23.976 fps content on a 60 Hz panel is spread 3-2-3-2 over
    // the refreshes — a small regular stutter on pans that no frame counter can show, because nothing
    // is late and nothing is dropped. Declaring the content rate lets the platform switch the display
    // to a mode that divides evenly. The gateway's probe already carries fps for a legacy .avi; for
    // everything else libVLC knows it once the stream is parsed. Declared ONCE per media (and again
    // by UmpVout itself whenever a fresh Surface appears, which resets the rate).
    if (m_surfaceMode && m_vout.isValid() && m_declaredFps <= 0.0) {
        double fps = m_sourceHints.value(QStringLiteral("fps")).toDouble();
        if (fps <= 1.0)
            fps = double(libvlc_media_player_get_fps(m_mp));
        if (fps > 1.0 && fps < 480.0)
            declareFrameRate(fps, false);   // read the panel back in a few seconds (below)
    }
    verifyFrameRateTick();
    if (m_pendingPinSeekMs > 0 && m_surfaceMode && libvlc_media_player_get_length(m_mp) > 0) {
        libvlc_media_player_set_time(m_mp, m_pendingPinSeekMs);   // resume after the pin-restart
        m_pendingPinSeekMs = 0;
    }
    // …and after an exo->vlc fallback: ExoPlayer may already have taken the resume seek (QML asks
    // for it once, on the first known duration) before it gave up, so libVLC must land there too.
    if (m_pendingFallbackSeekMs > 0 && libvlc_media_player_get_length(m_mp) > 0) {
        umpSetTime(m_mp, m_pendingFallbackSeekMs);
        UmpDebug::note(QStringLiteral("engine fallback: libVLC resumed at %1 ms").arg(m_pendingFallbackSeekMs));
        m_pendingFallbackSeekMs = 0;
    }
    // Frame counters for the SURFACE path. The vmem path logs decode/render fps from its own
    // callbacks, but on the video plane libVLC renders without us in the loop — every plane
    // regression so far ("lags", "not ready in time") had to be diagnosed blind. libVLC's stats
    // carry displayed/lost totals; log the 4-second delta. Dormant unless debug tools are on.
    if (m_surfaceMode && UmpDebug::state().enabled && ++m_planeStatsTick >= 16) {   // 16 × 250 ms ≈ 4 s
        m_planeStatsTick = 0;
        if (libvlc_media_t *cm = libvlc_media_player_get_media(m_mp)) {
            libvlc_media_stats_t st{};
            const bool haveStats = libvlc_media_get_stats(cm, &st);
            if (haveStats && (!m_playing || m_planeStatsRebase)) {
                m_planeStatsRebase = false;
                // Paused: nothing to measure. Re-base silently so the first window after the resume
                // covers only playing time — 56k of 75k "plane fps" lines were "0.0" from pauses, one
                // session idled 13 h that way (whats-missing #15).
                m_planeStatsClock.restart();
                m_planeShownPrev = st.i_displayed_pictures;
                m_planeLostPrev  = st.i_lost_pictures;
                m_planeDecodedPrev = st.i_decoded_video;
            } else if (haveStats) {
                // Counters can only go backwards when they belong to a new media object (a restart
                // the per-media reset in play() did not see): measure from zero, never negative.
                if (st.i_displayed_pictures < m_planeShownPrev || st.i_lost_pictures < m_planeLostPrev
                    || st.i_decoded_video < m_planeDecodedPrev)
                    m_planeShownPrev = m_planeLostPrev = m_planeDecodedPrev = 0;
                const int dShown = st.i_displayed_pictures - m_planeShownPrev;
                const int dLost  = st.i_lost_pictures - m_planeLostPrev;
                // Frames LOST in bursts have exactly two possible stories, and one number tells them
                // apart: how many the decoder actually produced. dec ≈ shown+lost with the input
                // bitrate holding ⇒ the pictures existed and were dropped as late (display/sync/pool
                // pressure). dec falling short, or the bitrate dipping into the burst ⇒ the stream
                // was not arriving fast enough and everything downstream is a symptom.
                const int dDec = st.i_decoded_video - m_planeDecodedPrev;
                // Divide by the REAL elapsed time, not by the nominal 4 s. This poll runs on the GUI
                // thread: when it is busy the ticks stretch, and dividing by 4 anyway under-reports
                // the frame rate — which is exactly what made a healthy 23.976 fps stream read as
                // "22 fps" and sent an investigation after a deficit that was never there.
                const qint64 elapsedMs = m_planeStatsClock.isValid() ? m_planeStatsClock.elapsed() : 4000;
                m_planeStatsClock.restart();
                const double secs = elapsedMs > 0 ? double(elapsedMs) / 1000.0 : 4.0;
                if (m_planeShownPrev > 0 || dShown > 0)   // skip the pre-first-frame idle ticks
                    UmpDebug::note(QStringLiteral("plane fps %1  (lost %2/%3s, dec %4, in %5 kbit/s, "
                                                  "disc %6, total shown %7 lost %8)")
                                   .arg(dShown / secs, 0, 'f', 1).arg(dLost).arg(secs, 0, 'f', 1).arg(dDec)
                                   .arg(int(st.f_input_bitrate * 8000))
                                   .arg(st.i_demux_discontinuity)
                                   .arg(st.i_displayed_pictures).arg(st.i_lost_pictures));
                m_planeShownPrev = st.i_displayed_pictures;
                m_planeLostPrev  = st.i_lost_pictures;
                m_planeDecodedPrev = st.i_decoded_video;
            }
            libvlc_media_release(cm);
        }
    }
#endif
}

// "audio 2: [1] Русский · [2] English" — the one line that answers "is there anything to switch to,
// or is switching broken?" without a device in hand. Emitted once per media, only when the list
// actually changes; dormant unless debug tools are on.
static QString trackSummary(const char *kind, const QVariantList &list)
{
    QStringList parts;
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        parts << QStringLiteral("[%1] %2").arg(m.value("id").toString(), m.value("name").toString());
    }
    return QStringLiteral("%1 %2: %3").arg(QLatin1String(kind)).arg(list.size())
           .arg(parts.isEmpty() ? QStringLiteral("(none)") : parts.join(QStringLiteral(" · ")));
}

// Enumerate the current media's embedded audio tracks and the active one. libVLC exposes them only
// after the stream is parsed, so this is polled; it emits only on an actual change.
void VlcVideoItem::refreshAudioTracks()
{
    if (!m_mp) return;
    QVariantList list;
    QString current;
#if UMP_VLC4
    if (libvlc_media_tracklist_t *tl = libvlc_media_player_get_tracklist(m_mp, libvlc_track_audio, false)) {
        const size_t n = libvlc_media_tracklist_count(tl);
        for (size_t i = 0; i < n; ++i) {
            const libvlc_media_track_t *t = libvlc_media_tracklist_at(tl, i);
            if (!t || !t->psz_id) continue;
            const char *nm = t->psz_description ? t->psz_description
                             : (t->psz_language ? t->psz_language : t->psz_id);
            QVariantMap m;
            m.insert("id", QString::fromUtf8(t->psz_id));
            m.insert("name", QString::fromUtf8(nm));
            list.append(m);
        }
        libvlc_media_tracklist_delete(tl);
    }
    if (libvlc_media_track_t *sel = libvlc_media_player_get_selected_track(m_mp, libvlc_track_audio)) {
        if (sel->psz_id) current = QString::fromUtf8(sel->psz_id);
        libvlc_media_track_release(sel);
    }
#else
    if (libvlc_track_description_t *td = libvlc_audio_get_track_description(m_mp)) {
        for (libvlc_track_description_t *p = td; p; p = p->p_next) {
            if (p->i_id < 0) continue;   // skip the "Disable" pseudo-track
            QVariantMap m;
            m.insert("id", QString::number(p->i_id));
            m.insert("name", QString::fromUtf8(p->psz_name ? p->psz_name : ""));
            list.append(m);
        }
        libvlc_track_description_list_release(td);
    }
    if (const int cur = libvlc_audio_get_track(m_mp); cur >= 0) current = QString::number(cur);
#endif
    if (list != m_audioTracks) { m_audioTracks = list; emit audioTracksChanged(); UmpDebug::mark(trackSummary("audio", list)); }
    // Re-apply a selection preserved across reload() (RTX toggle) once its track appears in the new list.
    if (!m_pendingAudio.isEmpty()) {
        for (const QVariant &v : list)
            if (v.toMap().value("id").toString() == m_pendingAudio) {
                const QString id = m_pendingAudio; m_pendingAudio.clear();
                setAudioTrack(id);
                return;
            }
    }
    // …and the dub the user had picked under ExoPlayer before it fell back to libVLC (by name: the
    // two engines number tracks differently, and names are what QML restores by anyway).
    if (!m_pendingAudioName.isEmpty() && !list.isEmpty()) {
        const QString want = m_pendingAudioName;
        m_pendingAudioName.clear();
        for (const QVariant &v : list)
            if (v.toMap().value("name").toString() == want) {
                setAudioTrack(v.toMap().value("id").toString());
                return;
            }
    }
    // Only adopt libVLC's reported selection until the user makes an explicit choice — then it's pinned.
    if (!m_audioUserSel && current != m_audioTrack) { m_audioTrack = current; emit audioTrackChanged(); }
}

void VlcVideoItem::setAudioTrack(const QString &id)
{
    UmpDebug::mark(QStringLiteral("setAudioTrack ") + id);   // proves the remote's OK reached C++
    m_audioUserSel = true;   // pin the user's choice; refreshAudioTracks() won't revert it
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        ExoEngine::selectAudio(id);
        if (m_audioTrack != id) { m_audioTrack = id; emit audioTrackChanged(); }
        return;
    }
#endif
#if UMP_VLC4
    umpSelectTrackById(m_mp, libvlc_track_audio, id);
#else
    if (m_mp)
        libvlc_audio_set_track(m_mp, id.toInt());
#endif
    if (m_audioTrack != id) { m_audioTrack = id; emit audioTrackChanged(); }
}

// Enumerate the current media's embedded subtitle (SPU) tracks + the active one. Same polled
// approach as audio (libVLC exposes them only after parsing); emits only on actual change.
void VlcVideoItem::refreshSubtitleTracks()
{
    if (!m_mp) return;
    QVariantList list;
    QString current;
#if UMP_VLC4
    if (libvlc_media_tracklist_t *tl = libvlc_media_player_get_tracklist(m_mp, libvlc_track_text, false)) {
        const size_t n = libvlc_media_tracklist_count(tl);
        for (size_t i = 0; i < n; ++i) {
            const libvlc_media_track_t *t = libvlc_media_tracklist_at(tl, i);
            if (!t || !t->psz_id) continue;
            const char *nm = t->psz_description ? t->psz_description
                             : (t->psz_language ? t->psz_language : t->psz_id);
            QVariantMap m;
            m.insert("id", QString::fromUtf8(t->psz_id));
            m.insert("name", QString::fromUtf8(nm));
            list.append(m);
        }
        libvlc_media_tracklist_delete(tl);
    }
    if (libvlc_media_track_t *sel = libvlc_media_player_get_selected_track(m_mp, libvlc_track_text)) {
        if (sel->psz_id) current = QString::fromUtf8(sel->psz_id);
        libvlc_media_track_release(sel);
    }
#else
    if (libvlc_track_description_t *td = libvlc_video_get_spu_description(m_mp)) {
        for (libvlc_track_description_t *p = td; p; p = p->p_next) {
            if (p->i_id < 0) continue;   // skip the "Disable" pseudo-track
            QVariantMap m;
            m.insert("id", QString::number(p->i_id));
            m.insert("name", QString::fromUtf8(p->psz_name ? p->psz_name : ""));
            list.append(m);
        }
        libvlc_track_description_list_release(td);
    }
    if (const int cur = libvlc_video_get_spu(m_mp); cur > 0) current = QString::number(cur);
#endif
    if (list != m_subtitleTracks) { m_subtitleTracks = list; emit subtitleTracksChanged(); UmpDebug::mark(trackSummary("spu", list)); }
    if (!m_pendingSub.isEmpty()) {
        for (const QVariant &v : list)
            if (v.toMap().value("id").toString() == m_pendingSub) {
                const QString id = m_pendingSub; m_pendingSub.clear();
                setSubtitleTrack(id);
                return;
            }
    }
    if (!m_pendingSubName.isEmpty() && !list.isEmpty()) {   // see refreshAudioTracks
        const QString want = m_pendingSubName;
        m_pendingSubName.clear();
        if (want == QStringLiteral("\x01off")) { setSubtitleTrack(QString()); return; }
        for (const QVariant &v : list)
            if (v.toMap().value("name").toString() == want) {
                setSubtitleTrack(v.toMap().value("id").toString());
                return;
            }
    }
    if (!m_subUserSel && current != m_subtitleTrack) { m_subtitleTrack = current; emit subtitleTrackChanged(); }
}

void VlcVideoItem::setSubtitleTrack(const QString &id)
{
    UmpDebug::mark(QStringLiteral("setSubtitleTrack ") + (id.isEmpty() ? QStringLiteral("(off)") : id));
    m_subUserSel = true;   // pin the user's choice; refreshSubtitleTracks() won't revert it
#if defined(Q_OS_ANDROID)
    if (exoActive()) {
        ExoEngine::selectSubtitle(id);
        // Off means off NOW — not when the next cue event makes it round the exo thread.
        if (id.isEmpty() && !m_subtitleText.isEmpty()) { m_subtitleText.clear(); emit subtitleTextChanged(); }
        if (m_subtitleTrack != id) { m_subtitleTrack = id; emit subtitleTrackChanged(); }
        return;
    }
#endif
#if UMP_VLC4
    if (m_mp) {
        if (id.isEmpty())
            libvlc_media_player_unselect_track_type(m_mp, libvlc_track_text);
        else
            umpSelectTrackById(m_mp, libvlc_track_text, id);
    }
#else
    if (m_mp)
        libvlc_video_set_spu(m_mp, id.isEmpty() ? -1 : id.toInt());   // -1 = subtitles off
#endif
    if (m_subtitleTrack != id) { m_subtitleTrack = id; emit subtitleTrackChanged(); }
}

void VlcVideoItem::setHttpUserAgent(const QString &ua)
{
    if (m_httpUserAgent == ua) return;
    m_httpUserAgent = ua;
    emit httpUserAgentChanged();
}
void VlcVideoItem::setSourceHints(const QVariantMap &h)
{
    if (m_sourceHints == h) return;
    m_sourceHints = h;
    emit sourceHintsChanged();
}
void VlcVideoItem::setHttpReferrer(const QString &ref)
{
    if (m_httpReferrer == ref) return;
    m_httpReferrer = ref;
    emit httpReferrerChanged();
}

void VlcVideoItem::setSource(const QString &s)
{
    if (m_source == s) return;
    m_source = s;
    m_pendingAudio.clear();   // genuine media change → don't carry a reload's pending selection over
    m_pendingSub.clear();
#if defined(Q_OS_ANDROID)
    m_pendingAudioName.clear();   // …nor a fallback's
    m_pendingSubName.clear();
    m_pendingFallbackSeekMs = 0;
    m_vlcForNextPlay = false;
    m_vlcRestart = false;
#endif
    emit sourceChanged();
}
void VlcVideoItem::setAudioSlave(const QString &s)
{
    if (m_audioSlave == s) return;
    m_audioSlave = s;
    emit audioSlaveChanged();
}
void VlcVideoItem::setAudioDelayMs(int ms)
{
    ms = qBound(-1000, ms, 1000);
    if (m_mp)
        libvlc_audio_set_delay(m_mp, static_cast<libvlc_time_t>(ms) * 1000);
#if defined(Q_OS_ANDROID)
    if (exoActive())
        ExoEngine::setAudioDelayMs(ms);   // same sign as libVLC: positive = audio later
#endif
    if (m_audioDelayMs != ms) {
        m_audioDelayMs = ms;
        emit audioDelayMsChanged();
    }
}
void VlcVideoItem::setStatus(const QString &s)
{
    if (m_status == s) return;
    m_status = s;
    emit statusChanged();
}
void VlcVideoItem::setPlaying(bool p)
{
    if (m_playing == p) return;
    m_playing = p;
#if defined(Q_OS_ANDROID)
    // Every route back into playback passes through here — the OK button, a media key, a resume
    // after a permanent focus loss that made Java drop our request. acquireAudioFocus() is
    // idempotent, and this is the only single point that covers all of them; without it the film
    // could come back playing while another app owns the audio, which is exactly what focus exists
    // to prevent.
    if (p) acquireAudioFocus();
    sessionSync(true);   // the system's now-playing state must flip with ours, not a second later
#endif
    emit playingChanged();
}

// ---- engine layer ---------------------------------------------------------------------------------

QString VlcVideoItem::engineName() const
{
    return exoActive() ? QStringLiteral("exo") : QStringLiteral("vlc");
}

QRectF VlcVideoItem::videoRect() const
{
    const QRectF br = boundingRect();
#if defined(Q_OS_ANDROID)
    // Mirrors syncSurfaceGeometry's fit rectangle, in item coordinates. Fill and stretch cover the
    // whole item, and libVLC draws its own subtitles, so everything else is simply the item.
    if (exoActive() && m_fitMode == 0 && m_exoVideoW > 0 && m_exoVideoH > 0
        && br.width() > 0 && br.height() > 0) {
        const double ar = double(m_exoVideoW) * (m_exoPar > 0.0 ? m_exoPar : 1.0) / m_exoVideoH;
        const double h = std::min(br.width() / ar, br.height());
        const double w = h * ar;
        return QRectF(br.x() + (br.width() - w) / 2.0, br.y() + (br.height() - h) / 2.0, w, h);
    }
#endif
    return br;
}

QString VlcVideoItem::resolvedEngineName()
{
    // "auto" and "exo" alike need hwDecode: ExoPlayer's only output is the TV video plane (the
    // SurfaceView under the translucent window). The rule itself lives in EngineChoice.h.
    return EngineChoice::configured();
}

#if defined(Q_OS_ANDROID)
// Declare the content frame rate to the display once per media; poll() reads the panel back via
// verifyFrameRateTick(). Shared by both engines — the log lines are the ones the grep recipes know.
void VlcVideoItem::declareFrameRate(double fps, bool upFront)
{
    if (!m_vout.isValid())
        return;
    m_declaredFps = fps;
    m_panelHzBefore = m_vout.callMethod<jfloat>("getRefreshRate", "()F");
    m_vout.callMethod<void>("setContentFrameRate", "(F)V", jfloat(fps));
    QJniEnvironment().checkAndClearExceptions();
    m_fpsVerifyTick = 0;
    UmpDebug::note((upFront ? QStringLiteral("display frame rate declared up front: %1 fps (panel %2 Hz)")
                            : QStringLiteral("display frame rate declared: %1 fps (panel %2 Hz)"))
                       .arg(fps, 0, 'f', 3).arg(double(m_panelHzBefore), 0, 'f', 1));
}

// Did the panel actually take it? Declaring a rate is a REQUEST: the platform switches the display
// only if it has a matching mode AND the TV's own content-frame-rate matching is on. Reading the
// rate back turns that into a log line instead of something only the person in front of the TV can
// tell — and if it did NOT switch, the remaining judder is 3-2 pulldown that no app-side change can
// fix, so the answer is in the television's settings, not in this code.
void VlcVideoItem::verifyFrameRateTick()
{
    if (!(m_fpsVerifyTick >= 0 && m_surfaceMode && m_vout.isValid() && ++m_fpsVerifyTick >= 16))
        return;
    m_fpsVerifyTick = -1;
    const float hz = m_vout.callMethod<jfloat>("getRefreshRate", "()F");
    QJniEnvironment().checkAndClearExceptions();
    const bool switched = hz > 0.0f && std::abs(hz - m_panelHzBefore) > 0.5f;
    // "Divides evenly" is the property that matters, not equality: 24p on a 120 Hz panel is 5:5,
    // perfectly smooth, while 23.976 on 60 Hz is the 3-2 cadence that reads as judder.
    const double ratio = hz > 0.0f && m_declaredFps > 0.0 ? double(hz) / m_declaredFps : 0.0;
    const bool even = ratio > 0.0 && std::abs(ratio - std::round(ratio)) < 0.02;
    UmpDebug::note(QStringLiteral("panel %1 %2 Hz for %3 fps content — %4")
                       .arg(switched ? QStringLiteral("switched to") : QStringLiteral("stayed at"))
                       .arg(double(hz), 0, 'f', 1).arg(m_declaredFps, 0, 'f', 3)
                       .arg(even ? QStringLiteral("even cadence, no pulldown judder")
                                 : QStringLiteral("UNEVEN — 3:2 pulldown judder is expected")));
    // …and WHY. The Java side now also asks for a specific display mode (preferredDisplayModeId,
    // what the dedicated players' "adjust refresh rate" does) instead of only hinting the rate.
    // Its report lists every mode the panel advertises and what was chosen — the one piece of
    // evidence that separates "this TV has no 24/48/120 Hz mode, so the judder is unfixable
    // anywhere" from "it has one and something on our side did not take it".
    const QString modes = m_vout.callObjectMethod("getModeReport", "()Ljava/lang/String;").toString();
    QJniEnvironment().checkAndClearExceptions();
    if (!modes.isEmpty())
        UmpDebug::note(modes);
}

int VlcVideoItem::chooseEngine(QString *why)
{
    QString reason;
    int engine = EngineVlc;
    const bool fallbackPlay = m_vlcForNextPlay;
    m_vlcForNextPlay = false;
    const bool restart = m_vlcRestart;
    m_vlcRestart = false;
    // The per-media vetoes first, then EngineChoice::effective() — settings, hwDecode, an opaque
    // window (main.cpp makes it translucent only when hwDecode was on at startup), an APK without
    // the Java engine — which is exactly what Streams sent the gateway as `&player=`.
    if (fallbackPlay)
        reason = QStringLiteral("fallback after ExoPlayer failed");
    else if (restart)
        reason = QStringLiteral("libVLC restart of the same media (pin / plane claim)");
    else if (!m_source.isEmpty() && umpExoFailed().contains(m_source))
        reason = QStringLiteral("ExoPlayer already failed on this media");
    else if (EngineChoice::effective(&reason) == QLatin1String("exo"))
        engine = EngineExo;
    if (why) *why = reason;
    UmpDebug::note(engine == EngineExo ? QStringLiteral("engine: exo")
                                       : QStringLiteral("engine: vlc (%1)").arg(reason));
    return engine;
}

// libVLC completely off the plane: stop (synchronous in libVLC 3 — its decoder and vout, i.e. its
// connection to the Surface, are gone when this returns) and release the media player, so nothing of
// it can reconnect while ExoPlayer renders. The libVLC INSTANCE stays; ensurePlayer() builds a new
// media player if libVLC gets a later media.
void VlcVideoItem::releaseVlcForExo()
{
    // A player on the plane is normally gone by now: play() retired it and waited for the reaper
    // before calling playExo(). What is left here is the texture path's vmem player (see m_mpVmem).
    if (m_mp) {
        m_poll.stop();
        QElapsedTimer stopClock;
        stopClock.start();
        umpStop(m_mp);
        libvlc_video_set_callbacks(m_mp, nullptr, nullptr, nullptr, nullptr);
        libvlc_media_player_release(m_mp);
        m_mp = nullptr;
        UmpDebug::note(QStringLiteral("teardown: vlc stop %1 ms (GUI thread)").arg(stopClock.elapsed()));
    }
    m_awindow = QJniObject();   // only now that the player which stored it is gone (header note)
    m_surfaceRetry = false;
    m_legacyAviActive = false;
    m_pendingPinSeekMs = 0;
}

bool VlcVideoItem::playExo(qint64 startMs)
{
    // releaseVlcForExo() waits until the plane checks below have passed: a `false` here means libVLC
    // plays this media after all, and it must still have its player and its pending pin seek.
    // The plane: the shared layer, unparked and with any libVLC-era pin dropped. ExoPlayer attaches
    // to the Surface on its own thread whenever it exists — no GUI-thread wait like libVLC's.
    QJniObject activity = QNativeInterface::QAndroidApplication::context();
    if (!activity.isValid()) {
        UmpDebug::note(QStringLiteral("engine: exo cannot claim the video plane (no activity) -> vlc"));
        return false;
    }
    QJniObject vout = umpSharedVout();
    if (!vout.isValid()) {
        vout = QJniObject("org/umediaplus/UmpVout", "(Landroid/app/Activity;)V", activity.object());
        QJniEnvironment().checkAndClearExceptions();
        if (!vout.isValid()) {
            UmpDebug::note(QStringLiteral("engine: exo cannot claim the video plane (UmpVout ctor failed) -> vlc"));
            return false;
        }
        vout.callMethod<void>("attach", "()V");
        QJniEnvironment().checkAndClearExceptions();
        umpSharedVout() = vout;
    }
    const QJniObject view = vout.callObjectMethod("getVideoView", "()Landroid/view/SurfaceView;");
    QJniEnvironment().checkAndClearExceptions();
    if (!view.isValid()) {
        UmpDebug::note(QStringLiteral("engine: exo cannot claim the video plane (no video view) -> vlc"));
        return false;
    }
    releaseVlcForExo();   // strictly before releaseForExo: the player must be gone before its AWindow
    vout.callMethod<void>("releaseForExo", "()V");   // libVLC's AWindow lets go of the views
    vout.callMethod<void>("unpark", "()V");
    vout.callMethod<void>("clearFixedSize", "()V");  // MediaCodec sizes its own buffers
    QJniEnvironment().checkAndClearExceptions();
    m_vout = vout;
    umpPlaneOwner() = this;
    m_fixedW = m_fixedH = 0;
    m_pinnedFor.clear();

    const bool switched = !exoActive();
    m_engine = EngineExo;
    if (!m_surfaceMode) { m_surfaceMode = true; emit surfaceActiveChanged(); }
    if (switched) emit engineChanged();
    ExoEngine::setEventSink(this, [this](int mask) { onExoEvents(mask); });
    ExoEngine::setVideoView(view);

    // ---- per-media state (the same resets libVLC's play() does, plus ExoPlayer's own) ----
    UmpDebug::mark(QStringLiteral("play host=") + QUrl(m_source).host());   // session delimiter
    if (!m_audioTracks.isEmpty()) { m_audioTracks.clear(); emit audioTracksChanged(); }
    if (!m_audioTrack.isEmpty()) { m_audioTrack.clear(); emit audioTrackChanged(); }
    if (!m_subtitleTracks.isEmpty()) { m_subtitleTracks.clear(); emit subtitleTracksChanged(); }
    if (!m_subtitleTrack.isEmpty()) { m_subtitleTrack.clear(); emit subtitleTrackChanged(); }
    if (!m_subtitleText.isEmpty()) { m_subtitleText.clear(); emit subtitleTextChanged(); }
    m_audioUserSel = false;
    m_subUserSel = false;
    if (m_chapterCount != 0) { m_chapterCount = 0; emit chaptersChanged(); }          // no chapter API
    if (m_currentChapter != -1) { m_currentChapter = -1; emit currentChapterChanged(); }
    // The previous media's numbers must not be read as this one's: a stale positive duration would
    // fire QML's resume/applySavedPrefs against an empty track list.
    if (m_positionMs != 0) { m_positionMs = 0; emit positionMsChanged(); }
    if (m_durationMs != 0) { m_durationMs = 0; emit durationMsChanged(); }
    if (m_loadErrorCount != 0) { m_loadErrorCount = 0; emit loadErrorCountChanged(); }
    setStatus(QStringLiteral("buffering"));
    if (m_bufferingPercent != 0) { m_bufferingPercent = 0; emit bufferingPercentChanged(); }
    m_exoFresh = false;
    m_exoOpenClock.start();
    m_exoCmdClock.start();
    m_exoWantPlay = true;
    m_exoTracksVer = -1;
    m_exoTracksSeen = false;
    m_exoHasVideo = false;
    m_exoCueVer = -1;
    m_exoVideoW = m_exoVideoH = 0;
    m_exoPar = 1.0;
    m_exoFirstFrame = false;
    m_exoNoFrameMs = 0;
    m_exoBlindPlayMs = 0;
    m_exoLastSeekMs = int(startMs);
    m_exoTick = 0;
    m_exoDecoderLogged.clear();
    m_exoRenderedPrev = m_exoLostPrev = m_exoQueuedPrev = m_exoBytesPrev = 0;
    m_planeStatsTick = 0;
    m_planeStatsClock.start();
    m_declaredFps = 0.0;
    m_fpsVerifyTick = -1;

    QJsonObject opt;
    opt.insert(QStringLiteral("normalize"), m_audioNormalize);
    const bool passthrough = QSettings().value(QStringLiteral("audioPassthrough"), false).toBool();
    opt.insert(QStringLiteral("passthrough"), passthrough);
    opt.insert(QStringLiteral("rate"), double(m_playbackRate));
    opt.insert(QStringLiteral("audioDelayMs"), m_audioDelayMs);
    opt.insert(QStringLiteral("volume"), m_volume);
    opt.insert(QStringLiteral("scalingMode"), m_fitMode);
    opt.insert(QStringLiteral("hints"), QJsonObject::fromVariantMap(m_sourceHints));
    opt.insert(QStringLiteral("debug"), UmpDebug::state().enabled);
    opt.insert(QStringLiteral("startOnKeyframe"), m_startOnKeyframe);
    // The separate sound of a picture-only file (a YouTube clip's 1080p): ExoPlayer plays the two merged,
    // as libVLC plays m_audioSlave as a slave.
    if (!m_audioSlave.isEmpty())
        opt.insert(QStringLiteral("audioUrl"), m_audioSlave);
    // Test hook (env or ump_launch.env): keys merged over the ones above, e.g.
    // UMP_EXO_OPTIONS={"mpeg4SoftwareAsp":true} lets the emulator's Simple-Profile MPEG-4 decoder try
    // a B-frame XviD (the only way to see the extractor's display-order PTS on a screen without the
    // TV's hardware decoder).
    const QByteArray extraOpts = qgetenv("UMP_EXO_OPTIONS");
    if (!extraOpts.isEmpty()) {
        const QJsonObject x = QJsonDocument::fromJson(extraOpts).object();
        for (auto it = x.begin(); it != x.end(); ++it)
            opt.insert(it.key(), it.value());
    }
    if (passthrough)
        UmpDebug::note(QStringLiteral("audio: passthrough (spdif) requested"));

    // Focus (and with it the transport keys) BEFORE the first sample, exactly as for libVLC.
    m_lastTransportMs = QDateTime::currentMSecsSinceEpoch();
    m_pausedByFocus = false;
    m_pausedByBackground = false;
    acquireAudioFocus();

    ExoEngine::open(m_source, m_httpUserAgent, m_httpReferrer, m_subtitleSlaves, startMs,
                    QString::fromUtf8(QJsonDocument(opt).toJson(QJsonDocument::Compact)));
    UmpDebug::mark(QStringLiteral("exo-open"));
    // The gateway's probe already carries the rate for a legacy .avi: declare it before the codec
    // exists, as libVLC's path does (poll() covers everything else once ExoPlayer knows it).
    const double hintFps = m_sourceHints.value(QStringLiteral("fps")).toDouble();
    if (hintFps > 1.0 && hintFps < 480.0)
        declareFrameRate(hintFps, true);
    m_lastSurfaceGeom = QRect();
    syncSurfaceGeometry();
    emit videoRectChanged();
    m_poll.start();
    return true;
}

// ExoPlayer off the plane, so libVLC can connect to the Surface: stop, clear its video output (posted
// to its own thread, which blocks there until the codec has let go; libVLC's claim of the plane is
// queued behind it on the Java side, UmpVout.claimForVlc), and hand the layer back parked.
void VlcVideoItem::exoDeactivate()
{
    if (!exoActive())
        return;
    ExoEngine::stop();
    ExoEngine::setVideoView(QJniObject());
    m_engine = EngineVlc;
    emit engineChanged();
    if (!m_subtitleText.isEmpty()) { m_subtitleText.clear(); emit subtitleTextChanged(); }
    m_exoVideoW = m_exoVideoH = 0;
    m_exoPar = 1.0;
    if (m_vout.isValid()) {
        m_vout.callMethod<void>("park", "()V");   // attachAndroidSurface() unparks it for libVLC
        QJniEnvironment().checkAndClearExceptions();
    }
    m_vout = QJniObject();
    if (m_surfaceMode) { m_surfaceMode = false; emit surfaceActiveChanged(); }
}

// «Playing for 4 s without a video frame», the first time for this media in this run: ExoPlayer once
// more, where it stands, instead of libVLC for the rest of the run. 02.11.2026 18:53:54 an episode
// opened 0.8 s after the 4K screensaver closed («video view attached (surface pending)»), the hardware
// MPEG-4 decoder gave no frame in 4 s, and the .avi was pinned to libVLC — software XviD, 21-23 fps
// and UI stalls for that episode and the three opens after it — while the same file opened on
// ExoPlayer in 1.1 s after a restart (21:20). Also 30.10 17:42 and 01.11 11:05, both right after the
// screensaver: the decoder / plane hand-over, not the file. A second blind start of the same media IS
// about the file (a decoder that takes the track and never emits) and falls back and pins as before.
// The reopen is the mid-stream recovery's (exoHandleError): same engine, same picks, the pause kept.
bool VlcVideoItem::exoRetryBlind()
{
    QStringList &tried = umpExoBlindRetried();
    if (m_source.isEmpty() || tried.contains(m_source))
        return false;
    tried.append(m_source);
    if (tried.size() > 64) tried.removeFirst();
    const int at = m_positionMs > 3000 ? m_positionMs : (m_exoLastSeekMs > 3000 ? m_exoLastSeekMs : 0);
    exoDrainLog();
    UmpDebug::note(QStringLiteral("ENG retry: no video frame 4 s into playing - ExoPlayer again at %1 ms "
                                  "(once per media)").arg(at));
    m_pendingAudio = m_audioUserSel ? m_audioTrack : QString();
    m_pendingSub = m_subUserSel ? (m_subtitleTrack.isEmpty() ? QStringLiteral("\x01off") : m_subtitleTrack)
                                : QString();
    m_exoFresh = false;
    m_exoOpenClock.restart();
    m_exoNoFrameMs = m_exoBlindPlayMs = 0;   // no second verdict before the reopen has run
    QMetaObject::invokeMethod(this, [this, at, src = m_source] {
        if (!exoActive() || m_source != src)
            return;
        const bool wantPlay = m_exoWantPlay;
        const bool byFocus = m_pausedByFocus;
        const bool byBackground = m_pausedByBackground;
        if (playExo(at) && !wantPlay) {
            setPausedInternal(true);
            m_pausedByFocus = byFocus;
            m_pausedByBackground = byBackground;
        }
    }, Qt::QueuedConnection);
    return true;
}

// ExoPlayer could not show this media (error, or no picture) before its first frame: hand the SAME
// media to libVLC at the same position, and keep libVLC for it (umpExoFailed) — a retry of the
// same URL must not walk into the same wall. Status stays "buffering" throughout: the error overlay
// is for when libVLC fails too.
void VlcVideoItem::exoFallbackToVlc(const QString &reason)
{
    if (!exoActive())
        return;
    exoDrainLog();   // ExoPlayer's own account of the failure goes out first
    // Pin the source to libVLC for the rest of the run only when the failure is about the FILE in
    // this engine (no decoder, unparseable, no picture). A network failure (ERROR_CODE_IO_*: a 403/404
    // from the CDN, an unreachable host) says nothing about the file: libVLC gets this one attempt,
    // but the retry button — usually after the network is back — goes to ExoPlayer again. Pinning it
    // cost the whole episode ExoPlayer's not-coded-VOP fix until the app was restarted (emulator,
    // injected 404 mid-stream, 23.09).
    const bool networkFailure = reason.startsWith(QStringLiteral("ERROR_CODE_IO_"));
    UmpDebug::note(QStringLiteral("engine fallback exo->vlc%1: ")
                       .arg(networkFailure ? QStringLiteral(" (network - not pinned)") : QString()) + reason);
    QStringList &failed = umpExoFailed();
    if (!networkFailure && !failed.contains(m_source)) {
        failed.append(m_source);
        if (failed.size() > 64) failed.removeFirst();
    }
    m_vlcForNextPlay = true;
    const int at = m_positionMs > 3000 ? m_positionMs : (m_exoLastSeekMs > 3000 ? m_exoLastSeekMs : 0);
    // Picks the user (or QML's saved-prefs restore) already made carry over by NAME.
    m_pendingAudio.clear();
    m_pendingSub.clear();
    const auto nameOf = [](const QVariantList &list, const QString &id) {
        for (const QVariant &v : list)
            if (v.toMap().value("id").toString() == id) return v.toMap().value("name").toString();
        return QString();
    };
    if (m_audioUserSel && !m_audioTrack.isEmpty())
        m_pendingAudioName = nameOf(m_audioTracks, m_audioTrack);
    if (m_subUserSel)
        m_pendingSubName = m_subtitleTrack.isEmpty() ? QStringLiteral("\x01off")
                                                     : nameOf(m_subtitleTracks, m_subtitleTrack);
    exoDeactivate();
    m_pendingFallbackSeekMs = at;
    m_fallbackClock.start();
    m_fallbackTimer.start();   // -> play() once ExoPlayer has let go of the Surface
}

void VlcVideoItem::onExoEvents(int mask)
{
    Q_UNUSED(mask)   // every kind is answered by re-reading the snapshot; the mask only coalesces
    if (exoActive())
        exoRefresh();
}

// Snapshot -> properties. Runs on every event burst and every poll tick; every setter below only
// emits on an actual change, so running it often costs a few JNI reads and nothing else.
void VlcVideoItem::exoRefresh()
{
    const int st = ExoEngine::state();
    // open() is posted to ExoPlayer's thread, so for a moment the snapshot can still describe the
    // PREVIOUS media — an "ended" read then would fire auto-next again, an "error" a false fallback,
    // a duration the resume seek. Nothing is taken from it until ExoPlayer has visibly started on
    // this one (any non-terminal state), or — should the whole open have failed between two reads —
    // until 3 s have passed.
    if (!m_exoFresh) {
        if (st == ExoEngine::StBuffering || st == ExoEngine::StPlaying || st == ExoEngine::StPaused)
            m_exoFresh = true;
        else if (m_exoOpenClock.elapsed() > 3000 && (st == ExoEngine::StEnded || st == ExoEngine::StError))
            m_exoFresh = true;
        else
            return;
    }
    exoSyncTracks();   // BEFORE the duration: see the hold below
    const qint64 posL = ExoEngine::positionMs();
    const qint64 durL = ExoEngine::durationMs();
    // C.TIME_UNSET is Long.MIN_VALUE + 1: cast to int it would read as a 1 ms duration.
    const int pos = (posL > 0 && posL < 0x7fffffffLL) ? int(posL) : 0;
    int dur = (durL > 0 && durL < 0x7fffffffLL) ? int(durL) : 0;
    // QML restores the per-show dub and the subtitle (applySavedPrefs), BY NAME, from the track lists
    // as they are at the first positive duration — libVLC happened to enumerate tracks a tick earlier
    // (player-contract 0.4). Hold that first duration back until the lists are in (3 s at most).
    if (dur > 0 && m_durationMs <= 0 && !m_exoTracksSeen && m_exoOpenClock.elapsed() < 3000)
        dur = m_durationMs;
    if (pos != m_positionMs) { m_positionMs = pos; emit positionMsChanged(); }
    if (dur != m_durationMs) { m_durationMs = dur; emit durationMsChanged(); }
    exoApplyState(st);
    if (!exoActive())
        return;   // the state just handed this media to libVLC
    exoSyncCue();
    exoSyncVideoSize();
    // An audio-only stream has no frame to render: its sound actually running plays that part.
    const bool firstSound = m_audioOnly && m_status == QStringLiteral("playing") && m_positionMs > 0;
    if (!m_exoFirstFrame && (ExoEngine::hasRenderedFirstFrame() || firstSound)) {
        m_exoFirstFrame = true;
        if (!m_outputSeen.exchange(true)) emit firstOutput();
        if (ExoEngine::hasRenderedFirstFrame()) presentation(false);
        UmpDebug::mark(ExoEngine::hasRenderedFirstFrame() ? QStringLiteral("first-frame") : QStringLiteral("first-sound"));
        exoLogDecoder(ExoEngine::statsJson());   // the codec that produced it is known by now
    }
}

void VlcVideoItem::exoApplyState(int st)
{
    switch (st) {
    case ExoEngine::StBuffering: {
        // libVLC semantics: status says buffering, `playing` is left alone (a mid-stream refill must
        // not flash the chrome or save progress as a pause), and the HUD shows while < 100.
        setStatus(QStringLiteral("buffering"));
        const int b = qBound(0, ExoEngine::bufferedPercent(), 99);
        if (b != m_bufferingPercent) { m_bufferingPercent = b; emit bufferingPercentChanged(); }
        break;
    }
    case ExoEngine::StPlaying:
        setStatus(QStringLiteral("playing"));
        setPlaying(true);
        if (m_bufferingPercent != 100) { m_bufferingPercent = 100; emit bufferingPercentChanged(); }
        // Resumed by something that is not us (the intent only follows the snapshot once our own
        // last request is long done with).
        if (!m_exoWantPlay && m_exoCmdClock.elapsed() > 1500) m_exoWantPlay = true;
        break;
    case ExoEngine::StPaused:
        setStatus(QStringLiteral("paused"));
        setPlaying(false);
        if (m_exoWantPlay && m_exoCmdClock.elapsed() > 1500) m_exoWantPlay = false;
        break;
    case ExoEngine::StEnded:
        setStatus(QStringLiteral("ended"));
        setPlaying(false);
        break;
    case ExoEngine::StError:
        exoHandleError();
        break;
    default:   // idle: after stop(), nothing to report
        break;
    }
}

void VlcVideoItem::exoHandleError()
{
    if (m_status == QStringLiteral("error"))
        return;   // already reported; the snapshot stays in error until the next open
    const QString reason = ExoEngine::errorString();
    // ExoPlayer's own "before the first frame" counts VIDEO frames, which a song never has: for audio
    // only, "before" means before the first sound.
    const bool beforeFirstFrame = m_audioOnly ? !m_exoFirstFrame
                                              : (ExoEngine::isErrorBeforeFirstFrame()
                                                 || (!m_exoFirstFrame && !ExoEngine::hasRenderedFirstFrame()));
    if (beforeFirstFrame) {
        exoFallbackToVlc(reason.isEmpty() ? QStringLiteral("error before the first frame") : reason);
        return;
    }
    // Mid-stream: ExoPlayer showed this media, so it is not the file. What is left is transient —
    // the decoder dying under a long standby (whats-missing #7: MediaCodec "configure failed" after
    // resume), a CDN connection that its own retries gave up on. One reopen at the same spot, same
    // engine, same picks; a second failure on the same media is shown to the user.
    if (m_source != m_exoRecoverFor) { m_exoRecoverFor = m_source; m_exoRecoveries = 0; }
    if (m_exoRecoveries < 1) {
        ++m_exoRecoveries;
        const int at = m_positionMs;
        exoDrainLog();
        UmpDebug::note(QStringLiteral("ENG recover: reopening at %1 ms after: %2").arg(at).arg(reason));
        m_pendingAudio = m_audioUserSel ? m_audioTrack : QString();
        m_pendingSub = m_subUserSel ? (m_subtitleTrack.isEmpty() ? QStringLiteral("\x01off") : m_subtitleTrack)
                                    : QString();
        // Until the reopen runs, the snapshot still says "error": close the freshness gate (and
        // restart its 3 s clock) so the next tick does not read it as a second failure.
        m_exoFresh = false;
        m_exoOpenClock.restart();
        QMetaObject::invokeMethod(this, [this, at] {
            if (!exoActive())
                return;
            // The reopen restores the SPOT, and must restore the pause too: the typical case is a
            // film left paused through a standby, whose decoder then fails on the new Surface — it
            // used to come back playing, with sound, by itself. playExo() opens with playWhenReady
            // and forgets who paused; the pause is posted to ExoPlayer's thread right behind the
            // open, so it lands while the media is still preparing (no sound ever starts; the paused
            // frame shows), and the resume debts to focus / foregrounding are handed back.
            const bool wantPlay = m_exoWantPlay;
            const bool byFocus = m_pausedByFocus;
            const bool byBackground = m_pausedByBackground;
            if (playExo(at) && !wantPlay) {
                setPausedInternal(true);
                m_pausedByFocus = byFocus;
                m_pausedByBackground = byBackground;
            }
        }, Qt::QueuedConnection);
        return;
    }
    UmpDebug::note(QStringLiteral("ENG ERR: giving up on this media: ") + reason);
    setStatus(QStringLiteral("error"));
    setPlaying(false);
}

void VlcVideoItem::exoSyncTracks()
{
    const int ver = ExoEngine::tracksVersion();
    if (ver == m_exoTracksVer)
        return;
    m_exoTracksVer = ver;
    const QJsonObject o = QJsonDocument::fromJson(ExoEngine::tracksJson().toUtf8()).object();
    QStringList unsupported;
    // [{id, name}] exactly as libVLC's lists are shaped; the Java side already names tracks the
    // libVLC 3 way ("<title> - [<Language>]" / "Track N"), which is what watch history and the
    // per-show dub keep by. "Track N" (N = 1-based index in the type) is the backstop for a blank.
    const auto parse = [&unsupported](const char *kind, const QJsonArray &arr, QString *selected) {
        QVariantList list;
        int n = 0;
        for (const QJsonValue &v : arr) {
            const QJsonObject t = v.toObject();
            ++n;
            const QString id = t.value(QStringLiteral("id")).toString();
            if (id.isEmpty())
                continue;
            QString name = t.value(QStringLiteral("name")).toString();
            if (name.isEmpty())
                name = QStringLiteral("Track %1").arg(n);
            QVariantMap m;
            m.insert("id", id);
            m.insert("name", name);
            list.append(m);
            if (t.value(QStringLiteral("selected")).toBool() && selected->isEmpty())
                *selected = id;
            if (t.contains(QStringLiteral("supported")) && !t.value(QStringLiteral("supported")).toBool())
                unsupported << QStringLiteral("%1 [%2] %3").arg(QLatin1String(kind), id, name);
        }
        return list;
    };
    QString curAudio, curSub;
    const QVariantList audio = parse("audio", o.value(QStringLiteral("audio")).toArray(), &curAudio);
    const QVariantList text = parse("spu", o.value(QStringLiteral("text")).toArray(), &curSub);
    const QJsonArray video = o.value(QStringLiteral("video")).toArray();
    m_exoHasVideo = !video.isEmpty();
    if (!audio.isEmpty() || !video.isEmpty())
        m_exoTracksSeen = true;
    if (audio != m_audioTracks) {
        m_audioTracks = audio;
        emit audioTracksChanged();
        UmpDebug::mark(trackSummary("audio", audio));
        if (!unsupported.isEmpty())
            UmpDebug::note(QStringLiteral("ENG WARN: no decoder on this device for: ") + unsupported.join(QStringLiteral(" · ")));
    }
    if (text != m_subtitleTracks) {
        m_subtitleTracks = text;
        emit subtitleTracksChanged();
        UmpDebug::mark(trackSummary("spu", text));
    }
    // Picks carried across a mid-stream reopen (exoHandleError): same media, same ids.
    if (!m_pendingAudio.isEmpty()) {
        for (const QVariant &v : audio)
            if (v.toMap().value("id").toString() == m_pendingAudio) {
                const QString id = m_pendingAudio;
                m_pendingAudio.clear();
                setAudioTrack(id);
                break;
            }
    }
    if (!m_pendingSub.isEmpty() && !text.isEmpty()) {
        const QString id = m_pendingSub;
        if (id == QStringLiteral("\x01off")) {
            m_pendingSub.clear();
            setSubtitleTrack(QString());
        } else {
            for (const QVariant &v : text)
                if (v.toMap().value("id").toString() == id) {
                    m_pendingSub.clear();
                    setSubtitleTrack(id);
                    break;
                }
        }
    }
    // Adopt ExoPlayer's selection until the user picks — then it is pinned (as for libVLC).
    if (!m_audioUserSel && curAudio != m_audioTrack) { m_audioTrack = curAudio; emit audioTrackChanged(); }
    if (!m_subUserSel && curSub != m_subtitleTrack) { m_subtitleTrack = curSub; emit subtitleTrackChanged(); }
}

void VlcVideoItem::exoSyncCue()
{
    const int ver = ExoEngine::cueVersion();
    if (ver == m_exoCueVer)
        return;
    m_exoCueVer = ver;
    QString text = ExoEngine::cueText();
    if (m_subUserSel && m_subtitleTrack.isEmpty())
        text.clear();   // switched off: a cue already in flight must not flash up
    if (text != m_subtitleText) { m_subtitleText = text; emit subtitleTextChanged(); }
}

void VlcVideoItem::exoSyncVideoSize()
{
    const int w = ExoEngine::videoWidth();
    const int h = ExoEngine::videoHeight();
    double par = double(ExoEngine::pixelWidthHeightRatio());
    if (!(par > 0.01 && par < 100.0))
        par = 1.0;
    if (w == m_exoVideoW && h == m_exoVideoH && std::abs(par - m_exoPar) < 1e-4)
        return;
    m_exoVideoW = w;
    m_exoVideoH = h;
    m_exoPar = par;
    m_lastSurfaceGeom = QRect();
    syncSurfaceGeometry();   // fit mode letterboxes through the view rectangle
    emit videoRectChanged();
}

void VlcVideoItem::exoDrainLog()
{
    const QString lines = ExoEngine::drainLog();
    if (lines.isEmpty())
        return;
    for (const QString &line : lines.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        UmpDebug::note(line);
}

// "decoder: hardware (MediaCodec OMX.amlogic…) · output: TV video plane · engine=exo" — the libVLC
// line with the codec's own name (the grep recipes key on "decoder: " and "output: "). Once per codec:
// a second line means ExoPlayer re-created the decoder (another codec after a failure, a new format).
void VlcVideoItem::exoLogDecoder(const QString &statsJson)
{
    const QJsonObject o = QJsonDocument::fromJson(statsJson.toUtf8()).object();
    const QString vd = o.value(QStringLiteral("videoDecoder")).toString();
    if (vd.isEmpty() || vd == m_exoDecoderLogged)
        return;
    m_exoDecoderLogged = vd;
    const bool hw = o.value(QStringLiteral("hw")).toBool();
    UmpDebug::note(QStringLiteral("decoder: ")
                   + (hw ? QStringLiteral("hardware (MediaCodec %1)").arg(vd)
                         : QStringLiteral("software (%1)").arg(vd))
                   + QStringLiteral(" · output: TV video plane · engine=exo"));
}

// "plane fps F  (lost N/S.Ss, dec N, in K kbit/s, disc 0, total shown N lost N)" — byte-compatible
// with libVLC's line, from ExoPlayer's decoder counters: shown = rendered output buffers, lost =
// dropped + skipped, dec = input buffers queued to the decoder (what it was fed — the side that
// stalls first when the stream starves), in = bytes loaded over the REAL elapsed time.
void VlcVideoItem::exoStatsTick()
{
    const QString js = ExoEngine::statsJson();
    exoLogDecoder(js);
    const QJsonObject o = QJsonDocument::fromJson(js.toUtf8()).object();
    const qint64 rendered = o.value(QStringLiteral("rendered")).toInteger();
    const qint64 lost = exoLostFrames(o);
    const qint64 queued = o.value(QStringLiteral("queuedInput")).toInteger();
    const qint64 bytes = o.value(QStringLiteral("bytesLoaded")).toInteger(-1);
    if (!m_playing || m_planeStatsRebase) {
        m_planeStatsRebase = false;
        // Paused, or just back from the background: re-base silently (no "plane fps 0.0" lines —
        // whats-missing #15 — and no window stretched over the time away).
        m_planeStatsClock.restart();
        m_exoRenderedPrev = rendered; m_exoLostPrev = lost; m_exoQueuedPrev = queued;
        if (bytes >= 0) m_exoBytesPrev = bytes;
        return;
    }
    // Decoder counters restart with every codec ExoPlayer creates: measure from zero, never negative.
    if (rendered < m_exoRenderedPrev || lost < m_exoLostPrev || queued < m_exoQueuedPrev)
        m_exoRenderedPrev = m_exoLostPrev = m_exoQueuedPrev = 0;
    if (bytes >= 0 && bytes < m_exoBytesPrev)
        m_exoBytesPrev = 0;
    const qint64 dShown = rendered - m_exoRenderedPrev;
    const qint64 dLost = lost - m_exoLostPrev;
    const qint64 dDec = queued - m_exoQueuedPrev;
    const qint64 elapsedMs = m_planeStatsClock.isValid() ? m_planeStatsClock.elapsed() : 4000;
    m_planeStatsClock.restart();
    const double secs = elapsedMs > 0 ? double(elapsedMs) / 1000.0 : 4.0;
    const int kbps = bytes >= 0 ? int(double(bytes - m_exoBytesPrev) * 8.0 / 1000.0 / secs)
                                : o.value(QStringLiteral("bitrateKbps")).toInt();
    if (m_exoRenderedPrev > 0 || dShown > 0)   // skip the pre-first-frame idle ticks
        UmpDebug::note(QStringLiteral("plane fps %1  (lost %2/%3s, dec %4, in %5 kbit/s, "
                                      "disc %6, total shown %7 lost %8)")
                       .arg(double(dShown) / secs, 0, 'f', 1).arg(dLost).arg(secs, 0, 'f', 1).arg(dDec)
                       .arg(kbps).arg(0).arg(rendered).arg(lost));
    m_exoRenderedPrev = rendered;
    m_exoLostPrev = lost;
    m_exoQueuedPrev = queued;
    if (bytes >= 0) m_exoBytesPrev = bytes;
}

void VlcVideoItem::pollExo()
{
    ++m_exoTick;
    exoRefresh();
    if ((m_exoTick & 1) == 0)
        exoDrainLog();   // ExoPlayer's telemetry lines, twice a second
    if (!exoActive() || !m_exoFresh)
        return;
    const int loadErrs = ExoEngine::loadErrors();
    if (loadErrs != m_loadErrorCount) {
        m_loadErrorCount = loadErrs;
        emit loadErrorCountChanged();
    }
    // Belt and braces for the state machine above: ExoPlayer said this media failed before its first
    // frame, but the snapshot is no longer "error" — a seek (QML's resume seek lands right after the
    // "no decoder for this video" verdict) used to clear it, and the player then sat paused at the
    // resume point with no picture and no sound, with every watchdog below asleep because none of
    // them counts a PAUSED player (emulator, Desperate Housewives s07e06, 23.09).
    if (!m_exoFirstFrame && ExoEngine::isErrorBeforeFirstFrame() && !ExoEngine::hasRenderedFirstFrame()) {
        const QString why = ExoEngine::errorString();
        exoFallbackToVlc(why.isEmpty() ? QStringLiteral("error before the first frame") : why);
        return;
    }
    sessionSync();       // keep the system's playhead in step with ours (once a second)
    // No picture yet. ExoPlayer does not always call that an error: a video track no decoder takes
    // (MPEG-4 ASP with B-frames on a Simple-Profile-only decoder) is simply left unselected and the
    // film plays as sound only; a decoder that never emits a frame just keeps it buffering. Either
    // way libVLC is the better bet for this file. Counted in foreground time only — no Surface, no
    // frames, when the app is in the background.
    if (!m_exoFirstFrame && qGuiApp->applicationState() == Qt::ApplicationActive
        && (m_status == QStringLiteral("buffering") || m_status == QStringLiteral("playing"))) {
        m_exoNoFrameMs += m_poll.interval();
        if (m_status == QStringLiteral("playing") && m_exoTracksSeen)
            m_exoBlindPlayMs += m_poll.interval();
        if (!m_audioOnly && m_exoHasVideo && m_exoBlindPlayMs >= 4000) {
            if (exoRetryBlind())
                return;
            exoFallbackToVlc(QStringLiteral("playing for 4 s without a video frame (video track not decodable?)"));
            return;
        }
        if (!m_audioOnly && !m_exoHasVideo && m_exoTracksSeen && m_exoBlindPlayMs >= 4000) {
            exoFallbackToVlc(QStringLiteral("no video track selected/found"));
            return;
        }
        if (m_exoNoFrameMs >= 30000) {
            // Loads still failing (the engine's per-media load-error counters; a transient error is
            // retried silently) is the network, not the file: an ERROR_CODE_IO_* reason falls back
            // WITHOUT pinning, so the retry button (usually once the network is back) goes to
            // ExoPlayer again. A CDN 503 wave or a gateway restart at open otherwise pinned a healthy
            // episode to libVLC, without the not-coded-VOP fix, for the rest of the run. The engine
            // gives up by itself after 12 s of failing loads; this covers an error landing past that
            // budget. 20 s: a failing load reports at least every connect/read timeout + 5 s backoff.
            const QJsonObject st = QJsonDocument::fromJson(ExoEngine::statsJson().toUtf8()).object();
            const double errAgoMs = st.value(QStringLiteral("loadErrorAgoMs")).toDouble(-1);
            if (st.value(QStringLiteral("loadErrors")).toInt() > 0 && errAgoMs >= 0 && errAgoMs < 20000) {
                exoFallbackToVlc(QStringLiteral("ERROR_CODE_IO_NETWORK_CONNECTION_FAILED: no video frame 30 s "
                                                "after open; loads failing: ")
                                 + st.value(QStringLiteral("lastLoadError")).toString());
                return;
            }
            exoFallbackToVlc(m_audioOnly ? QStringLiteral("no sound 30 s after open")
                                         : QStringLiteral("no video frame 30 s after open"));
            return;
        }
    }
    if (m_surfaceMode && m_vout.isValid() && m_declaredFps <= 0.0) {
        double fps = m_sourceHints.value(QStringLiteral("fps")).toDouble();
        if (fps <= 1.0)
            fps = double(ExoEngine::frameRate());
        if (fps > 1.0 && fps < 480.0)
            declareFrameRate(fps, false);
    }
    verifyFrameRateTick();
    if (UmpDebug::state().enabled && ++m_planeStatsTick >= 16) {   // 16 × 250 ms ≈ 4 s
        m_planeStatsTick = 0;
        exoStatsTick();
    }
}
#endif   // Q_OS_ANDROID

#if defined(Q_OS_WIN) && defined(UMP_VLC4)
// ---- GPU present (render thread): libVLC's shared D3D11 frame → Qt scene graph ----------------
// libVLC rendered into a shared keyed-mutex texture on its own device. Here (Qt's render thread) we
// open that texture on Qt's RHI device, copy it into a Qt-owned texture under the keyed mutex (so the
// hold is short and decoupled from the scene graph's own sampling), and wrap the copy as a QSGTexture.
QSize VlcVideoItem::presentGpuFrame(QSGSimpleTextureNode *node)
{
    if (!m_sink || !window()) return {};
    QSize sz;
    HANDLE h = m_sink->currentSharedHandle(&sz);
    if (!h || sz.isEmpty()) return {};

    QSGRendererInterface *rif = window()->rendererInterface();
    if (!rif || rif->graphicsApi() != QSGRendererInterface::Direct3D11) {
        m_gpuMode = false;   // host isn't on the D3D11 RHI → cannot interop; give up the GPU path
        return {};
    }
    if (!m_rhi)
        m_rhi = static_cast<QRhi *>(rif->getResource(window(), QSGRendererInterface::RhiResource));
    if (!m_qtCtx)
        m_qtCtx = static_cast<ID3D11DeviceContext *>(
            rif->getResource(window(), QSGRendererInterface::DeviceContextResource));
    if (!m_qtDev) {
        if (auto *d = static_cast<ID3D11Device *>(
                rif->getResource(window(), QSGRendererInterface::DeviceResource)))
            d->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void **>(&m_qtDev));
    }
    if (!m_rhi || !m_qtCtx || !m_qtDev) return {};

    // (Re)open the shared texture + (re)create the copy target whenever the handle or size changes.
    if (h != m_openedHandle || sz != m_qtTexSize) {
        releaseQtTextures();
        if (FAILED(m_qtDev->OpenSharedResource1(h, __uuidof(ID3D11Texture2D),
                                                reinterpret_cast<void **>(&m_qtShared))) || !m_qtShared)
            return {};
        m_qtShared->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&m_qtSharedMutex));
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = UINT(sz.width()); td.Height = UINT(sz.height());
        td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_qtDev->CreateTexture2D(&td, nullptr, &m_qtPrivate))) { releaseQtTextures(); return {}; }
        m_openedHandle = h; m_qtTexSize = sz;
    }
    if (!m_qtSharedMutex || !m_qtPrivate) return {};

    // Take the frame from the producer, copy it, hand the shared texture back to libVLC. AcquireSync
    // returns S_OK on success; WAIT_TIMEOUT (0x102) is NOT a FAILED HRESULT, so check explicitly —
    // otherwise a timeout would copy + ReleaseSync without ever holding the lock.
    if (m_qtSharedMutex->AcquireSync(D3D11VideoSink::kKeyConsumer, 8) != S_OK)
        return m_qtTexSize;   // no fresh frame within 8 ms → keep the previous texture on screen
    m_qtCtx->CopyResource(m_qtPrivate, m_qtShared);
    m_qtSharedMutex->ReleaseSync(D3D11VideoSink::kKeyProducer);

    auto *tex = new QSGPlainTexture();
    tex->setOwnsTexture(true);
    tex->setTextureSize(sz);
    tex->setHasAlphaChannel(false);
    tex->setTextureFromNativeTexture(
        m_rhi, quint64(reinterpret_cast<quintptr>(m_qtPrivate)), 0,
        uint(DXGI_FORMAT_R8G8B8A8_UNORM), sz,
        QQuickWindow::CreateTextureOptions{}, QQuickWindowPrivate::TextureFromNativeTextureFlags{});
    node->setTexture(tex);
    return sz;
}

void VlcVideoItem::releaseQtTextures()
{
    if (m_qtSharedMutex) { m_qtSharedMutex->Release(); m_qtSharedMutex = nullptr; }
    if (m_qtShared)      { m_qtShared->Release();      m_qtShared = nullptr; }
    if (m_qtPrivate)     { m_qtPrivate->Release();     m_qtPrivate = nullptr; }
    m_openedHandle = nullptr;
    m_qtTexSize = QSize();
}
#endif
