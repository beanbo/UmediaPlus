package org.umediaplus;

import android.app.Activity;
import android.graphics.PixelFormat;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;

import java.util.concurrent.atomic.AtomicInteger;

import org.videolan.libvlc.AWindow;
import org.videolan.libvlc.interfaces.IVLCVout;

/**
 * Puts video on the TV's real video plane instead of drawing it inside our GPU scene.
 *
 * Why: a frame rendered as a texture inside the Qt scene lands in the graphics/OSD layer. Everything
 * the TV does to *video* — the NPU picture engine, motion interpolation, the vendor scaler, HDR mode,
 * and the panel's native resolution (the UI layer is often composited at 1080p and upscaled) — is
 * attached to a dedicated video layer fed by a SurfaceView. So we hand libVLC a real SurfaceView via
 * org.videolan.libvlc.AWindow: the decoder writes straight into it and the TV treats it as video.
 *
 * Ordering matters: libVLC's android_display output aborts if it is handed a window whose Surface
 * does not exist yet. So the AWindow is only wired up from surfaceCreated(), and the C++ side waits
 * for isReady() before starting playback (polling from a timer: the Qt GUI thread never blocks on it).
 *
 * TWO ENGINES, ONE PLANE. The class is two things in one file, kept apart on purpose:
 *   - the PLANE: the two SurfaceViews and everything about them that does not care who renders -
 *     attach/park/unpark, geometry, the pinned buffer size, the content frame rate and the panel's
 *     preferred mode. Media3/ExoPlayer (UmpExoPlayer) renders into getVideoView() directly;
 *   - the libVLC ADAPTER: the AWindow and its attachViews()/detachViews(), which is only how libVLC
 *     gets at those surfaces.
 * A Surface takes exactly one connected producer (BufferQueue), so the engines must never overlap:
 * releaseForExo() detaches libVLC's views before ExoPlayer is handed the video view (the libVLC
 * player itself is stopped and released by the C++ side first), and claimForVlc() re-attaches them
 * when libVLC takes the plane again - e.g. the fallback when ExoPlayer cannot open a file. Neither
 * touches the Surface itself: both views stay VISIBLE, so it survives every hand-over.
 */
public final class UmpVout implements AWindow.SurfaceCallback, SurfaceHolder.Callback,
                                      IVLCVout.OnNewVideoLayoutListener {

    private final Activity activity;
    private final SurfaceView videoView;
    // libVLC's DIRECT decoder output (the "android-opaque" display, the one MediaCodec renders into
    // without a GPU pass) refuses to open unless a subtitles surface exists too: it blends
    // subpictures onto that second layer precisely because it never touches the video buffer. With
    // only a video surface attached, libVLC silently fell back to gles2 — measured on the TV as
    // "using video decoder module mediacodec" together with "using vout display module gles2", i.e.
    // hardware decode whose frames were then re-rendered by the GPU into an ordinary graphics layer.
    // VLC-Android has always attached both (VideoHelper: video surface + subtitles surface).
    private final SurfaceView subsView;
    private final AWindow awindow;
    private volatile boolean added;
    private volatile boolean ready;               // libVLC's views are attached to live surfaces
    private volatile boolean videoSurfaceReady;
    private volatile boolean subsSurfaceReady;
    // Whether libVLC may bind the surfaces. True by default (the libVLC-only behaviour: attach as
    // soon as both surfaces exist); false while ExoPlayer owns the plane. Written on the UI thread.
    private volatile boolean vlcWanted = true;
    // Non-zero while the Surface BUFFER is pinned to the video's native size. The vout sizes its
    // viewport from what AWindow reports — while pinned, that must be the BUFFER size, never the
    // view rectangle, or the vout draws a view-sized viewport into a tiny buffer and the screen
    // shows one blown-up corner of the frame.
    private volatile String modeReport = "";   // what the last mode decision saw and did (read from C++)
    private volatile float contentFps;   // content rate declared to the display (see setContentFrameRate)
    private volatile int fixedW;
    private volatile int fixedH;
    // Bumped by every releaseForExo() on the CALLER's thread (Qt's), in program order. A libVLC claim
    // travels the long way round (claimForVlc: behind ExoPlayer's detach on the exo thread, then the UI
    // thread), so an ExoPlayer claim made after it can reach the UI thread first; the claim then sees a
    // newer generation and drops itself instead of binding libVLC's views under ExoPlayer.
    private final AtomicInteger claimGen = new AtomicInteger();

    public UmpVout(Activity activity) {
        this.activity = activity;
        this.videoView = new SurfaceView(activity);
        sLast = this;
        this.subsView = new SurfaceView(activity);
        this.awindow = new AWindow(this);
    }

    /** The jobject libvlc_media_player_set_android_context() expects. */
    public AWindow getAWindow() {
        return awindow;
    }

    /** True once the Surface exists and has been attached to libVLC. */
    public boolean isReady() {
        return ready;
    }

    /** The video layer itself - what ExoPlayer renders into (it follows the Surface's lifecycle). */
    /** The most recently created video plane (UmpScreen copies a frame from it). */
    public static volatile UmpVout sLast;

    public SurfaceView getVideoView() {
        return videoView;
    }

    /** True while the video layer has a live Surface, whoever (if anyone) is rendering into it. */
    public boolean isSurfaceReady() {
        return videoSurfaceReady;
    }

    /**
     * ExoPlayer is taking the plane: detach libVLC's views so its AWindow cannot bind a surface
     * behind ExoPlayer's back. The Surface itself stays alive (nothing here hides the view).
     */
    public void releaseForExo() {
        claimGen.incrementAndGet();   // any libVLC claim still on its way is overtaken (see claimGen)
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                vlcWanted = false;
                if (ready) {
                    try {
                        awindow.detachViews();
                    } catch (Exception ignored) {
                    }
                }
                ready = false;
            }
        });
    }

    /**
     * libVLC is taking the plane (again): attach its views now if both surfaces already exist,
     * otherwise surfaceCreated() does it. isReady() flips once that has happened.
     *
     * Not before ExoPlayer has let go of the Surface: its detach is posted to the exo thread and no
     * longer waited for (UmpExoPlayer.setVideoView), so the claim queues behind it there and only then
     * hops to the UI thread. isReady() therefore also means "ExoPlayer is off the plane".
     */
    public void claimForVlc() {
        final int gen = claimGen.get();
        final Runnable toUiThread = new Runnable() {
            @Override public void run() {
                activity.runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (gen != claimGen.get())
                            return;   // ExoPlayer claimed the plane after this was asked for
                        vlcWanted = true;
                        attachVlcViews();
                    }
                });
            }
        };
        try {
            UmpExoPlayer.afterSurfaceReleased(toUiThread);
        } catch (Throwable t) {
            // An APK without Media3 cannot even load UmpExoPlayer: no ExoPlayer, nothing to wait for.
            toUiThread.run();
        }
    }

    /** UI thread. Hands both surfaces to libVLC's AWindow when it is wanted and they both exist. */
    private void attachVlcViews() {
        // BOTH surfaces have to exist before attaching: libVLC takes them once, at attach time, and
        // the direct-decoder-output display refuses to open when the subtitles one is missing.
        if (ready || !vlcWanted || !videoSurfaceReady || !subsSurfaceReady)
            return;
        try {
            awindow.setVideoView(videoView);
            awindow.setSubtitlesView(subsView);
            // WITH the layout listener, not attachViews(): AWindow passes its presence to libVLC as
            // a capability flag, and the Android display outputs are gated on it - attaching without
            // one made libVLC reject them silently, with no line in the log to say so.
            awindow.attachViews(UmpVout.this);
            ready = true;
        } catch (Exception e) {
            ready = false;
        }
    }

    /** Adds the video surface underneath the Qt view. Attachment happens in surfaceCreated(). */
    public void attach() {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (added)
                    return;
                ViewGroup content = (ViewGroup) activity.findViewById(android.R.id.content);
                if (content == null)
                    return;
                videoView.setLayoutParams(new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                        Gravity.TOP | Gravity.START));
                videoView.getHolder().addCallback(UmpVout.this);
                // Index 0 = behind everything Qt added. No setZOrderMediaOverlay() on purpose — that
                // call is what LIFTS a surface above the window, and this one must stay below.
                content.addView(videoView, 0);
                // The subtitles layer sits directly on top of the video one and stays translucent so
                // the picture shows through where nothing is drawn. Still no setZOrderMediaOverlay():
                // Qt's own surface uses it for the UI, and a second claim to that band is what would
                // put this empty layer over the interface.
                subsView.setLayoutParams(new FrameLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT,
                        Gravity.TOP | Gravity.START));
                subsView.getHolder().setFormat(PixelFormat.TRANSLUCENT);
                subsView.getHolder().addCallback(UmpVout.this);
                content.addView(subsView, 1);
                added = true;
            }
        });
    }

    public void detach() {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                ready = false;
                videoSurfaceReady = false;
                subsSurfaceReady = false;
                if (!added)
                    return;
                added = false;
                try {
                    awindow.detachViews();
                } catch (Exception ignored) {
                }
                videoView.getHolder().removeCallback(UmpVout.this);
                subsView.getHolder().removeCallback(UmpVout.this);
                ViewGroup parent = (ViewGroup) videoView.getParent();
                if (parent != null)
                    parent.removeView(videoView);
                ViewGroup subsParent = (ViewGroup) subsView.getParent();
                if (subsParent != null)
                    subsParent.removeView(subsView);
            }
        });
    }

    /** Positions the video layer to match the player item's rectangle, in device pixels. */
    public void setGeometry(final int x, final int y, final int w, final int h) {
        if (w <= 0 || h <= 0)
            return;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                bring(videoView, x, y, w, h);
                bring(subsView, x, y, w, h);   // subtitles are blended over the same rectangle
                if (ready) {
                    try {
                        // While the buffer is pinned, the vout must keep sizing itself to the
                        // BUFFER — the view rect only tells the compositor where to scale it to.
                        awindow.setWindowSize(fixedW > 0 ? fixedW : w, fixedH > 0 ? fixedH : h);
                    } catch (Exception ignored) {
                    }
                }
            }
        });
    }

    public void setVisible(final boolean visible) {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                videoView.setVisibility(visible ? View.VISIBLE : View.GONE);
                subsView.setVisibility(visible ? View.VISIBLE : View.GONE);
            }
        });
    }

    /**
     * Between playbacks: keep the Surface ALIVE but out of sight (off the screen at full size, under the
     * opaque Qt layer). Hiding the view instead (GONE) destroys the Surface, so every next playback
     * had to wait for a brand-new one — and whenever the UI thread was busy that took longer than
     * the C++ side waits, dropping the video off the TV's video plane onto the slow texture path
     * (telemetry: "surface: not ready in time" right next to a "UI STALL 2952 ms").
     */
    public void park() {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                // Off the screen at full size, not 1x1 (03.11.2026). Shrinking it and growing it back at the
                // next open resized the Surface — new buffers, a relayout synced with the window — and the
                // Qt render thread sat in dequeueBuffer meanwhile, with the GUI thread waiting on it (the
                // sampler's stacks; on the TV «UI STALL 653 ms after exo-open»). Moved away, the layer keeps
                // its size and buffers, and SurfaceFlinger composes nothing of it: no visible region.
                away(videoView);
                away(subsView);
            }
        });
    }

    // Parking spot: one window width to the right, at the size the layer already has.
    private void away(SurfaceView v) {
        View parent = (View) v.getParent();
        int pw = parent != null ? parent.getWidth() : 0;
        v.setTranslationX(Math.max(4096, 2 * pw));
        v.setVisibility(View.VISIBLE);
    }

    // Back on screen at (x, y, w, h); the layout params are touched only when the rectangle really changes
    // (every setLayoutParams is a layout pass, and a size change a new Surface buffer).
    private static void bring(SurfaceView v, int x, int y, int w, int h) {
        ViewGroup.LayoutParams cur = v.getLayoutParams();
        boolean same = cur instanceof FrameLayout.LayoutParams && cur.width == w && cur.height == h
                && ((FrameLayout.LayoutParams) cur).leftMargin == x && ((FrameLayout.LayoutParams) cur).topMargin == y;
        if (!same) {
            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(w, h, Gravity.TOP | Gravity.START);
            lp.leftMargin = x;
            lp.topMargin = y;
            v.setLayoutParams(lp);
        }
        v.setTranslationX(0f);
        v.setVisibility(View.VISIBLE);
    }

    // The whole window again (MATCH_PARENT), unless the layer already fills it.
    private static void fill(SurfaceView v) {
        ViewGroup.LayoutParams cur = v.getLayoutParams();
        View parent = (View) v.getParent();
        boolean full = cur != null && (cur.width == ViewGroup.LayoutParams.MATCH_PARENT
                || (parent != null && cur.width == parent.getWidth() && cur.height == parent.getHeight()
                    && cur instanceof FrameLayout.LayoutParams && ((FrameLayout.LayoutParams) cur).leftMargin == 0
                    && ((FrameLayout.LayoutParams) cur).topMargin == 0))
                && (cur.height == ViewGroup.LayoutParams.MATCH_PARENT || parent != null && cur.height == parent.getHeight());
        if (!full)
            v.setLayoutParams(new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT, Gravity.TOP | Gravity.START));
        v.setTranslationX(0f);
        v.setVisibility(View.VISIBLE);
    }

    /**
     * Pin the Surface BUFFER to the video's native size (VLC-Android's sharpness trick): the vout
     * then renders 1:1 into a video-sized buffer and the TV's hardware scaler upscales native
     * pixels straight to the panel — instead of the GPU stretching to a window-sized buffer first
     * and the panel scaler only ever seeing pre-blurred 1080p. Call with the real video dimensions
     * once they are known; clearFixedSize() returns the buffer to layout-driven sizing.
     */
    public void setFixedSize(final int w, final int h) {
        if (w <= 0 || h <= 0)
            return;
        fixedW = w;
        fixedH = h;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                videoView.getHolder().setFixedSize(w, h);
                if (ready) {
                    try { awindow.setWindowSize(w, h); } catch (Exception ignored) { }
                }
            }
        });
    }

    /**
     * Tell Android the CONTENT's frame rate so the display can match it (Android 11+).
     *
     * Film-rate content (23.976 fps) on a 60 Hz panel has to be spread 3-2-3-2 over the refreshes:
     * every other frame is held one refresh longer, which reads as a small regular stutter on pans
     * — "лагает" — even though not one frame is late or dropped, which is exactly what the frame
     * counters kept showing. Surface.setFrameRate(..., FIXED_SOURCE) asks the platform to switch the
     * display to a mode that divides evenly (24/48/120 Hz), removing the judder at its source. It is
     * what the other players on this box do, and part of why the same file looks smoother in them.
     * A no-op below API 30 or when the panel has no matching mode: we only declare the rate, the
     * system decides.
     */
    public void setContentFrameRate(final float fps) {
        if (fps <= 1.0f || fps > 480.0f)
            return;
        contentFps = fps;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() { applyFrameRate(); }
        });
    }

    /**
     * The panel's refresh rate right now, in Hz (0 = unknown). Declaring a content rate is only a
     * REQUEST — the platform may switch the display, or ignore it (no matching mode, or the TV's own
     * "match content frame rate" turned off in its settings). Reading the rate back a few seconds
     * later is what turns "did the mode switch?" from a question for the user into a line in the log.
     */
    public float getRefreshRate() {
        try {
            android.view.Display d = videoView.getDisplay();
            if (d == null)
                d = activity.getWindowManager().getDefaultDisplay();
            return d != null ? d.getRefreshRate() : 0.0f;
        } catch (Throwable t) {
            return 0.0f;
        }
    }

    /** Applied on request AND whenever a fresh Surface appears — a new Surface starts back at 0. */
    private void applyFrameRate() {
        final float fps = contentFps;
        if (fps <= 1.0f || android.os.Build.VERSION.SDK_INT < 30)
            return;
        try {
            android.view.Surface s = videoView.getHolder().getSurface();
            if (s != null && s.isValid())
                s.setFrameRate(fps, android.view.Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE);
        } catch (Throwable ignored) { }   // vendor Surface impls have thrown here; never break playback
        applyPreferredMode(fps);
    }

    /**
     * What Surface.setFrameRate above cannot do on its own: ASK FOR A SPECIFIC DISPLAY MODE.
     *
     * setFrameRate is a hint - the platform switches the panel only if the TV's own "match content
     * frame rate" is enabled, and on this box it is not: the read-back kept reporting the panel
     * sitting at 60 Hz for 23.976 fps content, i.e. 3-2 pulldown, i.e. the regular small stutter that
     * survived every decoder and output change (nothing late, nothing dropped, judder still there).
     * preferredDisplayModeId is the mechanism the dedicated players use for their "adjust refresh
     * rate" option: it names one of the modes the panel itself advertises, and the platform switches
     * to it. Rules kept deliberately narrow: same resolution as now (a resolution change is a slower,
     * more disruptive switch), and only a rate the content divides into evenly (23.976 -> 47.95,
     * 71.93, 119.88 ...) within 0.5 %, preferring the highest such rate so the UI stays as smooth as
     * it can. When the panel advertises nothing suitable we leave it alone - and say so in the
     * report, which is the only way to tell "we did not try" from "this TV cannot do it".
     */
    private void applyPreferredMode(float fps) {
        if (android.os.Build.VERSION.SDK_INT < 23)
            return;
        try {
            android.view.Display d = videoView.getDisplay();
            if (d == null)
                d = activity.getWindowManager().getDefaultDisplay();
            if (d == null)
                return;
            android.view.Display.Mode cur = d.getMode();
            android.view.Display.Mode[] modes = d.getSupportedModes();
            StringBuilder all = new StringBuilder();
            android.view.Display.Mode best = null;
            for (android.view.Display.Mode m : modes) {
                if (all.length() > 0) all.append(", ");
                all.append(m.getPhysicalWidth()).append('x').append(m.getPhysicalHeight())
                   .append('@').append(String.format(java.util.Locale.US, "%.2f", m.getRefreshRate()));
                if (m.getPhysicalWidth() != cur.getPhysicalWidth()
                        || m.getPhysicalHeight() != cur.getPhysicalHeight())
                    continue;
                double mult = m.getRefreshRate() / fps;
                long n = Math.round(mult);
                if (n < 1 || Math.abs(mult - n) > 0.005)
                    continue;
                if (best == null || m.getRefreshRate() > best.getRefreshRate())
                    best = m;
            }
            String chosen;
            if (best == null) {
                chosen = "none divides " + String.format(java.util.Locale.US, "%.3f", fps) + " evenly";
            } else if (best.getModeId() == cur.getModeId()) {
                chosen = "already on " + String.format(java.util.Locale.US, "%.2f", best.getRefreshRate()) + " Hz";
            } else {
                android.view.WindowManager.LayoutParams lp = activity.getWindow().getAttributes();
                lp.preferredDisplayModeId = best.getModeId();
                activity.getWindow().setAttributes(lp);
                chosen = "requested " + String.format(java.util.Locale.US, "%.2f", best.getRefreshRate())
                       + " Hz (mode " + best.getModeId() + ")";
            }
            modeReport = "panel modes: " + all + " | " + chosen;
        } catch (Throwable t) {
            modeReport = "panel modes: unavailable (" + t + ")";
        }
    }

    /** What applyPreferredMode() found and did, for the log. */
    public String getModeReport() { return modeReport; }

    /**
     * Every mode the panel advertises, current one marked — read-only, changes nothing.
     *
     * Reported once per app start rather than only while a film plays, because this single list is
     * what decides whether 24 fps content can ever be shown without 3-2 pulldown on this television,
     * and waiting for someone to watch something to find out cost several build-and-test rounds.
     */
    public String describeModes() {
        if (android.os.Build.VERSION.SDK_INT < 23)
            return "panel modes: unavailable (API " + android.os.Build.VERSION.SDK_INT + ")";
        try {
            android.view.Display d = videoView.getDisplay();
            if (d == null)
                d = activity.getWindowManager().getDefaultDisplay();
            if (d == null)
                return "panel modes: no display";
            android.view.Display.Mode cur = d.getMode();
            StringBuilder b = new StringBuilder("panel modes:");
            for (android.view.Display.Mode m : d.getSupportedModes()) {
                b.append(' ').append(m.getPhysicalWidth()).append('x').append(m.getPhysicalHeight())
                 .append('@').append(String.format(java.util.Locale.US, "%.2f", m.getRefreshRate()));
                if (m.getModeId() == cur.getModeId()) b.append("(now)");
                b.append(',');
            }
            // Does anything here divide 23.976 fps evenly? That is the whole question in one word.
            boolean film = false;
            for (android.view.Display.Mode m : d.getSupportedModes()) {
                double mult = m.getRefreshRate() / 23.976;
                if (Math.abs(mult - Math.round(mult)) <= 0.005 && Math.round(mult) >= 1) { film = true; break; }
            }
            b.append(film ? " | 24p-capable" : " | NO mode divides 23.976 evenly");
            return b.toString();
        } catch (Throwable t) {
            return "panel modes: unavailable (" + t + ")";
        }
    }

    /**
     * Back to the panel's own default mode. Called when the player lets the layer go: leaving the TV
     * pinned at 24/48 Hz would make the whole interface animate at that rate long after the film.
     */
    public void clearPreferredMode() {
        if (android.os.Build.VERSION.SDK_INT < 23)
            return;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                try {
                    android.view.WindowManager.LayoutParams lp = activity.getWindow().getAttributes();
                    if (lp.preferredDisplayModeId != 0) {
                        lp.preferredDisplayModeId = 0;
                        activity.getWindow().setAttributes(lp);
                    }
                } catch (Throwable ignored) { }
            }
        });
    }

    public void clearFixedSize() {
        fixedW = 0;
        fixedH = 0;
        activity.runOnUiThread(new Runnable() {
            @Override public void run() { videoView.getHolder().setSizeFromLayout(); }
        });
    }

    /** A player is taking the layer again: back to the whole window (C++ narrows it for PiP). */
    public void unpark() {
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                fill(videoView);
                fill(subsView);
            }
        });
    }

    // ---- SurfaceHolder.Callback: the Surface's real lifecycle ----
    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (holder == subsView.getHolder()) {
            subsSurfaceReady = true;
        } else {
            videoSurfaceReady = true;
            applyFrameRate();   // a brand-new Surface starts with no declared rate — restate it
        }
        attachVlcViews();   // no-op while ExoPlayer owns the plane (vlcWanted == false)
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        // Only the VIDEO surface's size is the vout's business; the subtitles layer resizes with it.
        if (ready && holder != subsView.getHolder()) {
            try {
                // A pinned buffer reports its own (fixed) size here — pass it through; the guard is
                // for the un-pinned case, where this must not race setGeometry's view-size report.
                awindow.setWindowSize(fixedW > 0 ? fixedW : width, fixedH > 0 ? fixedH : height);
            } catch (Exception ignored) {
            }
            applyFrameRate();   // a resize can hand out a new Surface; the rate goes with it
        }
    }

    @Override public void surfaceDestroyed(SurfaceHolder holder) {
        final boolean wasAttached = ready;
        ready = false;
        if (holder == subsView.getHolder())
            subsSurfaceReady = false;
        else
            videoSurfaceReady = false;
        if (!wasAttached)
            return;   // ExoPlayer's turn (or never attached): libVLC holds nothing to let go of
        try {
            awindow.detachViews();
        } catch (Exception ignored) {
        }
    }

    // ---- AWindow.SurfaceCallback: libVLC's own view of the surfaces ----
    @Override public void onSurfacesCreated(AWindow window) { }
    @Override public void onSurfacesDestroyed(AWindow window) { }

    /**
     * libVLC telling us the picture's real dimensions. The C++ side already learns them from
     * libvlc_video_get_size() and positions this view itself (it also has to letterbox for PiP and
     * for the fitted-rectangle case), so nothing is done here — the listener exists because
     * attaching one is what enables the android_display output at all.
     */
    @Override public void onNewVideoLayout(IVLCVout vout, int width, int height,
                                           int visibleWidth, int visibleHeight,
                                           int sarNum, int sarDen) { }
}
