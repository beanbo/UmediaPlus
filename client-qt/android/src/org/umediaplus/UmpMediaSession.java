package org.umediaplus;

import android.app.Activity;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Bundle;

/**
 * Registers what we are playing with the platform's media framework.
 *
 * Two things this buys us that key handling in QML cannot:
 *   - media keys keep working when our window is NOT the one holding input focus (a system overlay
 *     is up, the assistant is listening, a notification took focus). The activity never sees those
 *     presses; the active MediaSession does.
 *   - the system knows a film is playing and who is playing it — which is what "resume" surfaces,
 *     now-playing cards and voice commands ("pause") are all driven from.
 *
 * EVERY public method hops to the Android UI thread, and that is not defensive habit: MediaSession's
 * setCallback() builds a Handler from the CALLING thread's Looper, and the thread the native side
 * calls from is Qt's, which has none — constructing the session there throws outright. Posting also
 * keeps the calls ordered (create → activate → metadata → state) without any locking, since they all
 * land on the same queue in the order they were made.
 *
 * The session is a thin shell on purpose: every transport callback is forwarded to native and the
 * decision is made there, next to the player state. Nothing about playback is decided in Java.
 */
public final class UmpMediaSession {

    // Transport actions as the native side numbers them.
    public static final int UMP_ACT_PLAY   = 1;
    public static final int UMP_ACT_PAUSE  = 2;
    public static final int UMP_ACT_TOGGLE = 3;
    public static final int UMP_ACT_STOP   = 4;
    public static final int UMP_ACT_SEEK   = 5;   // arg = position in ms
    public static final int UMP_ACT_NEXT   = 6;
    public static final int UMP_ACT_PREV   = 7;
    public static final int UMP_ACT_FF     = 8;
    public static final int UMP_ACT_REW    = 9;

    private static volatile UmpMediaSession sInstance;
    private static volatile Activity sActivity;

    private final MediaSession session;

    /** Delivered on the UI thread; the C++ side marshals it onto its own. */
    private static native void nativeTransport(int action, long arg);

    private UmpMediaSession(Activity activity) {
        session = new MediaSession(activity, "UmediaPlus");
        session.setCallback(new MediaSession.Callback() {
            @Override public void onPlay()  { nativeTransport(UMP_ACT_PLAY, 0); }
            @Override public void onPause() { nativeTransport(UMP_ACT_PAUSE, 0); }
            @Override public void onStop()  { nativeTransport(UMP_ACT_STOP, 0); }
            @Override public void onSeekTo(long pos) { nativeTransport(UMP_ACT_SEEK, pos); }
            @Override public void onSkipToNext()     { nativeTransport(UMP_ACT_NEXT, 0); }
            @Override public void onSkipToPrevious() { nativeTransport(UMP_ACT_PREV, 0); }
            @Override public void onFastForward()    { nativeTransport(UMP_ACT_FF, 0); }
            @Override public void onRewind()         { nativeTransport(UMP_ACT_REW, 0); }
            @Override public void onCustomAction(String action, Bundle extras) { }
        });
    }

    private static void post(Runnable r) {
        final Activity a = sActivity;
        if (a != null)
            a.runOnUiThread(r);
    }

    public static void create(final Activity activity) {
        sActivity = activity;
        post(new Runnable() {
            @Override public void run() {
                if (sInstance == null && sActivity != null) {
                    try {
                        sInstance = new UmpMediaSession(sActivity);
                    } catch (Exception ignored) {
                        // No media framework on this device, or it refused. Everything below then
                        // no-ops and playback is entirely unaffected.
                    }
                }
            }
        });
    }

    /** A session must be active to receive media keys; inactive ones are ignored by the router. */
    public static void setActive(final boolean active) {
        post(new Runnable() {
            @Override public void run() {
                if (sInstance != null) sInstance.session.setActive(active);
            }
        });
    }

    public static void setMetadata(final String t, final String sub, final long durMs) {
        post(new Runnable() {
            @Override public void run() {
                if (sInstance != null) sInstance.applyMetadata(t, sub, durMs);
            }
        });
    }

    public static void setPlaybackState(final boolean playing, final long positionMs, final float speed) {
        post(new Runnable() {
            @Override public void run() {
                if (sInstance != null) sInstance.applyState(playing, positionMs, speed);
            }
        });
    }

    public static void release() {
        post(new Runnable() {
            @Override public void run() {
                if (sInstance == null) return;
                sInstance.session.setActive(false);
                sInstance.session.release();
                sInstance = null;
            }
        });
    }

    private void applyMetadata(String t, String sub, long durMs) {
        final String title = t == null ? "" : t;
        final String subtitle = sub == null ? "" : sub;
        MediaMetadata md = new MediaMetadata.Builder()
                .putString(MediaMetadata.METADATA_KEY_TITLE, title)
                .putString(MediaMetadata.METADATA_KEY_DISPLAY_TITLE, title)
                .putString(MediaMetadata.METADATA_KEY_DISPLAY_SUBTITLE, subtitle)
                .putLong(MediaMetadata.METADATA_KEY_DURATION, durMs)
                .build();
        session.setMetadata(md);
    }

    private void applyState(boolean playing, long positionMs, float speed) {
        // Every action we are willing to receive has to be advertised here — an action missing from
        // this mask is not merely unhandled, the router never delivers it at all.
        final long actions = PlaybackState.ACTION_PLAY
                | PlaybackState.ACTION_PAUSE
                | PlaybackState.ACTION_PLAY_PAUSE
                | PlaybackState.ACTION_STOP
                | PlaybackState.ACTION_SEEK_TO
                | PlaybackState.ACTION_SKIP_TO_NEXT
                | PlaybackState.ACTION_SKIP_TO_PREVIOUS
                | PlaybackState.ACTION_FAST_FORWARD
                | PlaybackState.ACTION_REWIND;
        PlaybackState st = new PlaybackState.Builder()
                .setActions(actions)
                // The speed matters as much as the position: the system extrapolates the playhead
                // between updates from it, so reporting 1.0 while paused makes every now-playing
                // surface show a position that keeps running after the film stopped.
                .setState(playing ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED,
                          positionMs, playing ? speed : 0.0f)
                .build();
        session.setPlaybackState(st);
    }
}
