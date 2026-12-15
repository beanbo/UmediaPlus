#pragma once
#include <atomic>
#include <QQuickItem>
#include <QByteArray>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QElapsedTimer>
#include <QRectF>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#else
#include <future>
#endif

#include <vlc/vlc.h>

#if defined(Q_OS_WIN) && defined(UMP_VLC4)
#include <QSize>
#include <d3d11_1.h>
#include <dxgi1_2.h>
class D3D11VideoSink;
class QRhi;
class QSGSimpleTextureNode;
#endif

// libVLC video rendered as a QML scene-graph texture (overlays compose on top).
// Supports a separate external audio track (addSlave) + live audio delay — the
// product's killer feature. Proven in spikes/s1-player; productionized here.
//
// ENGINES. The QML type keeps its name (PlayerScreen binds ~120 `vlc.*` properties live), but on
// Android TV it is a facade over two engines: Media3/ExoPlayer (src/ExoEngine.h, the primary one
// whenever the video plane is on) and libVLC (desktop, the TV with the plane off, and the automatic
// fallback when ExoPlayer cannot open a file before its first frame). play() picks the engine per
// media (resolvedEngineName()); every control method and the 250 ms poll route to the active one and
// drive the SAME properties with the SAME semantics, so QML cannot tell them apart except through
// `engineName` (it draws subtitles itself for ExoPlayer; libVLC renders its own). The libVLC code
// path is unchanged when it is the one chosen.
class VlcVideoItem : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool observeFirstOutput MEMBER m_wantOutput)
    Q_PROPERTY(qint64 actionStartedAt READ actionStartedAt WRITE setActionStartedAt NOTIFY actionStartedAtChanged)
    Q_PROPERTY(QString source     READ source     WRITE setSource     NOTIFY sourceChanged)
    Q_PROPERTY(QString audioSlave READ audioSlave WRITE setAudioSlave NOTIFY audioSlaveChanged)
    Q_PROPERTY(int  audioDelayMs  READ audioDelayMs WRITE setAudioDelayMs NOTIFY audioDelayMsChanged)
    Q_PROPERTY(bool playing       READ playing    NOTIFY playingChanged)
    Q_PROPERTY(int  positionMs    READ positionMs NOTIFY positionMsChanged)
    Q_PROPERTY(int  durationMs    READ durationMs NOTIFY durationMsChanged)
    Q_PROPERTY(QString status     READ status     NOTIFY statusChanged)
    // True when the libVLC→D3D11→Qt GPU enhancement path (NVIDIA RTX VSR) is actually running for the
    // current stream. The player shows an "RTX" badge on this. Always false on the CPU build.
    Q_PROPERTY(bool gpuActive     READ gpuActive  NOTIFY gpuActiveChanged)
    // True while video is being shown on the TV's own video layer (Android SurfaceView path). QML
    // uses it to keep the background transparent ONLY then — if the surface path failed and we fell
    // back to drawing frames ourselves, a transparent background would leave a black screen.
    Q_PROPERTY(bool surfaceActive READ surfaceActive NOTIFY surfaceActiveChanged)
    // Embedded audio tracks of the current stream (Umedia .mkv carries dub renditions in-file).
    // [{ id:int, name:string }]; selecting one switches the track live (scenario 1, docs/14).
    Q_PROPERTY(QVariantList audioTracks READ audioTracks NOTIFY audioTracksChanged)
    // String id so it works for both libVLC 3.x (int track id, stringified) and 4.x (psz_id).
    Q_PROPERTY(QString audioTrack READ audioTrack WRITE setAudioTrack NOTIFY audioTrackChanged)
    // Embedded subtitle (SPU) tracks of the current stream. [{ id:string, name:string }].
    Q_PROPERTY(QVariantList subtitleTracks READ subtitleTracks NOTIFY subtitleTracksChanged)
    // Selected subtitle id; "" = subtitles off. String id for both libVLC 3.x/4.x.
    Q_PROPERTY(QString subtitleTrack READ subtitleTrack WRITE setSubtitleTrack NOTIFY subtitleTrackChanged)
    // Per-media HTTP headers for the CDN (Umedia gates on UA/Referer) — applied on play().
    Q_PROPERTY(QString httpUserAgent READ httpUserAgent WRITE setHttpUserAgent NOTIFY httpUserAgentChanged)
    Q_PROPERTY(QString httpReferrer  READ httpReferrer  WRITE setHttpReferrer  NOTIFY httpReferrerChanged)
    // What the gateway learned about the file before we open it (the "video" object of /api/streams:
    // {container, fourcc, width, height, fps, bframes, packed} for a legacy .avi; empty otherwise).
    // Read on play(): a B-frame .avi rip goes to the software decoder — the TV's hardware MPEG-4
    // decoder judders on those (see play()). Set it BEFORE source, together with the CDN headers.
    Q_PROPERTY(QVariantMap sourceHints READ sourceHints WRITE setSourceHints NOTIFY sourceHintsChanged)
    // Playback rate (0.25..4.0; 1.0 = normal). Applied live via libvlc_media_player_set_rate.
    Q_PROPERTY(qreal playbackRate READ playbackRate WRITE setPlaybackRate NOTIFY playbackRateChanged)
    // Chapters of the current media (DVD/MKV); count + the currently-playing index for a jump UI.
    Q_PROPERTY(int chapterCount   READ chapterCount   NOTIFY chaptersChanged)
    Q_PROPERTY(int currentChapter READ currentChapter NOTIFY currentChapterChanged)
    // «Ровная громкость» (Settings.audioLevel): quiet scenes up, loud ones down, every film near one level.
    // ExoPlayer: GainNormalizeProcessor/Leveller, switches live. libVLC 3: VLC's compressor in the player's
    // filter chain (umpApplyLevel), from the next video; libVLC 4 (desktop RTX build): not available.
    Q_PROPERTY(bool audioNormalize READ audioNormalize WRITE setAudioNormalize NOTIFY audioNormalizeChanged)
    // Subtitle text scale (0.25..5.0; 1.0 = default). Applied live via libvlc_video_set_spu_text_scale.
    Q_PROPERTY(bool subtitleBox MEMBER m_subtitleBox NOTIFY subtitleAppearanceChanged)
    Q_PROPERTY(int subtitleBottomPercent MEMBER m_subtitleBottomPercent NOTIFY subtitleAppearanceChanged)
    Q_PROPERTY(qreal subtitleScale READ subtitleScale WRITE setSubtitleScale NOTIFY subtitleScaleChanged)
    // Current audio volume 0..125 (#37) — drives the on-screen volume HUD when the user nudges it.
    Q_PROPERTY(int volume READ volume NOTIFY volumeChanged)
    // libVLC cache fill 0..100 while buffering (#11). 100 == fully buffered; drives the buffering HUD.
    Q_PROPERTY(int bufferingPercent READ bufferingPercent NOTIFY bufferingPercentChanged)
    // Per-media load errors observed by the active engine (ExoPlayer's UmpLoadErrorPolicy retries;
    // 0 on libVLC). Lets PlayerScreen probe a gateway-hosted stream as soon as reads begin failing.
    Q_PROPERTY(int loadErrorCount READ loadErrorCount NOTIFY loadErrorCountChanged)
    // Video fit mode (#26): 0 = fit (letterbox), 1 = fill (cover/crop), 2 = stretch. Cycled in the player.
    Q_PROPERTY(int fitMode READ fitMode WRITE setFitMode NOTIFY fitModeChanged)
    // Which engine plays the current media: "vlc" or "exo". Always "vlc" off Android.
    Q_PROPERTY(QString engineName READ engineName NOTIFY engineChanged)
    // The subtitle cue on screen right now, lines joined with \n ("" = none). Only the ExoPlayer
    // engine fills it (PlayerScreen draws it, scaled by subtitleScale); libVLC renders its own.
    Q_PROPERTY(QString subtitleText READ subtitleText NOTIFY subtitleTextChanged)
    // Where the picture is, in item coordinates (fit/fill/stretch aware; the item rect when unknown).
    // Bounds the subtitle overlay so a pillarboxed 4:3 picture keeps its text inside the picture.
    Q_PROPERTY(QRectF videoRect READ videoRect NOTIFY videoRectChanged)
    // The caller plays SOUND only (the music player): there is no picture to wait for. On the ExoPlayer
    // engine the first second of sound then stands in for the first video frame — the "no video" watchdogs
    // stay quiet (they handed every song to libVLC ~5 s in: "no video track selected/found") and an error
    // mid-song is recovered in ExoPlayer instead of being handed, and pinned, to libVLC.
    Q_PROPERTY(bool audioOnly READ audioOnly WRITE setAudioOnly NOTIFY audioOnlyChanged)
    // Where the next play() should open the media, in ms (0 = its start). Set right before play(); one-shot,
    // play() takes it. ExoPlayer opens THERE — the screensaver's minute, a resume point — instead of at 0:00
    // with a seek on the first duration (03.11.2026: the top of the file was buffered and decoded for nothing,
    // one extra HTTP request, ~0.5-1 s later first frame). libVLC ignores it: QML still seeks for it.
    Q_PROPERTY(int startMs READ startMs WRITE setStartMs NOTIFY startMsChanged)
    // Where the engine actually opened the current media (0 = at its start, or libVLC). QML's first-duration
    // seek is skipped when it would land here anyway.
    Q_PROPERTY(int openedAtMs READ openedAtMs NOTIFY openedAtMsChanged)
    // Any moment near startMs will do (the screensaver): ExoPlayer starts on the key frame before it instead of
    // decoding every frame from the one before it — up to 5 s of 4K VP9 decoded and thrown away (03.11.2026).
    Q_PROPERTY(bool startOnKeyframe READ startOnKeyframe WRITE setStartOnKeyframe NOTIFY startOnKeyframeChanged)

public:
    qint64 actionStartedAt() const { return m_actionStart; }
    void setActionStartedAt(qint64 value) {
        if (m_actionStart == value) return;
        m_actionStart = value; m_mediaAction.store(0); m_pictureMeasured.store(false); m_soundMeasured.store(false);
        emit actionStartedAtChanged();
    }
    explicit VlcVideoItem(QQuickItem *parent = nullptr);
    ~VlcVideoItem() override;

    QString source() const { return m_source; }
    void setSource(const QString &s);
    QString audioSlave() const { return m_audioSlave; }
    void setAudioSlave(const QString &s);
    int audioDelayMs() const { return m_audioDelayMs; }
    void setAudioDelayMs(int ms);
    bool playing() const { return m_playing; }
    int positionMs() const { return m_positionMs; }
    int durationMs() const { return m_durationMs; }
    QString status() const { return m_status; }
    bool gpuActive() const { return m_gpuMode; }
    bool surfaceActive() const { return m_surfaceMode; }
    QVariantList audioTracks() const { return m_audioTracks; }
    QString audioTrack() const { return m_audioTrack; }
    QVariantList subtitleTracks() const { return m_subtitleTracks; }
    QString subtitleTrack() const { return m_subtitleTrack; }
    // Q_INVOKABLE, not just property WRITE methods: QML calls these as vlc.setAudioTrack(id) /
    // vlc.setSubtitleTrack(id), and a plain WRITE setter is NOT exposed as a callable method — every
    // such call died as «TypeError: ... is not a function». That was the whole of "нельзя сменить
    // субтитры и озвучку", and it silently broke restoring the saved dub/subtitle on resume too.
    Q_INVOKABLE void setAudioTrack(const QString &id);
    Q_INVOKABLE void setSubtitleTrack(const QString &id);
    QString httpUserAgent() const { return m_httpUserAgent; }
    void setHttpUserAgent(const QString &ua);
    QString httpReferrer() const { return m_httpReferrer; }
    void setHttpReferrer(const QString &ref);
    QVariantMap sourceHints() const { return m_sourceHints; }
    void setSourceHints(const QVariantMap &h);
    qreal playbackRate() const { return m_playbackRate; }
    void setPlaybackRate(qreal r);
    int chapterCount() const { return m_chapterCount; }
    int currentChapter() const { return m_currentChapter; }
    bool audioNormalize() const { return m_audioNormalize; }
    void setAudioNormalize(bool on);
    qreal subtitleScale() const { return m_subtitleScale; }
    void setSubtitleScale(qreal s);
    int volume() const { return m_volume; }
    int bufferingPercent() const { return m_bufferingPercent; }
    int loadErrorCount() const { return m_loadErrorCount; }
    int fitMode() const { return m_fitMode; }
    void setFitMode(int m);
    QString engineName() const;
    QString subtitleText() const { return m_subtitleText; }
    QRectF videoRect() const;
    bool audioOnly() const { return m_audioOnly; }
    void setAudioOnly(bool on);
    int startMs() const { return m_startMs; }
    void setStartMs(int ms);
    int openedAtMs() const { return m_openedAtMs; }
    bool startOnKeyframe() const { return m_startOnKeyframe; }
    void setStartOnKeyframe(bool on) { if (on != m_startOnKeyframe) { m_startOnKeyframe = on; emit startOnKeyframeChanged(); } }

    // The engine the SETTINGS ask for, by name: "exo" or "vlc" — EngineChoice::configured() (env
    // UMP_ENGINE, else QSettings "playerEngine"; "auto"/"exo" need hwDecode; desktop always "vlc").
    // What play() then really uses adds the global vetoes (EngineChoice::effective(), which Streams
    // also sends the gateway as `&player=`) and the per-media ones (chooseEngine).
    static QString resolvedEngineName();

    Q_INVOKABLE void play();                 // (re)loads source and plays
    // Continue a paused stream where it is. NOT play(), which reloads the media from the top - the
    // remote's dedicated Play key was wired to play() and threw the position away (contract 0.3).
    // Falls back to play() only when nothing is loaded (or the media has ended).
    Q_INVOKABLE void resume();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void seek(int ms);
    Q_INVOKABLE void seekFraction(qreal f);
    Q_INVOKABLE void nudge(int ms);          // relative seek
    // Hold the display awake (a film produces no key presses, so the TV blanks mid-scene). Driven by
    // the player screen opening/closing rather than by play/pause: on Android this flips a WINDOW flag,
    // and a window relayout while the video plane is live risks tearing the decoder's surface out from
    // under it. Cleared by stop() and the destructor too, so it can never be left held.
    Q_INVOKABLE void setKeepScreenOn(bool on);
    // A play is coming soon (the music player calls it while its first track still resolves): on the TV
    // ExoPlayer and its audio path get ready now, not on the first open. No-op on the desktop.
    Q_INVOKABLE void warmUp();
    Q_INVOKABLE void changeVolume(int delta); // relative volume change (phone-remote vol buttons)
    Q_INVOKABLE void setVolume(int v);        // absolute volume 0..125 (#37)
    // On-demand playback diagnostics for the stats overlay (#49): {fps, width, height, demuxBitrateKbps,
    // inputBitrateKbps, decodedVideo, displayedPictures, lostPictures, demuxCorrupted}. Empty when idle.
    Q_INVOKABLE QVariantMap stats() const;
    Q_INVOKABLE void applyAudioSlave();
    Q_INVOKABLE void setChapter(int index);   // jump to chapter
    Q_INVOKABLE void nextChapter();
    Q_INVOKABLE void prevChapter();
    // External subtitle files (sidecar .srt/.ass URLs) to attach as SPU slaves on the next play(). They
    // appear in subtitleTracks (the user enables one from the menu) — added passively, not force-selected.
    Q_INVOKABLE void setSubtitleSlaves(const QVariantList &urls);
    // Rebuild the media player so a changed RTX-enhance setting takes effect (caller re-plays + resumes).
    Q_INVOKABLE void reload(bool renewSubtitleRenderer = false);
    // What the system's now-playing surfaces should say about the current stream (Android media
    // session). Called by the player screen when it knows the title; a no-op on the desktop.
    Q_INVOKABLE void setNowPlaying(const QString &title, const QString &subtitle);

#ifdef Q_OS_ANDROID
    // Create the shared TV video layer at startup so its Surface is ready before anything plays.
    // Call once, after the UI is up (main.cpp). No-op unless hardware decoding is enabled.
    static void prewarmAndroidSurface();

    // Entry points for the platform callbacks (audio focus changing hands, a transport key arriving
    // through the media session). Public because the JNI stubs that route them are free functions —
    // already marshalled onto the Qt thread by the time either is called. Not for use from QML.
    void onAudioFocusChange(int change);
    void onTransportAction(int action, qint64 arg);
#endif

signals:
    void actionStartedAtChanged();
    void firstOutput();
    void sourceChanged();
    void audioSlaveChanged();
    void audioDelayMsChanged();
    void playingChanged();
    void positionMsChanged();
    void durationMsChanged();
    void statusChanged();
    void gpuActiveChanged();
    void surfaceActiveChanged();
    void audioTracksChanged();
    void audioTrackChanged();
    void subtitleTracksChanged();
    void subtitleTrackChanged();
    void httpUserAgentChanged();
    void httpReferrerChanged();
    void sourceHintsChanged();
    void playbackRateChanged();
    void chaptersChanged();
    void currentChapterChanged();
    void audioNormalizeChanged();
    void subtitleScaleChanged();
    void subtitleAppearanceChanged();
    void volumeChanged();
    void bufferingPercentChanged();
    void loadErrorCountChanged();
    void fitModeChanged();
    void engineChanged();
    void subtitleTextChanged();
    void videoRectChanged();
    void audioOnlyChanged();
    void startMsChanged();
    void openedAtMsChanged();
    void startOnKeyframeChanged();
    // Playback was interrupted by something outside the app (the user left for the home screen, the
    // assistant took the audio). The player screen persists its position on this: the process may be
    // killed while it is in the background, and the 250 ms poll that normally carries the position
    // stops with it, so anything not written by now is lost.
    void interrupted();

protected:
    QSGNode *updatePaintNode(QSGNode *oldNode, UpdatePaintNodeData *) override;

private:
    void presentation(bool sound, qint64 at = 0);
    bool m_wantOutput = false;
    std::atomic<bool> m_outputSeen{false};
    qint64 m_actionStart = 0;
    std::atomic<qint64> m_mediaAction{0};
    std::atomic<bool> m_pictureMeasured{false}, m_soundMeasured{false};
    void ensurePlayer();
    void setupMediaPlayer();   // create m_mp + wire output/event callbacks (used by ensurePlayer/reload)
    // The libVLC half of play() — all of it off Android. On the TV it may return early to wait for the
    // video plane without blocking (vlcPlaneWait); planeWaitTick() calls it again.
    void playVlc();
    // Engine-neutral pause/resume of the loaded media (libVLC set_pause / ExoPlayer play|pause).
    void setPausedInternal(bool paused);
    bool hasMedia() const;     // something is loaded in the active engine
    void setStatus(const QString &s);
    void setPlaying(bool p);
    void poll();
    void refreshAudioTracks();
    void refreshSubtitleTracks();

    static void *lock_cb(void *opaque, void **planes);
    static void  unlock_cb(void *opaque, void *picture, void *const *planes);
    static void  display_cb(void *opaque, void *picture);
    static void  event_cb(const libvlc_event_t *e, void *opaque);
    // Size the decode buffer to the source's own dimensions (preserving aspect, capped) so the
    // video is never squished — QML then letterboxes/pillarboxes it. Replaces a fixed RV32 format.
    static unsigned format_cb(void **opaque, char *chroma, unsigned *width, unsigned *height,
                              unsigned *pitches, unsigned *lines);
    static void     cleanup_cb(void *opaque);

    QRectF fitRect(int vw, int vh) const;   // #26 fit/fill/stretch target rect, shared by both nodes

    libvlc_instance_t     *m_vlc = nullptr;
    libvlc_media_player_t *m_mp  = nullptr;
    // m_mp has the vmem callbacks (lock/display/format) with `this` as their opaque: libVLC's vout
    // thread calls into this item until a stop returns, so such a player is always stopped right here,
    // never handed to the reaper thread (Android: retireVlcPlayer).
    bool m_mpVmem = false;
#ifndef Q_OS_ANDROID
    // warmUp(): the libVLC instance being built off the GUI thread (libvlc_new loads the plugins,
    // ~0.5 s); ensurePlayer() adopts it instead of building its own.
    std::future<libvlc_instance_t *> m_vlcWarm;
#endif
    int  m_vlcLevel = -1;   // «Ровная громкость» as set on m_mp: -1 untouched, 0 off, 1 on (umpApplyLevel)

    int        m_vw = 0;        // decode-buffer width/height (source aspect, capped)
    int        m_vh = 0;
    QByteArray m_vlcBuf;
    QByteArray m_imgBuf;
    // Android fast path: frames stay planar I420 (no CPU swscale to RGBA) and go to the GPU through a
    // YUV→RGB shader node. Double buffer: libVLC decodes into the write side while the scene graph
    // reads the other; display_cb just flips the index (no memcpy on the decoder thread).
    // TRIPLE buffer: with only two slots the decoder started writing the slot the renderer was still
    // copying (torn, "melting" frames on the TV). Three slots + explicit ownership means the writer
    // never picks the slot being displayed nor the one queued as ready.
    bool       m_yuvMode = false;
    bool       m_hwDecode = false;   // Android: opt-in MediaCodec (see play()); read from Settings
    bool       m_surfaceMode = false;   // Android: video goes to a SurfaceView (TV video plane)
#ifdef Q_OS_ANDROID
    bool attachAndroidSurface();     // build UmpVout + bind its AWindow to the player
    bool claimPlaneForVlc();         // the shared layer unparked + libVLC's views claimed (posted, idempotent)
    void detachAndroidSurface();
    // ---- the plane wait (perf-audit P4): play() never blocks the GUI thread on the video plane ----
    // libVLC waits for the Surface (UmpVout.isReady) and ExoPlayer for a libVLC player still stopping
    // on the reaper thread, both on a 20 ms timer; playVlc() / play() run again when it is over.
    enum PlaneWaitFor { PlaneWaitNone = 0, PlaneWaitExo = 1, PlaneWaitVlc = 2 };
    bool vlcPlaneWait();             // playVlc(): true = wait started, return
    void startPlaneWait(PlaneWaitFor what);
    void planeWaitTick();
    void retireVlcPlayer();          // m_mp (no vmem) stopped + released on the reaper thread
    QTimer m_planeWait;
    PlaneWaitFor m_planeWaitFor = PlaneWaitNone;
    QElapsedTimer m_planeWaitClock;      // since the wait began
    QElapsedTimer m_planeSurfaceClock;   // since no libVLC player held the plane any more
    bool m_planeReady = false;       // one-shot from planeWaitTick: the Surface is there, go on
    bool m_planeGaveUp = false;      // one-shot from planeWaitTick: it is not, attachAndroidSurface falls back
    bool m_planeExoAnyway = false;   // one-shot from planeWaitTick: libVLC never let go, ExoPlayer opens anyway
    void syncSurfaceGeometry();      // keep the video layer aligned with this item on screen
    QRect m_lastSurfaceGeom;         // change-guard: skip the JNI/layout hop when nothing moved
    // Plane-path frame telemetry (poll(), debug builds): libVLC stats deltas, since the vmem fps
    // counters never see plane-rendered frames.
    int m_planeStatsTick = 0;
    QElapsedTimer m_planeStatsClock;   // real length of the stats window (the poll tick stretches)
    // Set when the app leaves or returns to the foreground: the next stats tick only re-bases. Qt's
    // event loop does not run in the background, so no paused tick re-based the window and the first
    // line after coming back averaged the whole absence in ("plane fps 8.1 (lost 0/12.0s …)").
    bool m_planeStatsRebase = false;
    int m_planeShownPrev = 0;
    int m_planeLostPrev  = 0;
    int m_planeDecodedPrev = 0;
    // Content frame rate -> display (both engines): declare once per media, read the panel back.
    void declareFrameRate(double fps, bool upFront);
    void verifyFrameRateTick();
    // ---- ExoPlayer engine (src/ExoEngine.h) ----
    int  chooseEngine(QString *why);      // EngineVlc / EngineExo
    bool playExo(qint64 startMs);         // false = could not take the plane / no engine -> libVLC
    void releaseVlcForExo();              // libVLC fully off the plane before ExoPlayer connects
    void exoDeactivate();                 // ExoPlayer off the plane before libVLC connects
    void exoFallbackToVlc(const QString &reason);
    bool exoRetryBlind();                 // «4 s without a frame»: ExoPlayer once more, before any pin
    void onExoEvents(int mask);
    void exoRefresh();                    // snapshot -> properties (events + every poll tick)
    void exoApplyState(int st);
    void exoSyncTracks();
    void exoSyncCue();
    void exoSyncVideoSize();
    void exoHandleError();
    void exoStatsTick();
    void exoDrainLog();
    void exoLogDecoder(const QString &statsJson);
    void pollExo();
    QString m_exoRecoverFor;        // source the one mid-stream reopen was spent on
    int     m_exoRecoveries = 0;
    bool    m_exoFresh = false;     // the snapshot belongs to the media we opened (see pollExo)
    QElapsedTimer m_exoOpenClock;
    QElapsedTimer m_exoCmdClock;    // last local play/pause request (intent vs. snapshot)
    bool    m_exoWantPlay = true;   // our playWhenReady intent (togglePlay reads this, not the lagging snapshot)
    int     m_exoTracksVer = -1;
    bool    m_exoTracksSeen = false;
    bool    m_exoHasVideo = false;
    int     m_exoCueVer = -1;
    int     m_exoVideoW = 0;
    int     m_exoVideoH = 0;
    double  m_exoPar = 1.0;
    bool    m_exoFirstFrame = false;    // first video frame — or, for audioOnly, first sound
    int     m_exoNoFrameMs = 0;     // buffering/playing time without a first frame (watchdog)
    int     m_exoBlindPlayMs = 0;   // …of it, time PLAYING (audio running) without a first frame
    int     m_exoLastSeekMs = 0;
    int     m_exoTick = 0;
    QString m_exoDecoderLogged;
    qint64  m_exoRenderedPrev = 0;
    qint64  m_exoLostPrev = 0;
    qint64  m_exoQueuedPrev = 0;
    qint64  m_exoBytesPrev = 0;
    QTimer  m_fallbackTimer;        // waits for ExoPlayer to let go of the Surface, then play()s libVLC
    QElapsedTimer m_fallbackClock;
    int     m_pendingFallbackSeekMs = 0;   // libVLC resumes here after an exo->vlc fallback
    // The play() a fallback schedules goes to libVLC even when the source is not pinned there (a
    // network failure pins nothing — see exoFallbackToVlc). One-shot; a new source clears it.
    bool    m_vlcForNextPlay = false;
    // poll()'s own libVLC restarts of the SAME media (buffer pin, late plane claim) queue a play()
    // that must stay on libVLC: without this, chooseEngine handed an unpinned network-fallback media
    // back to ExoPlayer at 0:00 (m_pendingPinSeekMs is libVLC-only). One-shot; a new source clears it.
    bool    m_vlcRestart = false;
    // Software-decoded legacy avi: the Surface buffer is pinned to the video's native size (poll()
    // applies it once dimensions are known), and syncSurfaceGeometry letterboxes the view to match.
    bool m_legacyAviActive = false;
    // The TV only applies its video processing (and its good scaler) to a layer it recognises as
    // VIDEO — i.e. one fed YUV buffers at the picture's own size. That is what the android_display
    // vout does; gles2 hands the same SurfaceView an RGBX buffer, which the panel treats as
    // graphics. libVLC 3 takes the vout from the INSTANCE (a per-media ":vout=" is ignored), so the
    // instance is rebuilt when the requirement changes — only the legacy-AVI software path wants it.
    int m_fixedW = 0;
    int m_fixedH = 0;
    QString m_pinnedFor;         // source URL the pin belongs to (survives the pin-restart only)
    int m_pendingPinSeekMs = 0;  // position to restore after the pin-restart
    double m_declaredFps = 0.0;  // content rate handed to the display for this media (0 = not yet)
    float  m_panelHzBefore = 0.0f;   // panel refresh rate at the moment the rate was declared
    int    m_fpsVerifyTick = -1;     // >=0: counting poll ticks until the panel is read back
    bool   m_surfaceRetry = false;   // fell back to texture because the Surface was late; keep trying
    // ---- platform media integration (audio focus + system media session) ----
    void applyAppState(Qt::ApplicationState st);
    void sessionSync(bool force = false);       // push play state + position to the media session
    void acquireAudioFocus();
    void releaseAudioFocus();
    // Distinguishes "the user paused" from "we paused for them". Only the latter resumes by itself,
    // and only for the reason that caused it: focus coming back must not undo a background pause.
    bool m_pausedByFocus = false;
    bool m_pausedByBackground = false;
    bool m_ducked = false;
    int  m_volumeBeforeDuck = 100;
    // A media key can be delivered twice — once to the focused window (QML's key handler) and once to
    // the active media session. Both call the same toggle, so without this the two cancel out.
    qint64 m_lastTransportMs = 0;
    int  m_sessionTick = 0;
    QJniObject m_vout;               // org.umediaplus.UmpVout
    // MUST outlive the player: libVLC stores this jobject and dereferences it on its own threads.
    // Passing a temporary's object() left libVLC holding a dead reference (ART aborts the process
    // with "jobject is an invalid global reference"). QJniObject keeps a global ref while it lives.
    QJniObject m_awindow;            // org.videolan.libvlc.AWindow
#endif
    int        m_yPitch = 0;    // plane strides (64-aligned — some decoder copy paths assume alignment)
    int        m_cPitch = 0;
    int        m_visH = 0;      // visible rows: min height across format_cb calls (buffer may be taller)
    QByteArray m_yuvBuf[3];
    int        m_writeIdx = 0;    // decoder writes here
    int        m_readyIdx = -1;   // freshest complete frame waiting for the renderer (-1 = none)
    int        m_displayIdx = -1; // slot the renderer currently owns
    // Call counters: lock vs display proves the 1:1 pairing the buffer rotation assumes; display vs
    // upload shows whether frames die between libVLC and the scene graph.
    int        m_lockCalls = 0;
    int        m_displayCalls = 0;
    int        m_uploadCalls = 0;
    int        m_decFrames = 0;   // fps accounting (sampled into the telemetry log)
    qint64     m_fpsMs = 0;
    int        m_renFrames = 0;   // same, for frames actually taken by the scene graph
    qint64     m_renMs = 0;
    int        m_winFrames = 0;   // composited window frames (frameSwapped)
    qint64     m_winMs = 0;
    int        m_paintCalls = 0;  // updatePaintNode invocations
    qint64     m_paintMs = 0;
    bool       m_nodeIsYuv = false;   // scene-graph node type tracker (simple-texture vs YUV shader node)
    QMutex     m_mutex;

    // Now-playing metadata for the platform media session. Stored unconditionally (setNowPlaying is
    // compiled everywhere and QML calls it on every platform); only the publishing is Android-only.
    QString m_nowTitle;
    QString m_nowSubtitle;
    QString m_subtitleText;         // current cue (ExoPlayer engine only)
    // Which engine owns the current media. Declared on every platform (engineName() and the routing
    // checks compile everywhere); only Android ever sets EngineExo.
    enum Engine { EngineVlc = 0, EngineExo = 1 };
    Engine  m_engine = EngineVlc;
    bool exoActive() const { return m_engine == EngineExo; }

    QTimer  m_poll;
    QString m_source;
    QString m_audioSlave;
    QStringList m_subtitleSlaves;   // sidecar subtitle URLs, attached as SPU slaves on play()
    QString m_httpUserAgent;
    QString m_httpReferrer;
    QVariantMap m_sourceHints;   // gateway's file probe for the current source (see the property)
    QString m_status = QStringLiteral("idle");
    int     m_audioDelayMs = 0;
    int     m_positionMs = 0;
    int     m_durationMs = 0;
    bool    m_playing = false;
    QVariantList m_audioTracks;
    QString m_audioTrack;   // selected audio track id ("" = none)
    QVariantList m_subtitleTracks;
    QString m_subtitleTrack;   // selected subtitle (SPU) id ("" = off)
    // Once the user explicitly picks a track, the 250 ms poll must NOT overwrite that choice with
    // libVLC's (asynchronously-applied) selected track — otherwise the selection visibly snaps back
    // and feels broken. Reset on each new media.
    bool    m_audioUserSel = false;
    bool    m_subUserSel = false;
    qreal   m_playbackRate = 1.0;
    int     m_chapterCount = 0;
    int     m_currentChapter = -1;
    bool    m_audioNormalize = false;
    bool    m_subtitleBox = false;
    int     m_subtitleBottomPercent = 5;
    qreal   m_subtitleScale = 1.0;
    int     m_volume = 100;           // last-known audio volume (#37)
    int     m_bufferingPercent = 100; // libVLC cache fill while buffering (#11)
    int     m_loadErrorCount = 0;     // ExoPlayer per-media load error retries
    int     m_fitMode = 0;            // 0 fit / 1 fill / 2 stretch (#26)
    bool    m_audioOnly = false;      // see the audioOnly property
    int     m_startMs = 0;            // see the startMs property (one-shot, taken by play())
    int     m_openedAtMs = 0;         // see the openedAtMs property
    bool    m_startOnKeyframe = false;   // see the startOnKeyframe property
    void setOpenedAt(int ms) { if (ms != m_openedAtMs) { m_openedAtMs = ms; emit openedAtMsChanged(); } }
    // Selection to re-apply after a reload() (RTX toggle = same media, rebuilt player) once the new
    // tracklist is enumerated. Cleared on a genuine media change (setSource).
    QString m_pendingAudio;
    QString m_pendingSub;
    // The user's dub/subtitle picks carried across an exo->vlc fallback BY NAME (the engines number
    // tracks differently; names are what QML restores by anyway). "\x01off" = subtitles off.
    // Set only on Android; empty (inert) everywhere else.
    QString m_pendingAudioName;
    QString m_pendingSubName;
    // True when the libVLC→D3D11→Qt GPU path is active. Always false on the CPU build (the member is
    // kept unguarded so the CPU-vs-GPU branch in ensurePlayer compiles everywhere).
    bool m_gpuMode = false;

#if defined(Q_OS_WIN) && defined(UMP_VLC4)
    // GPU path (libVLC D3D11 output → shared keyed-mutex texture → Qt RHI). Active only when the user
    // enabled RTX enhancement and the platform supports it; otherwise the CPU path above is used.
    QSize presentGpuFrame(QSGSimpleTextureNode *node);   // returns the frame size, or invalid if none
    void  releaseQtTextures();
    D3D11VideoSink      *m_sink = nullptr;
    QRhi                *m_rhi = nullptr;
    ID3D11Device1       *m_qtDev = nullptr;          // Qt's RHI device (for OpenSharedResource1)
    ID3D11DeviceContext *m_qtCtx = nullptr;
    ID3D11Texture2D     *m_qtShared = nullptr;       // libVLC's texture, opened on Qt's device
    IDXGIKeyedMutex     *m_qtSharedMutex = nullptr;
    ID3D11Texture2D     *m_qtPrivate = nullptr;      // Qt-owned copy target (decouples the keyed mutex)
    void                *m_openedHandle = nullptr;
    QSize                m_qtTexSize;
#endif
};
