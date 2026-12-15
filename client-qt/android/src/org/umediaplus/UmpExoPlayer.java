package org.umediaplus;

import android.content.Context;
import android.content.SharedPreferences;
import android.media.MediaCodecList;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import androidx.annotation.Nullable;
import androidx.annotation.OptIn;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MediaItem;
import androidx.media3.common.MimeTypes;
import androidx.media3.common.PlaybackException;
import androidx.media3.common.PlaybackParameters;
import androidx.media3.common.Timeline;
import androidx.media3.common.Player;
import androidx.media3.common.TrackGroup;
import androidx.media3.common.TrackSelectionOverride;
import androidx.media3.common.Tracks;
import androidx.media3.common.VideoSize;
import androidx.media3.common.text.Cue;
import androidx.media3.common.text.CueGroup;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.common.util.Util;
import androidx.media3.datasource.DataSource;
import androidx.media3.datasource.DataSpec;
import androidx.media3.datasource.DefaultDataSource;
import androidx.media3.datasource.DefaultHttpDataSource;
import androidx.media3.datasource.TransferListener;
import androidx.media3.exoplayer.DecoderCounters;
import androidx.media3.exoplayer.DecoderReuseEvaluation;
import androidx.media3.exoplayer.DefaultLoadControl;
import androidx.media3.exoplayer.ExoPlayer;
import androidx.media3.exoplayer.LoadControl;
import androidx.media3.exoplayer.SeekParameters;
import androidx.media3.exoplayer.analytics.AnalyticsListener;
import androidx.media3.exoplayer.source.DefaultMediaSourceFactory;
import androidx.media3.exoplayer.source.MediaSource;
import androidx.media3.exoplayer.source.MergingMediaSource;
import androidx.media3.exoplayer.source.TrackGroupArray;
import androidx.media3.exoplayer.trackselection.DefaultTrackSelector;
import androidx.media3.exoplayer.upstream.DefaultAllocator;
import androidx.media3.exoplayer.video.VideoFrameMetadataListener;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import org.umediaplus.avi.AviStats;
import org.umediaplus.exo.EngineLog;
import org.umediaplus.exo.GainNormalizeProcessor;
import org.umediaplus.exo.Mpeg4FfmpegVideoRenderer;
import org.umediaplus.exo.TrackNamer;
import org.umediaplus.exo.UmpCodecSelector;
import org.umediaplus.exo.UmpExtractorsFactory;
import org.umediaplus.exo.UmpLiveDirect;
import org.umediaplus.exo.UmpLoadErrorPolicy;
import org.umediaplus.exo.UmpRenderersFactory;

/**
 * The Android playback engine: AndroidX Media3 ExoPlayer 1.11 behind a small, thread-safe facade
 * the Qt/C++ side drives through JNI (and a standalone test harness drives directly).
 *
 * Why an engine next to libVLC (evidence in the scout reports of 2026-09-23):
 *  - two thirds of the watch time is LostFilm XviD .avi, and all 32 libVLC "Decoder stuck" freezes
 *    on the TV followed runs of not-coded VOPs that the Amlogic MediaCodec answers with silence;
 *    the AVI extractor here (org.umediaplus.avi) removes them before the decoder;
 *  - libVLC dropped bursts of frames after stream discontinuities on 1080p .mkv (15 of 52 recent
 *    sessions of Бункер); ExoPlayer buffers and retries instead of throwing late frames away;
 *  - B-frame XviD needed a gateway probe to be routed to software decoding; here the extractor
 *    gives correct presentation timestamps itself, and a stream no decoder on the device can take
 *    (XviD Advanced Simple without a hardware MPEG-4 decoder) is reported as an error before the
 *    first frame, so the C++ side falls back to libVLC instead of showing a garbled picture.
 *
 * Contract (shared with the C++ facade - keep source-compatible):
 *  - one process-wide instance (get()), one HandlerThread "ump-exo"; EVERY ExoPlayer call runs on
 *    it. Mutators only post; getters read volatile snapshots refreshed every 100 ms and on events;
 *  - nativeEvent(kind) is called on the exo thread whenever state (1), tracks (2), cues (3), an
 *    error (4), the first frame (5) or the video size (6) change, and when a detach has let go of
 *    the Surface (7, getLastDetachMs()); the C++ side must only post to an immortal hub object and
 *    pull through the getters. Without a native side (the harness) the first UnsatisfiedLinkError
 *    switches the events off;
 *  - track names reproduce libVLC 3 (TrackNamer): the watch history is keyed by them;
 *  - the duration is held back (0) until the track list of the media has been published, because
 *    the QML restores the saved dub/subtitle on the first positive duration (player-contract §0.4).
 */
@OptIn(markerClass = UnstableApi.class)
public final class UmpExoPlayer {

    public static final int STATE_IDLE = 0;
    public static final int STATE_OPENING = 1;
    public static final int STATE_PLAYING = 2;
    public static final int STATE_PAUSED = 3;
    public static final int STATE_ENDED = 4;
    public static final int STATE_ERROR = 5;

    private static final int EVENT_STATE = 1;
    private static final int EVENT_TRACKS = 2;
    private static final int EVENT_CUES = 3;
    private static final int EVENT_ERROR = 4;
    private static final int EVENT_FIRST_FRAME = 5;
    private static final int EVENT_VIDEO_SIZE = 6;
    private static final int EVENT_SURFACE_RELEASED = 7;

    private static final int TICK_MS = 100;
    private static final String DEFAULT_UA =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
                    + "Chrome/124.0 Safari/537.36";
    // warmUp(): 1.5 s of silent stereo opus in WebM (2.3 KB) - the container and codec of YouTube Music.
    private static final String WARM_ASSET = "asset:///ump_warm.webm";
    private static final String WARM_PREFS = "ump_exo";
    private static final String WARM_HOSTS_KEY = "warmHosts";
    private static final int WARM_HOSTS_MAX = 4;   // the TV's tracks come from rr1-rr3 of one cluster

    private static UmpExoPlayer sInstance;

    /** The process-wide engine (created on first use). */
    /** The surface ExoPlayer is drawing into right now, if any (UmpScreen copies a frame from it). */
    @Nullable
    public static synchronized SurfaceView currentVideoView() {
        return sInstance == null ? null : sInstance.videoView;
    }

    public static synchronized UmpExoPlayer get(Context ctx) {
        if (sInstance == null) {
            sInstance = new UmpExoPlayer(ctx.getApplicationContext());
        }
        return sInstance;
    }

    private final Context context;
    private final HandlerThread thread;
    private final Handler handler;
    private final EngineLog log = new EngineLog();
    private final AviStats aviStats = new AviStats();
    private final GainNormalizeProcessor processor = new GainNormalizeProcessor();
    private final UmpCodecSelector codecSelector;
    // Built on the exo thread (see the constructor); read only there (openInternal).
    @Nullable private UmpExtractorsFactory extractorsFactory;
    private final UmpLoadErrorPolicy loadErrorPolicy;

    // ---- exo thread only ----
    @Nullable private ExoPlayer player;
    @Nullable private DefaultTrackSelector trackSelector;
    @Nullable private UmpRenderersFactory renderersFactory;
    @Nullable private SurfaceView videoView;
    @Nullable private SurfaceHolder videoHolder;
    @Nullable private Surface currentSurface;
    private boolean active;
    private int mediaGeneration;
    private long openedAtMs;
    private boolean defaultSelectionApplied;
    private final HashMap<String, TrackRef> trackIds = new HashMap<>();
    private long lastReprepareAtMs;
    private int reprepareCount;
    private boolean bitmapCueWarned;
    private boolean errorState;
    private float rate = 1f;
    // Live HLS from the PC (Трой 3D: the flat, the Earth, Новая Боровая): the playlist carries no wall clock
    // (EXT-X-PROGRAM-DATE-TIME), so ExoPlayer's own live speed control never runs and the delay the open
    // happened to start with stays for good - 2.7 s ahead in the buffer against a HOLD-BACK of 1.6 (09.11.2026,
    // «очень большая задержка» between a remote key and the panorama turning). liveCatchUp plays such a
    // stream LIVE_CATCHUP_RATE x fast while it is more than LIVE_SLACK_MS behind its own default position
    // (live edge minus the playlist's HOLD-BACK) - window maths only, no clock shared with the PC.
    private static final float LIVE_CATCHUP_RATE = 1.15f;
    private static final long LIVE_SLACK_MS = 500;
    private static final long LIVE_JUMP_MS = 6_000;
    private boolean lanLiveOpen;
    private boolean liveCatchingUp;
    private final Timeline.Window liveWindow = new Timeline.Window();
    // «Трой 3D» without HLS (exo/UmpLiveDirect, 10.11.2026): the catch-up above got a remote key to the
    // picture in 2.2-2.65 s and HLS has no more to give. While directMode, the PC's frames go straight into
    // a MediaCodec of ours on the video plane, and ExoPlayer sits idle without the Surface (surfaceLent).
    // Anything short of a picture - an older gateway or service (404), a line that broke, a decoder that
    // would not start - reopens the same media as the HLS it was asked for (directFallback), once.
    private static final long DIRECT_FIRST_FRAME_MS = 2_500;
    // The service ended the stream: the last frame stays this long before ENDED, as it did when HLS played
    // its buffer out - QML closes the screen on ENDED, and a new scene's command must get there first.
    private static final long DIRECT_END_HOLD_MS = 2_500;
    private boolean directMode;
    private boolean surfaceLent;
    @Nullable private UmpLiveDirect direct;
    private String directUrl = "";
    private String dUrl = "";             // what open() asked for: the fallback opens exactly this
    @Nullable private String dUserAgent, dReferer, dOptions;
    private String[] dSubs = new String[0];
    private long dStartMs;
    private boolean directSkip;           // the open under way IS the fallback: HLS, no second try
    private boolean directPaused;
    private boolean directEnded;
    private long directEndedAtMs;
    private boolean directPicture;        // the engine running now has shown a frame
    private long directDeadlineMs;        // ...or by then it is HLS
    private long directFirstFrameAtMs;
    private boolean directReported;
    private long directNoEngineSinceMs;   // no Surface to decode onto since then (0: there is an engine)
    // Counters of engines already gone (a new Surface is a new engine): queued, rendered, skipped, bytes.
    private final long[] directBase = new long[4];
    private int volume = 100;
    private int audioDelayMs;
    private boolean normalize;
    private int scalingMode;
    private boolean debug;
    private String lastCue = "";
    private int lastStatePublished = -1;
    private int lastW, lastH;
    // Cumulative video decoder counters of renderers already disabled (per-instance totals).
    private long baseRendered, baseDropped, baseSkipped, baseQueued, baseDroppedInput, baseDroppedToKey;
    // The instance totals (and bytes loaded) when the current media was opened: the stats JSON is
    // PER MEDIA, which is what the C++ side's "plane fps"/"total shown" lines assume - with instance
    // totals the first line after a reopen read "plane fps 511.7 (... dec 2565 ...)" (emulator, 23.09).
    private final long[] mediaBase = new long[7];
    private long tickCount;
    private long lastRateBytes;
    private long lastRateAtMs;
    private long lastDroppedForBurst;
    private String videoDecoderName = "";
    private String audioDecoderName = "";
    private boolean videoHw;
    @Nullable private Format videoFormat;
    // Where the time to the first sound of this media went (the "timing:" line), elapsedRealtime of
    // each step; 0 = not yet. netAtMs is set on the loader thread.
    private volatile long netAtMs;
    private long tracksAtMs, audioDecoderAtMs, audioDecoderInitMs, readyAtMs;
    // …and to the first FRAME (03.11.2026: a screensaver open on the TV took 0.2 s for one piece and 5.4 s for
    // the next, and nothing said whether the container, the decoder or the frames decoded only to reach the
    // start position were the cost): the video decoder's arrival, and where the media was opened.
    private long videoDecoderAtMs, videoDecoderInitMs;
    private long openStartMs;
    private boolean startOnKeyframe;
    private long pendingKeyframeStartMs;   // > 0: re-seek there once the period is prepared (onTracksChanged)
    private boolean soundLogged;
    private volatile long audioStartWallMs;
    public long audioStartWallMs() { return audioStartWallMs; }
    private boolean positionSeen;   // the first position > 0 of this media was announced (tick)
    private volatile long warmUpAtMs;   // the last warmUp() call
    private volatile boolean audioPathPrimed;   // warmUp()'s dry run: once per process

    // ---- snapshots (any thread) ----
    private volatile int state = STATE_IDLE;
    private volatile long positionMs;
    private volatile long durationMs;
    private volatile int bufferedPercent;
    private volatile boolean playing;
    private volatile boolean firstFrame;
    private volatile String errorString = "";
    private volatile boolean errorBeforeFirstFrame;
    private volatile int videoWidth;
    private volatile int videoHeight;
    private volatile float pixelRatio = 1f;
    private volatile float frameRate;
    private volatile int tracksVersion;
    private volatile String tracksJson = emptyTracksJson();
    private volatile boolean tracksPublished;
    private volatile int cueVersion;
    private volatile String cueText = "";
    private volatile String statsJson = "{}";
    private volatile int bitrateKbps;
    private final AtomicLong bytesLoaded = new AtomicLong();
    private final AtomicInteger httpOpens = new AtomicInteger();
    private volatile boolean nativeAvailable = true;
    // The last detach (setVideoView(null)), from the request to the Surface being free (EVENT_SURFACE_RELEASED).
    private volatile long lastDetachMs = -1;
    // open() calls not yet run on the exo thread. While one is pending, the snapshot already
    // describes the NEW media (open() resets it on the caller's thread) and nothing the OLD one still
    // reports - a state, a duration, a first frame, tracks, an error, a cue - may overwrite it.
    // Without this, a switch of episode mid-playback could hand the C++ side the previous file's
    // duration as the new one's, which is what fires QML's resume seek and dub restore.
    private final Object snapLock = new Object();
    private volatile int pendingOpens;

    private static final class TrackRef {
        final TrackGroup group;
        final int index;

        TrackRef(TrackGroup group, int index) {
            this.group = group;
            this.index = index;
        }
    }

    private UmpExoPlayer(Context context) {
        this.context = context;
        thread = new HandlerThread("ump-exo");
        thread.start();
        handler = new Handler(thread.getLooper());
        codecSelector = new UmpCodecSelector(aviStats, log);
        // On the exo thread, not here: get() runs on Qt's GUI thread, and UmpExtractorsFactory's
        // DefaultExtractorsFactory has a class initialiser (extension lookups by reflection) that the sampler
        // caught there (STALL JAVA … DefaultExtractorsFactory.<clinit>, 03.11.2026). Posted first, so it is in
        // place before any open() the looper runs after it.
        handler.post(() -> extractorsFactory = new UmpExtractorsFactory(aviStats));
        loadErrorPolicy = new UmpLoadErrorPolicy(log);
        aviStats.setLogSink(log::add);
    }

    // =====================================================================================
    // Public API (any thread)
    // =====================================================================================

    /**
     * The TV video plane (UmpVout.getVideoView()); null clears the video output. The player follows
     * the SurfaceHolder: the surface can be created and destroyed under it (app backgrounded, plane
     * handed to libVLC) and playback survives. Both return at once: the work is posted to the exo
     * thread. A detach reports itself with EVENT_SURFACE_RELEASED once the Surface is free.
     */
    public void setVideoView(@Nullable SurfaceView view) {
        if (view != null) {
            handler.post(() -> attachView(view));
            return;
        }
        // Detaching used to wait here for up to 1 s - on Qt's GUI thread, at every player exit (one
        // of the UI stalls in tv_debug.log, perf-audit P4). A Surface still takes one producer at a
        // time, but whoever claims the plane next is now queued BEHIND this on the exo thread instead:
        // ExoPlayer's own next attach by the looper's order, libVLC's claim through
        // afterSurfaceReleased() (UmpVout.claimForVlc), so nothing has to block for it.
        final long requestedAt = SystemClock.elapsedRealtime();
        handler.post(() -> {
            final boolean hadView = videoView != null;
            attachView(null);   // clearVideoSurface() blocks this thread until the codec has let go
            if (hadView) {
                lastDetachMs = SystemClock.elapsedRealtime() - requestedAt;
                fire(EVENT_SURFACE_RELEASED);
            }
        });
    }

    /**
     * Runs `r` on the exo thread once every detach requested (from the same thread) before this call
     * has run, i.e. once ExoPlayer no longer holds the video Surface: the looper is FIFO and a detach
     * only returns when ExoPlayer has let go. Straight away, on the caller's thread, when there is no
     * engine at all. UmpVout.claimForVlc queues libVLC's claim of the plane this way.
     */
    public static void afterSurfaceReleased(Runnable r) {
        UmpExoPlayer p;
        synchronized (UmpExoPlayer.class) {
            p = sInstance;
        }
        if (p == null || !p.handler.post(r)) {
            r.run();
        }
    }

    /** How long the last detach took from the request to the Surface being free, in ms (-1: none yet). */
    public long getLastDetachMs() {
        return lastDetachMs;
    }

    /**
     * Readies the engine for an open that is about to come: the music player calls it while the gateway
     * is still resolving the first track's link (~3 s). The first song after an app start went from link
     * to sound in 1.9 s against 0.5-0.9 s for the songs after it (tv_debug.log 19.10): ExoPlayer was
     * built on that open, and Media3's audio path, the opus decoder, the AudioTrack and Java's TLS were
     * all used for the first time in the process. Here, off the critical path:
     *  - the player itself (ensurePlayer), on the exo thread;
     *  - once per process, a dry run of the audio path: a throwaway ExoPlayer on its own thread plays
     *    the bundled silent opus/WebM at volume 0 and is released as soon as its sound runs;
     *  - a connection to each googlevideo host recent media came from, left in the HttpURLConnection
     *    pool that DefaultHttpDataSource takes its sockets from (generate_204: an empty answer).
     * Repeating it is cheap: only the connections are made again. Never fails the media playing now.
     */
    public void warmUp() {
        warmUpAtMs = SystemClock.elapsedRealtime();
        handler.post(() -> {
            if (player != null) return;
            long t0 = SystemClock.elapsedRealtime();
            try {
                ensurePlayer();
                log.info("warm-up: player built in " + (SystemClock.elapsedRealtime() - t0) + " ms");
            } catch (RuntimeException e) {
                log.warn("warm-up: player not built: " + ErrorText.describe(e));   // open() tries again
            }
        });
        if (!audioPathPrimed) {
            audioPathPrimed = true;
            primeAudioPath();
        }
        // Off the caller's (Qt GUI) thread from the start: the host list is a preferences file read.
        Thread starter = new Thread(() -> {
            for (String host : recentHosts()) {
                Thread t = new Thread(() -> preconnect(host), "ump-exo-preconnect");
                t.setDaemon(true);
                t.start();
            }
        }, "ump-exo-preconnect");
        starter.setDaemon(true);
        starter.start();
    }

    public void open(String url, @Nullable String userAgent, @Nullable String referer,
                     @Nullable String[] subtitleUrls, long startMs, @Nullable String optionsJson) {
        final String[] subs = subtitleUrls == null ? new String[0] : subtitleUrls.clone();
        synchronized (snapLock) {
            pendingOpens++;
            state = STATE_OPENING;
            positionMs = Math.max(0, startMs);
            durationMs = 0;
            bufferedPercent = 0;
            playing = false;
            firstFrame = false;
            errorString = "";
            errorBeforeFirstFrame = false;
            // …and the picture: the C++ side letterboxes the plane by these, and the previous
            // file's aspect was applied to the new one until its first frame (720x400 -> 1080p).
            videoWidth = 0;
            videoHeight = 0;
            pixelRatio = 1f;
            frameRate = 0;
            tracksJson = emptyTracksJson();
            tracksVersion++;
            cueText = "";
            cueVersion++;
        }
        handler.post(() -> {
            synchronized (snapLock) {
                pendingOpens--;
            }
            guarded("open", () -> openInternal(url, userAgent, referer, subs, startMs, optionsJson));
        });
    }

    public void play() {
        handler.post(() -> {
            if (directMode) {
                directPaused = false;
                if (direct != null) direct.setPaused(false);
                tick();
                return;
            }
            ExoPlayer p = player;
            if (p == null) return;
            if (p.getPlaybackState() == Player.STATE_ENDED) p.seekTo(0);
            p.setPlayWhenReady(true);
            tick();
        });
    }

    public void pause() {
        handler.post(() -> {
            if (directMode) {
                directPaused = true;
                if (direct != null) direct.setPaused(true);
            } else if (player != null) {
                player.setPlayWhenReady(false);
            }
            tick();
        });
    }

    /** Stops playback and forgets the media; the instance and its thread stay. */
    public void stop() {
        handler.post(this::stopInternal);
    }

    public void seekTo(long positionMs) {
        handler.post(() -> guarded("seek", () -> {
            ExoPlayer p = player;
            if (p == null) return;
            long target = Math.max(0, positionMs);
            if (errorState && errorBeforeFirstFrame) {
                // This media never showed a picture here (no decoder for its video, or it failed to
                // open): that is the C++ side's cue to hand it to libVLC, and a seek must not paper
                // over it. The QML's resume seek arrives with the first duration - i.e. right after
                // the "no decoder" verdict - and used to clear it, leaving an audio-less, picture-less
                // player paused at the resume point forever (emulator, Desperate Housewives s07e06).
                tick();
                return;
            }
            if (errorState || p.getPlayerError() != null) {
                // A seek is also the QML's way to kick a stalled stream: re-open it there.
                clearError();
                p.seekTo(target);
                p.prepare();
            } else {
                p.seekTo(target);
            }
            tick();
        }));
    }

    public void setRate(float r) {
        handler.post(() -> {
            rate = Math.max(0.25f, Math.min(4f, r));
            if (player != null) player.setPlaybackParameters(new PlaybackParameters(rate));
        });
    }

    /** 0..125; above 100 is a software boost (the red HUD). */
    public void setVolume(int volume0to125) {
        handler.post(() -> {
            volume = Math.max(0, Math.min(125, volume0to125));
            applyVolume();
        });
    }

    /** Positive = audio later. Clamped to +-1000 ms. Applies live. */
    public void setAudioDelayMs(int ms) {
        handler.post(() -> {
            audioDelayMs = Math.max(-1000, Math.min(1000, ms));
            if (renderersFactory != null && renderersFactory.audioSink() != null) {
                renderersFactory.audioSink().setDelayMs(audioDelayMs);
            }
        });
    }

    public void setNormalize(boolean on) {
        handler.post(() -> {
            normalize = on;
            processor.setNormalize(on);
        });
    }

    public void selectAudio(String trackId) {
        handler.post(() -> guarded("select audio", () -> selectTrack(C.TRACK_TYPE_AUDIO, trackId)));
    }

    /** "" = subtitles off. */
    public void selectSubtitle(String trackId) {
        handler.post(() -> guarded("select subtitle",
                () -> selectTrack(C.TRACK_TYPE_TEXT, trackId == null ? "" : trackId)));
    }

    /** 0 fit/aspect, 1 fill (crop), 2 stretch - see the class comment of the contract. */
    public void setScalingMode(int mode) {
        handler.post(() -> {
            scalingMode = mode;
            if (player != null) player.setVideoScalingMode(scalingModeFor(mode));
        });
    }

    public int getState() {
        return state;
    }

    public long getPositionMs() {
        return positionMs;
    }

    public long getDurationMs() {
        return durationMs;
    }

    public int getBufferedPercent() {
        return bufferedPercent;
    }

    public boolean isPlaying() {
        return playing;
    }

    public boolean hasRenderedFirstFrame() {
        return firstFrame;
    }

    public String getErrorString() {
        return errorString;
    }

    public boolean isErrorBeforeFirstFrame() {
        return errorBeforeFirstFrame;
    }

    public int getVideoWidth() {
        return videoWidth;
    }

    public int getVideoHeight() {
        return videoHeight;
    }

    public float getPixelWidthHeightRatio() {
        return pixelRatio;
    }

    public float getFrameRate() {
        return frameRate;
    }

    public int getTracksVersion() {
        return tracksVersion;
    }

    public String getTracksJson() {
        return tracksJson;
    }

    public int getCueVersion() {
        return cueVersion;
    }

    public String getCueText() {
        return cueText;
    }

    public String getStatsJson() {
        return statsJson;
    }

    public int getLoadErrors() {
        return pendingOpens > 0 ? 0 : loadErrorPolicy.loadErrors();
    }

    public String drainLog() {
        return log.drain();
    }

    /** Tests only: releases the player and the thread; get() builds a new instance afterwards. */
    public void release() {
        synchronized (UmpExoPlayer.class) {
            if (sInstance == this) sInstance = null;
        }
        handler.post(() -> {
            stopDirect();
            detachView();
            if (player != null) {
                player.release();
                player = null;
            }
            active = false;
            thread.quitSafely();
        });
    }

    // Java -> C++ (bound by name: Java_org_umediaplus_UmpExoPlayer_nativeEvent).
    private static native void nativeEvent(int kind);

    // =====================================================================================
    // Exo thread
    // =====================================================================================

    private void fire(int kind) {
        if (!nativeAvailable) return;
        try {
            nativeEvent(kind);
        } catch (UnsatisfiedLinkError e) {
            nativeAvailable = false;
            log.info("no native event receiver (" + e.getMessage() + ") - events off, getters only");
        }
    }

    /**
     * Runs a body on the exo thread. A RuntimeException escaping a Handler callback or a
     * Player.Listener ends the "ump-exo" thread and, through Android's default handler, the whole
     * app - "UmediaPlus has stopped", again on every try of the same file, with nothing pinning it
     * to libVLC. Whatever a Media3 call or our own code throws here becomes an error instead.
     */
    private void guarded(String what, Runnable body) {
        try {
            body.run();
        } catch (RuntimeException e) {
            onInternalError(what, e);
        }
    }

    private String lastInternalError = "";

    private void onInternalError(String what, RuntimeException e) {
        String desc = what + ": " + ErrorText.describe(e);
        if (!desc.equals(lastInternalError)) {   // the 100 ms tick must not flood the log
            lastInternalError = desc;
            log.error("unexpected " + desc);
        }
        if (pendingOpens > 0) return;   // the previous media's; the pending open replaces it
        // A failed open is always reported (it may have thrown before clearing the previous error).
        if (!"open".equals(what) && (!active || errorState)) return;   // no media / already reported
        if (firstFrame) {
            // The media plays (a cue, a size or a track event went wrong): keep it playing - a
            // stopped film is worse than a missed subtitle line. The log line above has the cause.
            return;
        }
        // No picture yet: an error before the first frame, which the C++ side answers with libVLC
        // (not an ERROR_CODE_IO_* code, so the file is pinned there - it failed in this engine).
        failBeforeFirstFrame("ERROR_CODE_FAILED_RUNTIME_CHECK: " + desc);
    }

    /** Stops the player and reports an error before the first frame (the C++ side falls back). */
    private void failBeforeFirstFrame(String error) {
        ExoPlayer p = player;
        if (p != null) {
            try {
                p.stop();   // the previous media may still be set on the player: silence it
            } catch (RuntimeException ignored) {
                // Already failing; the error below is what matters.
            }
        }
        active = false;
        errorState = true;
        errorBeforeFirstFrame = true;
        errorString = error;
        log.error("before first frame: " + error);
        fire(EVENT_ERROR);
        publishState(STATE_ERROR);
    }

    private static final class UmpLoadControl extends DefaultLoadControl {
        static final String YOUTUBE_VIDEO = "youtube-video-";
        private final Timeline.Period period = new Timeline.Period();
        private final Timeline.Window window = new Timeline.Window();

        UmpLoadControl() {
            super(new DefaultAllocator(true, C.DEFAULT_BUFFER_SEGMENT_SIZE),
                    30_000, 30_000, 120_000, 120_000, 2_500, 2_500, 5_000, 5_000,
                    48 * 1024 * 1024, false, false, DEFAULT_BACK_BUFFER_DURATION_MS,
                    DEFAULT_RETAIN_BACK_BUFFER_FROM_KEYFRAME);
        }

        @Override public boolean shouldStartPlayback(LoadControl.Parameters parameters) {
            if (super.shouldStartPlayback(parameters)) return true;
            if (parameters.rebuffering || Util.getPlayoutDurationForMediaDuration(
                    parameters.bufferedDurationUs, parameters.playbackSpeed) < 1_200_000) return false;
            int periodIndex = parameters.timeline.getIndexOfPeriod(parameters.mediaPeriodId.periodUid);
            if (periodIndex == C.INDEX_UNSET) return false;
            int windowIndex = parameters.timeline.getPeriod(periodIndex, period).windowIndex;
            return parameters.timeline.getWindow(windowIndex, window).mediaItem.mediaId.startsWith(YOUTUBE_VIDEO);
        }
    }

    private void ensurePlayer() {
        if (player != null) {
            return;
        }
        renderersFactory = new UmpRenderersFactory(context, processor, codecSelector, log);
        trackSelector = new DefaultTrackSelector(context);
        // Buffer sized for a 32-bit TV box: ExoPlayer's allocator lives on the Java heap.
        //  - 30 s minimum: an XviD .avi peaks at 9-12 Mbit/s for a second against a 1.3 Mbit/s
        //    average, a 1080p .mkv runs 7-10 Mbit/s; 30 s rides out Wi-Fi dips and CDN stalls
        //    (libVLC's 3 s network cache was measured losing frames on every burst).
        //  - 120 s maximum, but capped at 48 MB, which binds first for 1080p (about 40-55 s at
        //    7-10 Mbit/s) and leaves room on a heap of 192-256 MB; a 1.3 Mbit/s .avi gets its
        //    full 120 s in ~20 MB.
        //  - size is NOT subordinate to time (prioritizeTimeOverSizeThresholds=false): the cap is
        //    a memory guarantee, not a hint.
        //  - 2.5 s to start (1.2 s for split YouTube video), 5 s after a rebuffer.
        ExoPlayer p = new ExoPlayer.Builder(context, renderersFactory)
                .setLooper(thread.getLooper())
                .setTrackSelector(trackSelector)
                .setLoadControl(new UmpLoadControl())
                .setHandleAudioBecomingNoisy(false)
                .build();
        p.addListener(playerListener);
        p.addAnalyticsListener(analyticsListener);
        p.setVideoFrameMetadataListener(frameRateProbe);
        p.setVideoChangeFrameRateStrategy(C.VIDEO_CHANGE_FRAME_RATE_STRATEGY_ONLY_IF_SEAMLESS);
        p.setVideoScalingMode(scalingModeFor(scalingMode));
        player = p;
        if (currentSurface != null && currentSurface.isValid()) {
            p.setVideoSurface(currentSurface);
        }
        if (renderersFactory.audioSink() != null) {
            renderersFactory.audioSink().setDelayMs(audioDelayMs);
        }
        log.module("ExoPlayer " + androidx.media3.common.MediaLibraryInfo.VERSION
                + ", FFmpeg MPEG-4 " + (Mpeg4FfmpegVideoRenderer.isAvailable() ? "available"
                : "unavailable: " + Mpeg4FfmpegVideoRenderer.unavailableReason())
                + ", " + Build.MODEL + " API " + Build.VERSION.SDK_INT);
    }

    // ---- warm-up (warmUp) ------------------------------------------------------------------

    private void primeAudioPath() {
        // The primer starts on its own thread once that thread's looper exists (onLooperPrepared). Asking
        // getLooper() here made the caller - Qt's GUI thread, through warmUp() - wait for the thread to come
        // up (the sampler's STALL JAVA … HandlerThread.getLooper → Object.wait, 03.11.2026).
        HandlerThread t = new HandlerThread("ump-exo-warm") {
            @Override
            protected void onLooperPrepared() {
                Handler h = new Handler(getLooper());
                h.post(() -> new AudioPrimer(this, h).start());
            }
        };
        t.start();
    }

    /**
     * warmUp()'s dry run: WARM_ASSET played once, muted, through fresh instances of the player's own
     * renderers, codec selector and extractors (with a log nobody drains: their warnings are the
     * player's, logged already), released at its first sound. What it took is what the first open in
     * the process no longer pays. Everything here runs on the primer's own thread.
     */
    private final class AudioPrimer implements AnalyticsListener {
        private final HandlerThread thread;
        private final Handler h;
        private final long startMs = SystemClock.elapsedRealtime();
        @Nullable private ExoPlayer p;
        private String decoder = "";
        private long decoderInitMs = -1;
        private boolean done;

        AudioPrimer(HandlerThread thread, Handler h) {
            this.thread = thread;
            this.h = h;
        }

        void start() {
            try {
                EngineLog quiet = new EngineLog();
                AviStats stats = new AviStats();
                ExoPlayer x = new ExoPlayer.Builder(context, new UmpRenderersFactory(context,
                        new GainNormalizeProcessor(), new UmpCodecSelector(stats, quiet), quiet))
                        .setLooper(thread.getLooper())
                        .setMediaSourceFactory(new DefaultMediaSourceFactory(
                                new DefaultDataSource.Factory(context), new UmpExtractorsFactory(stats)))
                        .build();
                p = x;
                x.addAnalyticsListener(this);
                x.setVolume(0f);
                x.setMediaItem(MediaItem.fromUri(WARM_ASSET));
                x.setPlayWhenReady(true);
                x.prepare();
                h.postDelayed(() -> finish("timed out"), 5000);
            } catch (RuntimeException e) {
                finish("failed: " + ErrorText.describe(e));
            }
        }

        @Override
        public void onAudioDecoderInitialized(EventTime eventTime, String decoderName,
                                              long initializedTimestampMs, long initializationDurationMs) {
            decoder = decoderName;
            decoderInitMs = initializationDurationMs;
        }

        // finish() releases the player: posted, never from inside the player's own callback.
        @Override
        public void onAudioPositionAdvancing(EventTime eventTime, long playoutStartSystemTimeMs) {
            h.post(() -> finish("sound"));
        }

        @Override
        public void onPlaybackStateChanged(EventTime eventTime, int state) {
            if (state == Player.STATE_ENDED) h.post(() -> finish("ended"));
        }

        @Override
        public void onPlayerError(EventTime eventTime, PlaybackException error) {
            String code = error.getErrorCodeName();
            h.post(() -> finish("error " + code));
        }

        private void finish(String how) {
            if (done) return;
            done = true;
            long tookMs = SystemClock.elapsedRealtime() - startMs;
            ExoPlayer x = p;
            p = null;
            if (x != null) {
                try {
                    x.release();
                } catch (RuntimeException ignored) {
                    // A throwaway player: nothing depends on its release.
                }
            }
            log.info("warm-up: audio path primed (" + how + ") in " + tookMs + " ms"
                    + (decoder.isEmpty() ? "" : ", decoder \"" + decoder + "\" init " + decoderInitMs + " ms")
                    + ", released in " + (SystemClock.elapsedRealtime() - startMs - tookMs) + " ms");
            thread.quitSafely();
        }
    }

    /** One HTTPS round trip to a googlevideo host; its socket stays pooled for the media's own GET. */
    private void preconnect(String host) {
        long t0 = SystemClock.elapsedRealtime();
        try {
            HttpURLConnection c = (HttpURLConnection) new URL("https://" + host + "/generate_204").openConnection();
            c.setConnectTimeout(3000);
            c.setReadTimeout(3000);
            c.setRequestProperty("User-Agent", DEFAULT_UA);
            int code = c.getResponseCode();
            // Read to the end and close the stream, never disconnect(): a fully read response hands the
            // socket back to the pool, disconnect() would close it.
            InputStream in = code >= 400 ? c.getErrorStream() : c.getInputStream();
            if (in != null) {
                byte[] buf = new byte[512];
                while (in.read(buf) != -1) {
                    // drain
                }
                in.close();
            }
            log.info("warm-up: " + host + " connected in " + (SystemClock.elapsedRealtime() - t0)
                    + " ms (HTTP " + code + ")");
        } catch (IOException | RuntimeException e) {
            log.info("warm-up: " + host + " not reached in " + (SystemClock.elapsedRealtime() - t0) + " ms: "
                    + e.getClass().getSimpleName());
        }
    }

    private SharedPreferences warmPrefs() {
        return context.getSharedPreferences(WARM_PREFS, Context.MODE_PRIVATE);
    }

    /** The googlevideo hosts of the last media, newest first (warmUp connects to them). */
    private String[] recentHosts() {
        String s = warmPrefs().getString(WARM_HOSTS_KEY, "");
        return s == null || s.isEmpty() ? new String[0] : s.split(",");
    }

    /** Runs inside open(): whatever goes wrong here costs the next warm-up a host, never this media. */
    private void rememberHost(String url) {
        try {
            String host = Uri.parse(url).getHost();
            if (host == null || !host.endsWith(".googlevideo.com")) return;
            String[] old = recentHosts();
            if (old.length > 0 && old[0].equals(host)) return;
            StringBuilder sb = new StringBuilder(host);
            int n = 1;
            for (String h : old) {
                if (n >= WARM_HOSTS_MAX) break;
                if (h.isEmpty() || h.equals(host)) continue;
                sb.append(',').append(h);
                n++;
            }
            warmPrefs().edit().putString(WARM_HOSTS_KEY, sb.toString()).apply();
        } catch (RuntimeException e) {
            log.warn("warm-up: host not remembered: " + ErrorText.describe(e));
        }
    }

    /** "+N" ms after this media's open, "-" for a step it has not reached. */
    private String sinceOpen(long atMs) {
        return atMs > 0 ? "+" + (atMs - openedAtMs) : "-";
    }

    private void openInternal(String url, @Nullable String userAgent, @Nullable String referer,
                              String[] subtitleUrls, long startMs, @Nullable String optionsJson) {
        JSONObject opts = parse(optionsJson);
        boolean passthrough = opts.optBoolean("passthrough", false);
        debug = opts.optBoolean("debug", false);
        if (opts.has("rate")) rate = (float) Math.max(0.25, Math.min(4.0, opts.optDouble("rate", 1.0)));
        if (opts.has("volume")) volume = Math.max(0, Math.min(125, opts.optInt("volume", 100)));
        if (opts.has("audioDelayMs")) audioDelayMs = Math.max(-1000, Math.min(1000, opts.optInt("audioDelayMs", 0)));
        if (opts.has("normalize")) normalize = opts.optBoolean("normalize", false);
        if (opts.has("scalingMode")) scalingMode = opts.optInt("scalingMode", 0);
        JSONObject hints = opts.optJSONObject("hints");

        stopDirect();   // the plane is ExoPlayer's again, whatever this open turns out to be
        ensurePlayer();
        ExoPlayer p = player;
        if (p == null) return;
        if (url == null || url.isEmpty()) {
            failBeforeFirstFrame("ERROR_CODE_IO_UNSPECIFIED: empty URL");
            return;
        }

        mediaGeneration++;
        openedAtMs = SystemClock.elapsedRealtime();
        netAtMs = 0;
        tracksAtMs = 0;
        audioDecoderAtMs = 0;
        audioDecoderInitMs = -1;
        videoDecoderAtMs = 0;
        videoDecoderInitMs = -1;
        openStartMs = Math.max(0, startMs);
        readyAtMs = 0;
        soundLogged = false;
        audioStartWallMs = 0;
        positionSeen = false;
        loadErrorPolicy.onOpen(openedAtMs);
        lastW = 0;   // the size event must fire for this media even when it matches the last one's
        lastH = 0;
        active = true;
        aviStats.reset();
        aviStats.setHintAsp(hints != null && hints.optBoolean("bframes", false));
        codecSelector.resetLogOnce();
        // Diagnostics only: let Android's Simple-Profile software MPEG-4 decoder try ASP anyway.
        codecSelector.setAllowSoftwareAsp(opts.optBoolean("mpeg4SoftwareAsp", false));
        clearError();
        errorBeforeFirstFrame = false;
        firstFrame = false;
        defaultSelectionApplied = false;
        tracksPublished = false;
        bitmapCueWarned = false;
        reprepareCount = 0;
        lastReprepareAtMs = 0;
        trackIds.clear();
        videoDecoderName = "";
        audioDecoderName = "";
        videoHw = false;
        videoFormat = null;
        frameRate = 0;
        frameRateProbe.reset();
        durationMs = 0;
        positionMs = Math.max(0, startMs);
        // Per-media statistics from here on (see mediaBase), published at once so nobody reads the
        // previous media's totals as this one's.
        System.arraycopy(instanceTotals(p), 0, mediaBase, 0, mediaBase.length);
        lastRateBytes = 0;
        lastRateAtMs = 0;
        lastDroppedForBurst = 0;
        updateStats(p);
        publishTracks(emptyTracksJson());
        setCue("");

        String liveUrl = directSkip ? null : directUrlFor(url);
        directSkip = false;
        if (liveUrl != null) {
            // Nothing of ExoPlayer on the plane: the decoder of the media before this one lets go here.
            p.stop();
            p.clearMediaItems();
            p.clearVideoSurface();
            surfaceLent = true;
            directMode = true;
            directUrl = liveUrl;
            dUrl = url;
            dUserAgent = userAgent;
            dReferer = referer;
            dSubs = subtitleUrls;
            dStartMs = startMs;
            dOptions = optionsJson;
            directPaused = false;
            directEnded = false;
            directReported = false;
            directNoEngineSinceMs = 0;
            java.util.Arrays.fill(directBase, 0);
            lanLiveOpen = false;
            liveCatchingUp = false;
            log.info("open direct " + shortUrl(liveUrl) + " (asked for " + shortUrl(url) + ")");
            startDirectEngine();
            handler.removeCallbacks(tickRunnable);
            handler.post(tickRunnable);
            return;
        }

        // A live HLS from the LAN (Трой 3D: the gateway's /show/kv3d/, 0.5 s segments, shown 1.6 s behind
        // the PC) is useless 15 s late: a request that hangs there errors after 3-4 s and the load error
        // policy retries it in 0.5 s, instead of a silent wait for the 30 s no-picture watchdog and
        // libVLC, which holds a live HLS 15 s behind.
        boolean lanLive = isLanLiveHls(url);
        lanLiveOpen = lanLive;
        liveCatchingUp = false;
        DefaultHttpDataSource.Factory http = new DefaultHttpDataSource.Factory()
                .setUserAgent(userAgent != null && !userAgent.isEmpty() ? userAgent : DEFAULT_UA)
                .setAllowCrossProtocolRedirects(true)
                .setConnectTimeoutMs(lanLive ? 3_000 : 10_000)
                .setReadTimeoutMs(lanLive ? 4_000 : 15_000)
                .setTransferListener(transferListener);
        if (referer != null && !referer.isEmpty()) {
            http.setDefaultRequestProperties(Collections.singletonMap("Referer", referer));
        }
        DataSource.Factory dataSourceFactory = new DefaultDataSource.Factory(context, http);
        DefaultMediaSourceFactory sourceFactory =
                new DefaultMediaSourceFactory(dataSourceFactory,
                        extractorsFactory != null ? extractorsFactory : (extractorsFactory = new UmpExtractorsFactory(aviStats)))
                        .setLoadErrorHandlingPolicy(loadErrorPolicy);

        String audioUrl = opts.optString("audioUrl", "");
        Uri videoUri = Uri.parse(url);
        String host = videoUri.getHost();
        boolean youtubeVideo = !audioUrl.isEmpty() && host != null && host.endsWith(".googlevideo.com");
        String mediaId = (youtubeVideo ? UmpLoadControl.YOUTUBE_VIDEO : "m") + mediaGeneration;
        MediaItem.Builder item = new MediaItem.Builder().setUri(videoUri).setMediaId(mediaId);
        if (subtitleUrls.length > 0) {
            List<MediaItem.SubtitleConfiguration> subs = new ArrayList<>();
            for (int i = 0; i < subtitleUrls.length; i++) {
                String u = subtitleUrls[i];
                if (u == null || u.isEmpty()) continue;
                String mime = subtitleMime(u);
                if (mime == null) {
                    // MicroDVD / VobSub .sub (+ .idx): Media3 has no parser for them as sidecars; parsed
                    // as SubRip they were a menu entry that never showed a line.
                    log.warn("sidecar subtitle " + shortUrl(u) + " skipped: no parser for this format");
                    continue;
                }
                // No label: TrackNamer then names it "Track N" (N counted after the embedded text
                // tracks - sidecars come last in the period), as libVLC names a subtitle slave. The
                // saved per-show subtitle and the history are keyed by that name; the file name as
                // label ("Show.S01E02.ru") matched nothing saved under libVLC.
                subs.add(new MediaItem.SubtitleConfiguration.Builder(Uri.parse(u))
                        .setMimeType(mime)
                        .setSelectionFlags(0)
                        .setId("sidecar" + i)
                        .build());
            }
            item.setSubtitleConfigurations(subs);
        }
        // A picture-only file with its sound apart (a YouTube clip's 1080p, docs/24 «Клип»): both are plain
        // progressive files, played side by side as one media.
        MediaSource source;
        try {
            source = sourceFactory.createMediaSource(item.build());
            if (!audioUrl.isEmpty()) {
                MediaSource sound = sourceFactory.createMediaSource(
                        new MediaItem.Builder().setUri(audioUrl).setMediaId("m" + mediaGeneration + "a").build());
                source = new MergingMediaSource(source, sound);
            }
        } catch (IllegalStateException | IllegalArgumentException e) {
            // An .mpd/.ism URL or rtsp:// makes DefaultMediaSourceFactory load the DASH/SmoothStreaming/
            // RTSP module by reflection, and none is in this APK (build.gradle has media3-exoplayer and,
            // since APK 80, -hls for Трой 3D): ClassNotFoundException wrapped in IllegalStateException.
            // Not an ERROR_CODE_IO_* code, so the C++ side pins the URL to libVLC, which plays it.
            Throwable c = e.getCause() != null ? e.getCause() : e;
            failBeforeFirstFrame("ERROR_CODE_PARSING_CONTAINER_UNSUPPORTED: streaming manifest/RTSP "
                    + "not in this build: " + shortUrl(url) + " (" + c.getClass().getSimpleName() + ": "
                    + c.getMessage() + ")");
            return;
        }

        DefaultTrackSelector ts = trackSelector;
        if (ts != null) {
            ts.setParameters(ts.buildUponParameters()
                    .clearOverrides()
                    .setTrackTypeDisabled(C.TRACK_TYPE_TEXT, false)
                    .setTrackTypeDisabled(C.TRACK_TYPE_AUDIO, false));
        }
        // "startOnKeyframe" (the screensaver: any moment of its piece will do): seeks land on the nearest key
        // frame instead of decoding every frame from the one before (VP9 4K's key frames are ~5 s apart: 315
        // frames decoded and thrown away before the first one shown, 5.4 s on the TV, 03.11.2026 18:08). Every
        // other media keeps exact positions — a resume, a ±10 s jump. Set per open: the player is shared.
        startOnKeyframe = opts.optBoolean("startOnKeyframe", false);
        // PREVIOUS_SYNC: the key frame the open already loads from (the extractor starts at the sync sample
        // before the position) - the re-seek below then stays inside the loaded data; CLOSEST_SYNC could pick
        // the next one and throw that load away (emulator: +140 ms to the first frame).
        p.setSeekParameters(startOnKeyframe ? SeekParameters.PREVIOUS_SYNC : SeekParameters.DEFAULT);
        pendingKeyframeStartMs = startOnKeyframe && startMs > 0 ? startMs : 0;
        // No resume point: the media's default position — 0 for a file, the live edge minus the playlist's
        // HOLD-BACK for a live stream (Трой 3D). An explicit 0 would start a live HLS at its window's oldest
        // segment, seconds behind what the PC is drawing.
        if (startMs > 0) p.setMediaSource(source, startMs);
        else p.setMediaSource(source, true);
        p.setPlaybackParameters(new PlaybackParameters(rate));
        applyVolume();
        processor.setNormalize(normalize);
        if (renderersFactory != null && renderersFactory.audioSink() != null) {
            renderersFactory.audioSink().setDelayMs(audioDelayMs);
            renderersFactory.audioSink().setAllowEncoded(passthrough);
        }
        p.setVideoScalingMode(scalingModeFor(scalingMode));
        p.setPlayWhenReady(true);
        p.prepare();
        rememberHost(url);
        log.info("open " + shortUrl(url) + " at " + startMs + " ms"
                + (audioUrl.isEmpty() ? "" : " + sound " + shortUrl(audioUrl)) + (subtitleUrls.length > 0
                ? " + " + subtitleUrls.length + " subtitle file(s)" : "")
                + (hints != null && hints.length() > 0 ? " hints " + hints : "")
                + (passthrough ? " passthrough" : "") + (normalize ? " level" : ""));
        handler.removeCallbacks(tickRunnable);
        handler.post(tickRunnable);
    }

    private void stopInternal() {
        stopDirect();
        pendingKeyframeStartMs = 0;
        ExoPlayer p = player;
        if (p != null) {
            p.stop();
            p.clearMediaItems();
        }
        active = false;
        lanLiveOpen = false;
        liveCatchingUp = false;
        handler.removeCallbacks(tickRunnable);
        clearError();
        trackIds.clear();
        publishTracks(emptyTracksJson());
        setCue("");
        durationMs = 0;
        playing = false;
        bufferedPercent = 0;
        publishState(STATE_IDLE);
    }

    private void applyVolume() {
        ExoPlayer p = player;
        if (p != null) p.setVolume(Math.min(volume, 100) / 100f);
        processor.setBoost(volume > 100 ? volume / 100f : 1f);
    }

    private static int scalingModeFor(int mode) {
        return mode == 1 ? C.VIDEO_SCALING_MODE_SCALE_TO_FIT_WITH_CROPPING
                : C.VIDEO_SCALING_MODE_SCALE_TO_FIT;
    }

    // ---- surface -------------------------------------------------------------------------

    private final SurfaceHolder.Callback surfaceCallback = new SurfaceHolder.Callback() {
        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            handler.post(() -> {
                if (holder == videoHolder) setSurface(holder.getSurface());
            });
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
            handler.post(() -> {
                if (holder == videoHolder && currentSurface != holder.getSurface()) {
                    setSurface(holder.getSurface());
                }
            });
        }

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            // The Surface must not be used once this returns: detach synchronously (bounded), as
            // ExoPlayer does itself for a SurfaceHolder on its own application thread.
            CountDownLatch done = new CountDownLatch(1);
            handler.post(() -> {
                if (holder == videoHolder) setSurface(null);
                done.countDown();
            });
            try {
                done.await(1500, TimeUnit.MILLISECONDS);
            } catch (InterruptedException ignored) {
                Thread.currentThread().interrupt();
            }
        }
    };

    private void attachView(@Nullable SurfaceView view) {
        if (view == videoView) {
            if (view != null && videoHolder != null && videoHolder.getSurface() != null
                    && videoHolder.getSurface().isValid() && currentSurface != videoHolder.getSurface()) {
                setSurface(videoHolder.getSurface());
            }
            return;
        }
        detachView();
        videoView = view;
        if (view == null) {
            return;
        }
        SurfaceHolder holder = view.getHolder();
        videoHolder = holder;
        holder.addCallback(surfaceCallback);
        Surface s = holder.getSurface();
        setSurface(s != null && s.isValid() ? s : null);
        log.info("video view attached (surface " + (s != null && s.isValid() ? "ready" : "pending") + ")");
    }

    private void detachView() {
        if (videoHolder != null) {
            videoHolder.removeCallback(surfaceCallback);
        }
        videoHolder = null;
        videoView = null;
        setSurface(null);
    }

    private void setSurface(@Nullable Surface surface) {
        currentSurface = surface;
        if (surfaceLent) {
            // The plane is the direct engine's: another Surface (or none) is another decoder on it.
            UmpLiveDirect e = direct;
            direct = null;
            if (e != null) {
                e.stop();   // returns once the decoder has let go: surfaceDestroyed() waits on this
                directCount(e);
            }
            startDirectEngine();
            return;
        }
        ExoPlayer p = player;
        if (p == null) return;
        if (surface != null) {
            p.setVideoSurface(surface);
        } else {
            p.clearVideoSurface();
        }
    }

    // ---- tracks ----------------------------------------------------------------------------

    private static String emptyTracksJson() {
        return "{\"audio\":[],\"text\":[],\"video\":[]}";
    }

    private void publishTracks(String json) {
        synchronized (snapLock) {
            if (pendingOpens > 0 || json.equals(tracksJson)) return;
            tracksJson = json;
            tracksVersion++;
        }
        fire(EVENT_TRACKS);
    }

    private void onTracks(Tracks tracks) {
        if (pendingOpens > 0) return;   // the previous media's; see pendingOpens
        JSONArray audio = new JSONArray();
        JSONArray text = new JSONArray();
        JSONArray video = new JSONArray();
        trackIds.clear();
        int nAudio = 0, nText = 0, nVideo = 0;
        StringBuilder summary = new StringBuilder();
        List<Tracks.Group> ordered = inContainerOrder(tracks);
        try {
            for (Tracks.Group group : ordered) {
                int type = group.getType();
                for (int i = 0; i < group.length; i++) {
                    Format f = group.getTrackFormat(i);
                    JSONObject o = new JSONObject();
                    String id;
                    if (type == C.TRACK_TYPE_AUDIO || type == C.TRACK_TYPE_TEXT) {
                        int n = type == C.TRACK_TYPE_AUDIO ? ++nAudio : ++nText;
                        id = (type == C.TRACK_TYPE_AUDIO ? "a" : "s") + n;
                        String name = TrackNamer.name(f.label, f.language, n);
                        o.put("id", id);
                        o.put("name", name);
                        o.put("label", f.label == null ? "" : f.label);
                        o.put("lang", f.language == null || "und".equals(f.language) ? "" : f.language);
                        o.put("selected", group.isTrackSelected(i));
                        o.put("supported", group.isTrackSupported(i, true)); // EXCEEDS plays, see checkDecodable
                        o.put("mime", codecMime(f));
                        if (type == C.TRACK_TYPE_AUDIO) {
                            o.put("channels", f.channelCount);
                            o.put("sampleRate", f.sampleRate);
                            audio.put(o);
                        } else {
                            o.put("forced", (f.selectionFlags & C.SELECTION_FLAG_FORCED) != 0);
                            o.put("default", (f.selectionFlags & C.SELECTION_FLAG_DEFAULT) != 0);
                            text.put(o);
                        }
                        summary.append(type == C.TRACK_TYPE_AUDIO ? " | audio " : " | spu ").append(n)
                                .append(": [").append(id).append("] ").append(name).append(" · ")
                                .append(codecMime(f))
                                .append(type == C.TRACK_TYPE_AUDIO ? " " + f.channelCount + "ch " + f.sampleRate + "Hz" : "")
                                .append(group.isTrackSelected(i) ? " *" : "")
                                .append(supportNote(group, i));
                    } else if (type == C.TRACK_TYPE_VIDEO || type == C.TRACK_TYPE_IMAGE) {
                        id = "v" + (++nVideo);
                        o.put("id", id);
                        o.put("mime", f.sampleMimeType == null ? "" : f.sampleMimeType);
                        o.put("width", f.width);
                        o.put("height", f.height);
                        o.put("fps", f.frameRate == Format.NO_VALUE ? 0 : f.frameRate);
                        o.put("codecs", f.codecs == null ? "" : f.codecs);
                        o.put("selected", group.isTrackSelected(i));
                        o.put("supported", group.isTrackSupported(i, true)); // EXCEEDS plays, see checkDecodable
                        video.put(o);
                        summary.append(" | video [").append(id).append("] ").append(f.sampleMimeType)
                                .append(' ').append(f.width).append('x').append(f.height)
                                .append(group.isTrackSelected(i) ? " *" : "")
                                .append(supportNote(group, i));
                    } else {
                        continue;
                    }
                    trackIds.put(id, new TrackRef(group.getMediaTrackGroup(), i));
                }
            }
            JSONObject all = new JSONObject();
            all.put("audio", audio);
            all.put("text", text);
            all.put("video", video);
            publishTracks(all.toString());
        } catch (JSONException e) {
            log.error("tracks json: " + e);
            return;
        }
        if (nAudio + nVideo > 0) {
            if (!tracksPublished) {
                tracksPublished = true;
                log.info("tracks:" + summary);
            }
            if (!defaultSelectionApplied) {
                defaultSelectionApplied = true;
                applyDefaultSelection(ordered);
                checkDecodable(tracks);
            }
        }
    }

    /**
     * tracks.getGroups() in the media period's (container) order. Media3 lists the groups renderer
     * by renderer, so in a file whose AAC/MP3 goes to MediaCodec and whose AC3/DTS goes to FFmpeg
     * (every AC3 + AAC .mkv, every dual-audio MP3 + AC3 .avi on a TV without a Dolby decoder) the
     * MediaCodec one came first: it was named "Track 1" and picked as the default. libVLC numbers in
     * container order (mkv track number, avi strl index) and plays the first/default one there, and
     * the watch history and the per-show dub are keyed by those names - so the Russian dub saved
     * under libVLC matched the English original here, or nothing. The period order is the
     * extractor's track() order, sidecar subtitles last (MergingMediaPeriod).
     */
    @SuppressWarnings("deprecation") // getCurrentTrackGroups: the only public view of the period order in 1.11
    private List<Tracks.Group> inContainerOrder(Tracks tracks) {
        List<Tracks.Group> groups = new ArrayList<>(tracks.getGroups());
        ExoPlayer p = player;
        if (p == null) return groups;
        // onTracksChanged fires after ExoPlayerImpl stored the playback info these Tracks came from,
        // so both hold the same TrackGroup objects (a group not found keeps its place, at the end).
        TrackGroupArray period = p.getCurrentTrackGroups();
        Collections.sort(groups, (a, b) -> Integer.compare(periodIndex(period, a), periodIndex(period, b))); // stable
        return groups;
    }

    /** The tracks log line's support marker: EXCEEDS (declared caps) still plays, in hardware. */
    private static String supportNote(Tracks.Group g, int i) {
        if (g.isTrackSupported(i)) return "";
        return g.isTrackSupported(i, true) ? " (exceeds declared caps)" : " (unsupported)";
    }

    private static int periodIndex(TrackGroupArray period, Tracks.Group g) {
        int i = period.indexOf(g.getMediaTrackGroup());
        return i < 0 ? Integer.MAX_VALUE : i;
    }

    /**
     * ExoPlayer plays a file whose video no renderer can decode as audio-only, and a file whose audio
     * no renderer can decode as a silent film - both without an error. For this app either is a
     * failure before the first frame (the C++ side then retries with libVLC, whose avcodec decodes
     * both): e.g. XviD Advanced Simple on a device whose only MPEG-4 decoder is Android's Simple
     * Profile one (the emulator); WMA in .mkv, ADPCM in .avi.
     * EXCEEDS_CAPABILITIES counts as decodable: DefaultTrackSelector still selects such a track and
     * MediaCodec usually decodes it (declared level/size caps are conservative); if it cannot, that
     * is a decoder error before the first frame, which falls back the same way.
     */
    private void checkDecodable(Tracks tracks) {
        Format unsupported = null;
        boolean videoOk = false;
        Format audioUnsupported = null;
        boolean audioOk = false;
        for (Tracks.Group g : tracks.getGroups()) {
            Format f = g.getTrackFormat(0);
            if (g.getType() == C.TRACK_TYPE_VIDEO) {
                if (MimeTypes.VIDEO_MJPEG.equals(f.sampleMimeType)) continue; // cover art
                if (g.isTrackSupported(0, /* allowExceedsCapabilities= */ true)) videoOk = true;
                else unsupported = f;
            } else if (g.getType() == C.TRACK_TYPE_AUDIO) {
                if (g.isTrackSupported(0, /* allowExceedsCapabilities= */ true)) audioOk = true;
                else if (audioUnsupported == null) audioUnsupported = f;
            }
        }
        String error;
        if (!videoOk && unsupported != null) {
            error = "ERROR_CODE_DECODER_INIT_FAILED: no decoder for " + unsupported.sampleMimeType
                    + " " + unsupported.width + "x" + unsupported.height
                    + (MimeTypes.VIDEO_MP4V.equals(unsupported.sampleMimeType) && aviStats.isMpeg4Asp()
                            ? " (MPEG-4 Advanced Simple)" : "");
        } else if (!audioOk && audioUnsupported != null) {
            error = "ERROR_CODE_DECODER_INIT_FAILED: no decoder for audio " + codecMime(audioUnsupported)
                    + (audioUnsupported.codecs != null ? " (" + audioUnsupported.codecs + ")" : "");
        } else {
            return;
        }
        ExoPlayer p = player;
        // Stop, not just pause: paused, ExoPlayer kept filling its buffer (up to 48 MB of a file it
        // cannot show) while libVLC was about to fetch the same bytes for the fallback.
        if (p != null) p.stop();
        errorState = true;
        errorBeforeFirstFrame = true;
        errorString = error;
        log.error("before first frame: " + errorString);
        fire(EVENT_ERROR);
        tick();
    }

    private static String codecMime(Format f) {
        if (MimeTypes.APPLICATION_MEDIA3_CUES.equals(f.sampleMimeType) && f.codecs != null) {
            return f.codecs; // Subtitles parsed during extraction carry the original MIME here.
        }
        return f.sampleMimeType == null ? "" : f.sampleMimeType;
    }

    /**
     * libVLC's defaults: the audio track the container marks default (else the first one) - not
     * Media3's choice, which prefers the device language and more channels; a subtitle track only
     * when the container marks one forced (else default); otherwise subtitles off; one video track
     * that is not an embedded cover picture. "First" is in container order (groups come from
     * inContainerOrder), as libVLC's is. An EXCEEDS_CAPABILITIES track counts as playable, as it
     * does for DefaultTrackSelector.
     */
    private void applyDefaultSelection(List<Tracks.Group> groups) {
        DefaultTrackSelector ts = trackSelector;
        if (ts == null) return;
        Tracks.Group audioDefault = null, audioFirst = null, textForced = null, textDefault = null;
        Tracks.Group videoPick = null;
        int videoGroups = 0;
        for (Tracks.Group g : groups) {
            if (!g.isTrackSupported(0, /* allowExceedsCapabilities= */ true)) continue;
            Format f = g.getTrackFormat(0);
            switch (g.getType()) {
                case C.TRACK_TYPE_AUDIO:
                    if (audioFirst == null) audioFirst = g;
                    if (audioDefault == null && (f.selectionFlags & C.SELECTION_FLAG_DEFAULT) != 0) {
                        audioDefault = g;
                    }
                    break;
                case C.TRACK_TYPE_TEXT:
                    if (textForced == null && (f.selectionFlags & C.SELECTION_FLAG_FORCED) != 0) {
                        textForced = g;
                    }
                    if (textDefault == null && (f.selectionFlags & C.SELECTION_FLAG_DEFAULT) != 0) {
                        textDefault = g;
                    }
                    break;
                case C.TRACK_TYPE_VIDEO:
                    videoGroups++;
                    if (videoPick == null && !MimeTypes.VIDEO_MJPEG.equals(f.sampleMimeType)
                            && !MimeTypes.IMAGE_JPEG.equals(f.sampleMimeType)) {
                        videoPick = g;
                    }
                    break;
                default:
                    break;
            }
        }
        DefaultTrackSelector.Parameters.Builder b = ts.buildUponParameters();
        Tracks.Group audio = audioDefault != null ? audioDefault : audioFirst;
        if (audio != null) {
            b.setOverrideForType(new TrackSelectionOverride(audio.getMediaTrackGroup(), 0));
        }
        Tracks.Group text = textForced != null ? textForced : textDefault;
        if (text != null) {
            b.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, false)
                    .setOverrideForType(new TrackSelectionOverride(text.getMediaTrackGroup(), 0));
        } else {
            b.setTrackTypeDisabled(C.TRACK_TYPE_TEXT, true);
        }
        if (videoGroups > 1 && videoPick != null) {
            b.setOverrideForType(new TrackSelectionOverride(videoPick.getMediaTrackGroup(), 0));
        }
        ts.setParameters(b);
    }

    private void selectTrack(int type, String id) {
        DefaultTrackSelector ts = trackSelector;
        if (ts == null) return;
        DefaultTrackSelector.Parameters.Builder b = ts.buildUponParameters();
        if (id.isEmpty()) {
            if (type == C.TRACK_TYPE_TEXT) {
                b.clearOverridesOfType(C.TRACK_TYPE_TEXT).setTrackTypeDisabled(C.TRACK_TYPE_TEXT, true);
                ts.setParameters(b);
                setCue("");
                log.info("subtitles off");
            }
            return;
        }
        TrackRef ref = trackIds.get(id);
        if (ref == null) {
            log.warn("select " + (type == C.TRACK_TYPE_AUDIO ? "audio" : "subtitle") + " " + id
                    + ": no such track");
            return;
        }
        b.setTrackTypeDisabled(type, false)
                .setOverrideForType(new TrackSelectionOverride(ref.group, ref.index));
        ts.setParameters(b);
        log.info("select " + (type == C.TRACK_TYPE_AUDIO ? "audio " : "subtitle ") + id);
    }

    // ---- cues ------------------------------------------------------------------------------

    private void setCue(String text) {
        synchronized (snapLock) {
            if (pendingOpens > 0 || text.equals(lastCue)) return;
            lastCue = text;
            cueText = text;
            cueVersion++;
        }
        fire(EVENT_CUES);
    }

    private void onCueGroup(CueGroup group) {
        StringBuilder sb = new StringBuilder();
        boolean bitmap = false;
        for (Cue cue : group.cues) {
            if (cue.text != null && cue.text.length() > 0) {
                if (sb.length() > 0) sb.append('\n');
                sb.append(cue.text.toString());
            } else if (cue.bitmap != null) {
                bitmap = true;
            }
        }
        if (bitmap && !bitmapCueWarned) {
            bitmapCueWarned = true;
            log.warn("bitmap subtitles (PGS) not rendered");
        }
        setCue(sb.toString());
    }

    // ---- errors ----------------------------------------------------------------------------

    private void clearError() {
        errorState = false;
        errorString = "";
    }

    private void onError(PlaybackException e) {
        if (pendingOpens > 0) return;   // the previous media's; openInternal() replaces it anyway
        String desc = e.getErrorCodeName() + ": " + ErrorText.describe(e);
        ExoPlayer p = player;
        boolean decoderError = (e.errorCode >= 4000 && e.errorCode < 5000)
                || (e.errorCode >= 5000 && e.errorCode < 6000)
                || e.errorCode == PlaybackException.ERROR_CODE_FAILED_RUNTIME_CHECK;
        long now = SystemClock.elapsedRealtime();
        if (p != null && firstFrame && decoderError && reprepareCount < 3
                && (lastReprepareAtMs == 0 || now - lastReprepareAtMs > 60_000)) {
            // MediaCodec dies under us after a long standby (21.09 on the TV: configure failed,
            // then 40 minutes of software 1080p). Build it again once, where we were.
            long position = p.getCurrentPosition();
            reprepareCount++;
            lastReprepareAtMs = now;
            log.warn("decoder error, re-preparing at " + position + ": " + desc);
            p.seekTo(position);
            p.prepare();
            return;
        }
        errorState = true;
        errorString = desc;
        errorBeforeFirstFrame = !firstFrame;
        log.error((firstFrame ? "" : "before first frame: ") + desc);
        fire(EVENT_ERROR);
        tick();
    }

    /** "Class: message <- Cause: message", bounded, for log lines and getErrorString(). */
    private static final class ErrorText {
        static String describe(Throwable t) {
            StringBuilder sb = new StringBuilder();
            Throwable c = t;
            for (int depth = 0; c != null && depth < 4; depth++) {
                if (sb.length() > 0) sb.append(" <- ");
                sb.append(c.getClass().getSimpleName());
                if (c.getMessage() != null) sb.append(": ").append(c.getMessage());
                if (c.getCause() == c) break;
                c = c.getCause();
            }
            String s = sb.toString();
            return s.length() > 400 ? s.substring(0, 400) : s;
        }
    }

    // ---- listeners -------------------------------------------------------------------------

    private final Player.Listener playerListener = new Player.Listener() {
        @Override
        public void onPlaybackStateChanged(int playbackState) {
            if (playbackState == Player.STATE_READY && readyAtMs == 0 && active) {
                readyAtMs = SystemClock.elapsedRealtime();
            }
            tick();
        }

        @Override
        public void onPlayWhenReadyChanged(boolean playWhenReady, int reason) {
            tick();
        }

        @Override
        public void onIsPlayingChanged(boolean isPlaying) {
            tick();
        }

        // Our code in these callbacks runs guarded (see guarded()): TrackNamer, the JSON, a cue.
        @Override
        public void onPlayerError(PlaybackException error) {
            guarded("error", () -> onError(error));
        }

        @Override
        public void onTracksChanged(Tracks tracks) {
            if (tracksAtMs == 0 && !tracks.isEmpty()) tracksAtMs = SystemClock.elapsedRealtime();
            guarded("tracks", () -> onTracks(tracks));
            // The open position itself is never adjusted by the seek parameters (only a seek in a PREPARED
            // period is), and the tracks are the first sign the period is: the same position once more, now
            // to the key frame before it, where the open's loading already starts: the data is reused and no frame
            // is decoded only to reach the position.
            if (pendingKeyframeStartMs > 0 && !tracks.isEmpty() && player != null && pendingOpens == 0) {
                final long at = pendingKeyframeStartMs;
                pendingKeyframeStartMs = 0;
                guarded("keyframe start", () -> player.seekTo(at));
            }
        }

        @Override
        public void onCues(CueGroup cueGroup) {
            guarded("cues", () -> onCueGroup(cueGroup));
        }

        @Override
        public void onRenderedFirstFrame() {
            guarded("first frame", this::firstFrameRendered);
        }

        private void firstFrameRendered() {
            if (!firstFrame && pendingOpens == 0) {
                firstFrame = true;
                loadErrorPolicy.onStarted();   // transient load errors are retried forever from here
                // Where the time went (03.11.2026): the container (net -> tracks), the decoder, and the frames
                // decoded only to reach the open position ("skipped": none when it starts on a key frame).
                ExoPlayer p = player;
                long skipped = 0;
                long landedMs = p != null ? p.getCurrentPosition() : -1;
                if (p != null) {
                    long[] t = instanceTotals(p);
                    skipped = t[2] - mediaBase[2];
                }
                log.info("first frame " + (SystemClock.elapsedRealtime() - openedAtMs) + " ms after open"
                        + " (net " + sinceOpen(netAtMs) + ", tracks " + sinceOpen(tracksAtMs)
                        + ", video decoder " + sinceOpen(videoDecoderAtMs)
                        + (videoDecoderInitMs >= 0 ? " init " + videoDecoderInitMs : "")
                        + "; opened at " + openStartMs + " ms" + (startOnKeyframe ? " (key frame wanted)" : "")
                        + ", shows " + landedMs + " ms, " + skipped + " frames decoded to get there)");
                // open() cleared the size; ExoPlayer only reports a size that CHANGED, so a media
                // exactly as large as the previous one may never send one - take it from the player.
                VideoSize vs = p != null ? p.getVideoSize() : VideoSize.UNKNOWN;
                if (videoWidth == 0 && vs.width > 0 && vs.height > 0) {
                    videoWidth = vs.width;
                    videoHeight = vs.height;
                    pixelRatio = vs.pixelWidthHeightRatio > 0 ? vs.pixelWidthHeightRatio : 1f;
                    lastW = vs.width;
                    lastH = vs.height;
                    fire(EVENT_VIDEO_SIZE);
                }
                fire(EVENT_FIRST_FRAME);
            }
        }

        @Override
        public void onVideoSizeChanged(VideoSize size) {
            if (size.width <= 0 || size.height <= 0 || pendingOpens > 0) return;
            videoWidth = size.width;
            videoHeight = size.height;
            pixelRatio = size.pixelWidthHeightRatio > 0 ? size.pixelWidthHeightRatio : 1f;
            if (size.width != lastW || size.height != lastH) {
                lastW = size.width;
                lastH = size.height;
                fire(EVENT_VIDEO_SIZE);
            }
        }
    };

    private final AnalyticsListener analyticsListener = new AnalyticsListener() {
        @Override
        public void onVideoDecoderInitialized(EventTime eventTime, String decoderName,
                                              long initializedTimestampMs, long initializationDurationMs) {
            videoDecoderName = decoderName;
            videoHw = isHardware(decoderName);
            if (videoDecoderAtMs == 0) {
                videoDecoderAtMs = SystemClock.elapsedRealtime();
                videoDecoderInitMs = initializationDurationMs;
            }
            Format f = videoFormat;
            log.module("using video decoder \"" + decoderName + "\" (" + (videoHw ? "hardware" : "software")
                    + (f != null ? ", " + f.sampleMimeType + " " + f.width + "x" + f.height : "")
                    + ", init " + initializationDurationMs + " ms)");
        }

        @Override
        public void onAudioDecoderInitialized(EventTime eventTime, String decoderName,
                                              long initializedTimestampMs, long initializationDurationMs) {
            audioDecoderName = decoderName;
            if (audioDecoderAtMs == 0) {
                audioDecoderAtMs = SystemClock.elapsedRealtime();
                audioDecoderInitMs = initializationDurationMs;
            }
            log.module("using audio decoder \"" + decoderName + "\" (init " + initializationDurationMs + " ms)");
        }

        // The sound of this media has started: where the time since open() went, once per media.
        @Override
        public void onAudioPositionAdvancing(EventTime eventTime, long playoutStartSystemTimeMs) {
            if (soundLogged || !active || pendingOpens > 0) return;
            soundLogged = true;
            audioStartWallMs = playoutStartSystemTimeMs > 0 ? playoutStartSystemTimeMs : System.currentTimeMillis();
            long warmAgo = warmUpAtMs > 0 ? openedAtMs - warmUpAtMs : -1;
            log.info("timing: net " + sinceOpen(netAtMs) + ", tracks " + sinceOpen(tracksAtMs)
                    + ", audio decoder " + sinceOpen(audioDecoderAtMs)
                    + (audioDecoderInitMs >= 0 ? " (init " + audioDecoderInitMs + " ms)" : "")
                    + ", ready " + sinceOpen(readyAtMs)
                    + ", sound " + sinceOpen(SystemClock.elapsedRealtime()) + " ms after open"
                    + (warmAgo >= 0 && warmAgo < 60_000 ? "; warm-up " + warmAgo + " ms before" : ""));
        }

        @Override
        public void onVideoInputFormatChanged(EventTime eventTime, Format format,
                                              @Nullable DecoderReuseEvaluation eval) {
            videoFormat = format;
            if (format.frameRate != Format.NO_VALUE && format.frameRate > 0) {
                frameRate = format.frameRate;
            }
        }

        @Override
        public void onDroppedVideoFrames(EventTime eventTime, int droppedFrames, long elapsedMs) {
            log.warn("dropped " + droppedFrames + " video frames in " + elapsedMs + " ms (at "
                    + eventTime.eventPlaybackPositionMs + " ms)");
        }

        @Override
        public void onAudioUnderrun(EventTime eventTime, int bufferSize, long bufferSizeMs,
                                    long elapsedSinceLastFeedMs) {
            log.warn("audio underrun (buffer " + bufferSizeMs + " ms, " + elapsedSinceLastFeedMs
                    + " ms since last feed)");
        }

        @Override
        public void onAudioSinkError(EventTime eventTime, Exception audioSinkError) {
            log.warn("audio sink: " + ErrorText.describe(audioSinkError));
        }

        @Override
        public void onVideoCodecError(EventTime eventTime, Exception videoCodecError) {
            log.warn("video codec: " + ErrorText.describe(videoCodecError));
        }

        @Override
        public void onAudioCodecError(EventTime eventTime, Exception audioCodecError) {
            log.warn("audio codec: " + ErrorText.describe(audioCodecError));
        }

        @Override
        public void onVideoDisabled(EventTime eventTime, DecoderCounters counters) {
            counters.ensureUpdated();
            baseRendered += counters.renderedOutputBufferCount;
            baseDropped += counters.droppedBufferCount;
            baseSkipped += counters.skippedOutputBufferCount;
            baseQueued += counters.queuedInputBufferCount;
            baseDroppedInput += counters.droppedInputBufferCount;
            baseDroppedToKey += counters.droppedToKeyframeCount;
        }
    };

    private final TransferListener transferListener = new TransferListener() {
        @Override
        public void onTransferInitializing(DataSource source, DataSpec dataSpec, boolean isNetwork) {}

        @Override
        public void onTransferStart(DataSource source, DataSpec dataSpec, boolean isNetwork) {
            if (!isNetwork) return;
            if (netAtMs == 0) netAtMs = SystemClock.elapsedRealtime();
            int n = httpOpens.incrementAndGet();
            log.info("net: GET #" + n + " bytes=" + dataSpec.position + "-"
                    + (dataSpec.length != C.LENGTH_UNSET ? (dataSpec.position + dataSpec.length - 1) : ""));
        }

        @Override
        public void onBytesTransferred(DataSource source, DataSpec dataSpec, boolean isNetwork,
                                       int bytesTransferred) {
            if (isNetwork) bytesLoaded.addAndGet(bytesTransferred);
        }

        @Override
        public void onTransferEnd(DataSource source, DataSpec dataSpec, boolean isNetwork) {}
    };

    /**
     * The content frame rate, which the C++ side declares to the panel. AVI and MP4 carry it in the
     * format; Matroska usually does not (Media3 leaves Format.frameRate unset), so it is measured
     * from the presentation times of the first rendered frames and snapped to the usual rates.
     * Runs on ExoPlayer's playback thread.
     */
    private final class FrameRateProbe implements VideoFrameMetadataListener {
        private final long[] times = new long[40];
        private int count;
        private volatile boolean done;

        void reset() {
            synchronized (times) {
                count = 0;
            }
            done = false;
        }

        @Override
        public void onVideoFrameAboutToBeRendered(long presentationTimeUs, long releaseTimeNs,
                                                  Format format, @Nullable android.media.MediaFormat mediaFormat) {
            if (done) return;
            if (format.frameRate != Format.NO_VALUE && format.frameRate > 0) {
                done = true;
                frameRate = format.frameRate;
                return;
            }
            synchronized (times) {
                if (count > 0 && presentationTimeUs <= times[count - 1]) {
                    count = 0; // A seek or a discontinuity: start over.
                }
                times[count++] = presentationTimeUs;
                if (count < times.length) return;
                long[] d = new long[count - 1];
                for (int i = 1; i < count; i++) d[i - 1] = times[i] - times[i - 1];
                java.util.Arrays.sort(d);
                long median = d[d.length / 2];
                count = 0;
                if (median <= 0) return;
                float measured = 1_000_000f / median;
                float best = measured;
                for (float c : new float[] {23.976f, 24f, 25f, 29.97f, 30f, 47.952f, 48f, 50f, 59.94f, 60f}) {
                    if (Math.abs(measured - c) / c < 0.01f) {
                        best = c;
                        break;
                    }
                }
                frameRate = best;
                done = true;
                log.info(String.format(Locale.ROOT, "frame rate %.3f fps (measured %.3f)", best, measured));
            }
        }
    }

    private final FrameRateProbe frameRateProbe = new FrameRateProbe();

    private static boolean isHardware(String name) {
        String n = name.toLowerCase(Locale.ROOT);
        if (n.startsWith("c2.android.") || n.startsWith("omx.google.") || n.contains("ffmpeg")
                || n.startsWith("ump")) {
            return false;
        }
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                for (android.media.MediaCodecInfo info
                        : new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos()) {
                    if (info.getName().equalsIgnoreCase(name)) {
                        return info.isHardwareAccelerated();
                    }
                }
            } catch (RuntimeException ignored) {
                // Fall through to the name heuristic.
            }
        }
        return !n.startsWith("c2.") || n.contains("amlogic") || n.contains("mtk") || n.contains("qti");
    }

    // ---- snapshot ------------------------------------------------------------------------

    private final Runnable tickRunnable = new Runnable() {
        @Override
        public void run() {
            guarded("tick", UmpExoPlayer.this::tick);
            if (active) {
                handler.postDelayed(this, TICK_MS);
            }
        }
    };

    private void publishState(int s) {
        state = s;
        if (s != lastStatePublished) {
            lastStatePublished = s;
            fire(EVENT_STATE);
        }
    }

    private void tick() {
        if (pendingOpens > 0) return;   // the snapshot already belongs to the media being opened
        if (directMode) {
            tickDirect();
            return;
        }
        ExoPlayer p = player;
        if (p == null) {
            publishState(STATE_IDLE);
            return;
        }
        int s;
        int ps = p.getPlaybackState();
        if (errorState) {
            s = STATE_ERROR;
        } else if (ps == Player.STATE_IDLE) {
            s = active ? STATE_OPENING : STATE_IDLE;
        } else if (ps == Player.STATE_BUFFERING) {
            s = STATE_OPENING;
        } else if (ps == Player.STATE_ENDED) {
            s = STATE_ENDED;
        } else {
            s = p.getPlayWhenReady() ? STATE_PLAYING : STATE_PAUSED;
        }
        positionMs = Math.max(0, p.getCurrentPosition());
        long d = p.getDuration();
        durationMs = tracksPublished && d != C.TIME_UNSET && d > 0 ? d : 0;
        playing = p.isPlaying();
        if (ps == Player.STATE_READY || ps == Player.STATE_ENDED) {
            bufferedPercent = 100;
        } else {
            long ahead = p.getTotalBufferedDuration();
            long target = firstFrame ? 5_000 : 2_500;
            bufferedPercent = (int) Math.max(0, Math.min(99, ahead * 100 / target));
        }
        publishState(s);
        // The media's first position is news the C++ side would otherwise see only at its next 250 ms
        // poll: for an audio-only media that is its first sound (its "first frame"), the spinner's end.
        if (!positionSeen && active && playing && positionMs > 0) {
            positionSeen = true;
            fire(EVENT_STATE);
        }
        if (lanLiveOpen) {
            liveCatchUp(p);
        }
        if ((++tickCount % 10) == 0) {
            updateStats(p);
        }
    }

    /** See LIVE_CATCHUP_RATE: back to the live edge minus HOLD-BACK without a shared clock. */
    private void liveCatchUp(ExoPlayer p) {
        boolean ok = p.isPlaying() && p.isCurrentMediaItemLive() && !p.getCurrentTimeline().isEmpty();
        long behind = 0, target = 0;
        if (ok) {
            p.getCurrentTimeline().getWindow(p.getCurrentMediaItemIndex(), liveWindow);
            long dur = liveWindow.getDurationMs();
            long def = liveWindow.getDefaultPositionMs();
            ok = dur != C.TIME_UNSET && dur > 0 && def != C.TIME_UNSET && def <= dur;
            behind = dur - p.getCurrentPosition();
            target = dur - def;
        }
        if (!ok || rate != 1f) {                    // paused, buffering, not live, a rate someone asked for
            if (liveCatchingUp) {
                liveCatchingUp = false;
                p.setPlaybackParameters(new PlaybackParameters(rate));
            }
            return;
        }
        if (behind > target + LIVE_JUMP_MS) {       // far behind (a long stall): to the default position at once
            log.info("live: " + behind + " ms behind the edge (target " + target + " ms) - jumping");
            liveCatchingUp = false;
            p.setPlaybackParameters(new PlaybackParameters(rate));
            p.seekToDefaultPosition();
        } else if (!liveCatchingUp && behind > target + LIVE_SLACK_MS) {
            liveCatchingUp = true;
            p.setPlaybackParameters(new PlaybackParameters(LIVE_CATCHUP_RATE));
            log.info("live: " + behind + " ms behind the edge (target " + target + " ms) - catching up at x"
                    + LIVE_CATCHUP_RATE);
        } else if (liveCatchingUp && behind <= target + 100) {
            liveCatchingUp = false;
            p.setPlaybackParameters(new PlaybackParameters(rate));
            log.info("live: caught up, " + behind + " ms behind the edge (target " + target + " ms)");
        }
    }

    /** Instance totals: rendered, dropped, skipped, queued, droppedInput, droppedToKey, bytes. */
    private long[] instanceTotals(@Nullable ExoPlayer p) {
        long[] t = {baseRendered, baseDropped, baseSkipped, baseQueued, baseDroppedInput, baseDroppedToKey,
                bytesLoaded.get()};
        DecoderCounters c = p != null ? p.getVideoDecoderCounters() : null;
        if (c != null) {
            c.ensureUpdated();
            t[0] += c.renderedOutputBufferCount;
            t[1] += c.droppedBufferCount;
            t[2] += c.skippedOutputBufferCount;
            t[3] += c.queuedInputBufferCount;
            t[4] += c.droppedInputBufferCount;
            t[5] += c.droppedToKeyframeCount;
        }
        return t;
    }

    private void updateStats(ExoPlayer p) {
        long now = SystemClock.elapsedRealtime();
        long[] t = instanceTotals(p);
        long bytes = t[6] - mediaBase[6];
        if (lastRateAtMs > 0 && now > lastRateAtMs) {
            bitrateKbps = (int) ((bytes - lastRateBytes) * 8 / (now - lastRateAtMs));
        }
        lastRateBytes = bytes;
        lastRateAtMs = now;
        long rendered = t[0] - mediaBase[0], dropped = t[1] - mediaBase[1], skipped = t[2] - mediaBase[2];
        long queued = t[3] - mediaBase[3], droppedInput = t[4] - mediaBase[4], droppedToKey = t[5] - mediaBase[5];
        long droppedTotal = dropped + droppedInput + droppedToKey;
        if (droppedTotal - lastDroppedForBurst >= 5 && p.isPlaying()) {
            log.warn("video dropped " + (droppedTotal - lastDroppedForBurst) + " frames in the last second (at "
                    + p.getCurrentPosition() + " ms, decoder " + videoDecoderName + ")");
        }
        lastDroppedForBurst = droppedTotal;
        try {
            JSONObject o = new JSONObject();
            o.put("videoDecoder", videoDecoderName);
            o.put("audioDecoder", audioDecoderName);
            o.put("audioCh", processor.inputChannels());   // PCM channels into the sink (6 = TV downmixes)
            o.put("hw", videoHw);
            o.put("rendered", rendered);
            o.put("dropped", dropped);
            o.put("skipped", skipped);
            o.put("queuedInput", queued);
            o.put("bytesLoaded", bytes);
            o.put("bitrateKbps", bitrateKbps);
            o.put("droppedTotal", droppedTotal);
            o.put("httpOpens", httpOpens.get());
            o.put("bufferedMs", p.getTotalBufferedDuration());
            // Load errors of this media (every retry counts) and how long ago the last one was: the
            // C++ no-picture watchdog tells "the network is failing" (fall back, do not pin) from
            // "loaded but nothing shown" (pin to libVLC) by these.
            long lastLoadErrorAt = loadErrorPolicy.lastErrorAtMs();
            o.put("loadErrors", loadErrorPolicy.loadErrors());
            o.put("loadErrorAgoMs", lastLoadErrorAt > 0 ? now - lastLoadErrorAt : -1);
            o.put("lastLoadError", loadErrorPolicy.lastError());
            o.put("avi", new JSONObject(aviStats.toJson()));
            statsJson = o.toString();
        } catch (JSONException ignored) {
            // Keep the previous snapshot.
        }
        // Every ~30 s, not every 2 s: debug is on in every TV build, each line is ~500 characters of
        // JSON, and the C++ side already writes a "plane fps" line every 4 s from the same counters.
        if (debug && (tickCount % 300) == 0) {
            log.info("vitals pos " + p.getCurrentPosition() + " buf " + p.getTotalBufferedDuration()
                    + " ms " + statsJson);
            // «Ровная громкость» over the same 30 s: loudness in/out (p10/p50/p95, dB), its gain range.
            String level = processor.takeStats();
            if (normalize && !level.isEmpty()) log.info("level " + level);
        }
    }

    // ---- «Трой 3D» direct (exo/UmpLiveDirect) -------------------------------------------------

    /** …/show/kv3d/&lt;session&gt;/live.m3u8 on the LAN -> …/show/kv3d/&lt;session&gt;/direct, the query (token) kept. */
    @Nullable
    private static String directUrlFor(@Nullable String url) {
        if (!isLanLiveHls(url)) return null;
        Uri u = Uri.parse(url);
        String path = u.getPath();
        if (path == null || !"http".equals(u.getScheme())) return null;
        if (!path.startsWith("/show/kv3d/") || !path.endsWith("/live.m3u8")) return null;
        String session = path.substring("/show/kv3d/".length(), path.length() - "/live.m3u8".length());
        if (session.isEmpty() || session.indexOf('/') >= 0) return null;
        return u.buildUpon().path("/show/kv3d/" + session + "/direct").build().toString();
    }

    /** A new engine on the Surface there is now; without one, setSurface() calls this again. */
    private void startDirectEngine() {
        if (!directMode || directEnded || direct != null) return;
        Surface s = currentSurface;
        if (s == null || !s.isValid()) return;
        directPicture = false;
        directDeadlineMs = SystemClock.elapsedRealtime() + DIRECT_FIRST_FRAME_MS;
        UmpLiveDirect e = new UmpLiveDirect(directUrl,
                dUserAgent != null && !dUserAgent.isEmpty() ? dUserAgent : DEFAULT_UA, s, directListener, log);
        e.setPaused(directPaused);
        direct = e;
        e.start();
    }

    /** Ends direct mode, if it is on, and hands the plane back to ExoPlayer. */
    private void stopDirect() {
        UmpLiveDirect e = direct;
        direct = null;
        if (e != null) {
            e.stop();
            log.info("direct: closed, " + e.vitals());
        }
        directMode = false;
        directEnded = false;
        directPaused = false;
        if (surfaceLent) {
            surfaceLent = false;
            ExoPlayer p = player;
            if (p != null && currentSurface != null) p.setVideoSurface(currentSurface);
        }
    }

    /** No picture this way: the same media again, as the HLS it was asked for. */
    private void directFallback(String why) {
        UmpLiveDirect e = direct;
        direct = null;
        if (e != null) e.stop();
        log.warn("direct: " + why + " - HLS instead");
        directSkip = true;
        openInternal(dUrl, dUserAgent, dReferer, dSubs, dStartMs, dOptions);
    }

    private void directCount(UmpLiveDirect e) {
        directBase[0] += e.queued();
        directBase[1] += e.rendered();
        directBase[2] += e.skippedInput();
        directBase[3] += e.bytes();
    }

    private static String directTracksJson(int width, int height) {
        return "{\"audio\":[],\"text\":[],\"video\":[{\"id\":\"v1\",\"mime\":\"video/avc\",\"width\":" + width
                + ",\"height\":" + height + ",\"fps\":0,\"codecs\":\"\",\"selected\":true,\"supported\":true}]}";
    }

    // Called on the engine's threads: everything goes to the exo thread, and only for the engine that is
    // still the current one.
    private final UmpLiveDirect.Listener directListener = new UmpLiveDirect.Listener() {
        @Override
        public void onVideoSize(UmpLiveDirect e, int width, int height) {
            handler.post(() -> guarded("direct size", () -> {
                if (e != direct || pendingOpens > 0) return;
                videoWidth = width;
                videoHeight = height;
                pixelRatio = 1f;
                tracksPublished = true;
                publishTracks(directTracksJson(width, height));
                if (width != lastW || height != lastH) {
                    lastW = width;
                    lastH = height;
                    fire(EVENT_VIDEO_SIZE);
                }
            }));
        }

        @Override
        public void onFirstFrame(UmpLiveDirect e) {
            handler.post(() -> guarded("direct frame", () -> {
                if (e != direct || pendingOpens > 0) return;
                directPicture = true;
                long now = SystemClock.elapsedRealtime();
                videoDecoderName = e.decoderName();
                videoHw = isHardware(videoDecoderName);
                log.info("direct: picture " + (now - openedAtMs) + " ms after open, " + e.vitals());
                if (!firstFrame) {
                    firstFrame = true;
                    directFirstFrameAtMs = now;
                    fire(EVENT_FIRST_FRAME);
                }
                tickDirect();
            }));
        }

        @Override
        public void onEnded(UmpLiveDirect e, String why, boolean cleanEnd) {
            handler.post(() -> guarded("direct end", () -> {
                if (e != direct) return;
                direct = null;
                directCount(e);
                if (pendingOpens > 0) return;   // the open on its way replaces all of this
                if (cleanEnd) {
                    directEnded = true;
                    directEndedAtMs = SystemClock.elapsedRealtime();
                    log.info("direct: the stream ended, " + e.vitals());
                } else {
                    directFallback(why + " (" + e.vitals() + ")");
                }
            }));
        }
    };

    private void tickDirect() {
        long now = SystemClock.elapsedRealtime();
        UmpLiveDirect e = direct;
        if (e != null && !directPicture && now > directDeadlineMs) {
            directFallback("no picture in " + DIRECT_FIRST_FRAME_MS + " ms (" + e.vitals() + ")");
            return;
        }
        if (e != null || directEnded) {
            directNoEngineSinceMs = 0;
        } else if (directNoEngineSinceMs == 0) {
            directNoEngineSinceMs = now;
        } else if (now - directNoEngineSinceMs > 5_000) {
            // No plane for this long is not ours to wait out: ExoPlayer plays without one and shows the
            // picture when the plane is back.
            directNoEngineSinceMs = 0;
            directFallback("no video surface for 5 s");
            return;
        }
        int s;
        if (directEnded && now - directEndedAtMs >= DIRECT_END_HOLD_MS) {
            s = STATE_ENDED;
        } else if (!firstFrame) {
            s = STATE_OPENING;
        } else {
            s = directPaused ? STATE_PAUSED : STATE_PLAYING;
        }
        positionMs = firstFrame ? Math.max(1, now - directFirstFrameAtMs) : 0;
        durationMs = 0;
        playing = s == STATE_PLAYING;
        bufferedPercent = firstFrame ? 100 : 0;
        if (e != null && e.fps() > 0 && frameRate != e.fps()) frameRate = e.fps();
        publishState(s);
        if (!positionSeen && playing) {
            positionSeen = true;
            fire(EVENT_STATE);
        }
        if ((++tickCount % 10) == 0) {
            updateDirectStats(e, now);
        }
    }

    /** The same keys as updateStats(): the C++ side's "plane fps" lines and watchdogs read them. */
    private void updateDirectStats(@Nullable UmpLiveDirect e, long now) {
        long queued = directBase[0] + (e != null ? e.queued() : 0);
        long rendered = directBase[1] + (e != null ? e.rendered() : 0);
        long skipped = directBase[2] + (e != null ? e.skippedInput() : 0);
        long bytes = directBase[3] + (e != null ? e.bytes() : 0);
        if (lastRateAtMs > 0 && now > lastRateAtMs) {
            bitrateKbps = (int) ((bytes - lastRateBytes) * 8 / (now - lastRateAtMs));
        }
        lastRateBytes = bytes;
        lastRateAtMs = now;
        try {
            JSONObject o = new JSONObject();
            o.put("videoDecoder", videoDecoderName);
            o.put("audioDecoder", "");
            o.put("audioCh", 0);
            o.put("hw", videoHw);
            o.put("rendered", rendered);
            o.put("dropped", 0);
            o.put("skipped", skipped);
            o.put("queuedInput", queued);
            o.put("bytesLoaded", bytes);
            o.put("bitrateKbps", bitrateKbps);
            o.put("droppedTotal", 0);
            o.put("httpOpens", 1);
            o.put("bufferedMs", 0);
            o.put("loadErrors", 0);
            o.put("loadErrorAgoMs", -1);
            o.put("lastLoadError", "");
            o.put("avi", new JSONObject(aviStats.toJson()));
            o.put("direct", true);
            if (e != null) {
                o.put("directHeld", Math.max(0, e.queued() - e.decoded()));
                o.put("directDecodeMs", Math.round(e.decodeMs()));
                o.put("directJitterMs", Math.round(e.jitterMs()));
                o.put("directLate", e.lateFrames());
            }
            statsJson = o.toString();
        } catch (JSONException ignored) {
            // Keep the previous snapshot.
        }
        if (e == null) return;
        // Once, five seconds in: what this path costs on this TV (the decoder's hold, the LAN's jitter);
        // then every ~30 s like the "vitals" line of ExoPlayer's own media.
        if (!directReported && firstFrame && now - directFirstFrameAtMs > 5_000) {
            directReported = true;
            log.info("direct: 5 s in, " + e.vitals());
        } else if (debug && (tickCount % 300) == 0) {
            log.info("direct vitals " + e.vitals());
        }
    }

    // ---- helpers ---------------------------------------------------------------------------

    private static JSONObject parse(@Nullable String json) {
        if (json == null || json.isEmpty()) return new JSONObject();
        try {
            return new JSONObject(json);
        } catch (JSONException e) {
            return new JSONObject();
        }
    }

    /** The sidecar's MIME type by extension (SubRip when unknown); null for .sub/.idx (no parser). */
    @Nullable
    private static String subtitleMime(String url) {
        String path = Uri.parse(url).getPath();
        String p = path == null ? url.toLowerCase(Locale.ROOT) : path.toLowerCase(Locale.ROOT);
        if (p.endsWith(".vtt")) return MimeTypes.TEXT_VTT;
        if (p.endsWith(".ass") || p.endsWith(".ssa")) return MimeTypes.TEXT_SSA;
        if (p.endsWith(".ttml") || p.endsWith(".dfxp") || p.endsWith(".xml")) return MimeTypes.APPLICATION_TTML;
        if (p.endsWith(".sub") || p.endsWith(".idx")) return null;
        return MimeTypes.APPLICATION_SUBRIP;
    }

    private static String shortUrl(String url) {
        Uri u = Uri.parse(url);
        String seg = u.getLastPathSegment();
        return (u.getHost() != null ? u.getHost() : "") + "/…/" + (seg != null ? seg : "");
    }

    /** An HLS playlist (.m3u8) on this machine or a private IPv4 LAN address (the gateway). */
    private static boolean isLanLiveHls(@Nullable String url) {
        if (url == null) return false;
        Uri u = Uri.parse(url);
        String path = u.getPath();
        String host = u.getHost();
        if (path == null || host == null || !path.toLowerCase(Locale.ROOT).endsWith(".m3u8")) return false;
        if (host.equals("localhost") || host.startsWith("127.") || host.startsWith("10.")
                || host.startsWith("192.168.")) return true;
        if (host.startsWith("172.")) {
            String[] p = host.split("\\.");
            try {
                int second = p.length > 1 ? Integer.parseInt(p[1]) : -1;
                return second >= 16 && second <= 31;
            } catch (NumberFormatException e) {
                return false;
            }
        }
        return false;
    }
}
