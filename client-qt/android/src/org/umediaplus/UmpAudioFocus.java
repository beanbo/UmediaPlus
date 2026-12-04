package org.umediaplus;

import android.content.Context;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.os.Build;

import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Tells the rest of the system that we are the one playing sound — and listens for it being taken
 * away.
 *
 * Without this the app is simply deaf to everything else on the box: the assistant wakes up and
 * talks over the film, a notification chimes into the dialogue, another app starts playing and both
 * streams mix. Android's contract for that is audio focus, and it is a contract in both directions —
 * asking for it is also what makes OTHER apps pause when we start.
 *
 * The loss codes are not interchangeable and the difference is the whole point:
 *   LOSS                  — something else took over for good (another player). Pause and stay
 *                           paused; resuming behind the user's back would be wrong.
 *   LOSS_TRANSIENT        — a short interruption (the assistant, a call). Pause, and resume by
 *                           ourselves when focus comes back, because the user never asked to stop.
 *   LOSS_TRANSIENT_CAN_DUCK — a chime that expects us to get quieter, not to stop. Duck the volume.
 *
 * The native side owns the actual policy; this class only classifies the event and forwards it.
 */
public final class UmpAudioFocus implements AudioManager.OnAudioFocusChangeListener {

    // Mirrors of AudioManager's constants, as the native side sees them. Kept explicit rather than
    // passing AudioManager's own values through, so the C++ switch does not silently change meaning
    // if a platform version renumbers them.
    public static final int UMP_FOCUS_GAIN            = 1;
    public static final int UMP_FOCUS_LOSS            = 2;
    public static final int UMP_FOCUS_LOSS_TRANSIENT  = 3;
    public static final int UMP_FOCUS_DUCK            = 4;
    /** Not a focus change: our own request was refused (request() answers through the callback). */
    public static final int UMP_FOCUS_REFUSED         = 5;

    private static UmpAudioFocus sInstance;

    private final AudioManager am;
    // Written by the focus listener on the Android UI thread, read by acquire()/release() on FOCUS_THREAD.
    // The listener runs outside this class's monitor, so without volatile that thread could keep
    // seeing a stale held==true and never re-request focus after a permanent loss.
    private AudioFocusRequest request;
    private volatile boolean held;

    /** Delivered on the UI thread (a refusal: on FOCUS_THREAD); the C++ side marshals it onto its own. */
    private static native void nativeFocusChange(int change);

    private UmpAudioFocus(Context ctx) {
        am = (AudioManager) ctx.getApplicationContext().getSystemService(Context.AUDIO_SERVICE);
    }

    /**
     * Ask for focus for the duration of playback. Idempotent: calling it again while we already hold
     * focus does nothing, so it is safe to call on every play().
     *
     * @return true when we hold focus (or the request was granted); false means something else owns
     *         the audio and refused to give it up — playback still proceeds, because a refused
     *         request is not a reason to deny the user their film.
     */
    public static boolean request(Context ctx) {
        final Context app = ctx.getApplicationContext();
        // Fire and forget, like abandon(): waiting here for the audio service held Qt's GUI thread ~125 ms
        // (up to 1.5 s) on every play. A refusal is reported back through the focus callback instead.
        FOCUS_THREAD.execute(() -> {
            synchronized (UmpAudioFocus.class) {
                if (sInstance == null)
                    sInstance = new UmpAudioFocus(app);
                if (!sInstance.acquire())
                    nativeFocusChange(UMP_FOCUS_REFUSED);
            }
        });
        return true;
    }

    /** Fire and forget: the caller is a closing player on Qt's GUI thread. */
    public static void abandon() {
        FOCUS_THREAD.execute(() -> {
            synchronized (UmpAudioFocus.class) {
                if (sInstance != null)
                    sInstance.release();
            }
        });
    }

    // Every call into AudioManager runs on this one thread (03.11.2026). abandonAudioFocusRequest is a binder
    // call that held Qt's GUI thread ~226 ms on each player close (emulator, the stall sampler's stacks). A
    // request still answers its caller, but it queues behind any abandon in flight, so an abandon can never
    // land after it and drop the focus just granted. Focus changes still arrive on the main looper: this
    // thread has none, and AudioManager then falls back to the main one.
    private static final ExecutorService FOCUS_THREAD = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "ump-audio-focus");
        t.setDaemon(true);
        return t;
    });

    private boolean acquire() {
        if (am == null)
            return false;
        if (held)
            return true;
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
            held = am.requestAudioFocus(this, AudioManager.STREAM_MUSIC, AudioManager.AUDIOFOCUS_GAIN)
                    == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
            return held;
        }
        // USAGE_MEDIA + CONTENT_TYPE_MOVIE is what tells the platform (and the TV's own audio
        // routing) that this is a film soundtrack rather than a notification or a game.
        AudioAttributes attrs = new AudioAttributes.Builder()
                .setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE)
                .build();
        request = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                .setAudioAttributes(attrs)
                // false = let the PLATFORM duck us for a notification chime, which is what a film
                // wants: it gets quieter for a second and keeps running. The alternative (true)
                // means we are handed LOSS_TRANSIENT_CAN_DUCK and are expected to pause instead —
                // right for a podcast, wrong for a film, where a chirp from another app would stop
                // the picture. Consequence worth knowing: with this setting the listener below
                // never sees the DUCK code at all; the native side keeps a branch for it only so a
                // platform that does deliver one anyway cannot leave the volume down.
                .setWillPauseWhenDucked(false)
                .setAcceptsDelayedFocusGain(false)
                .setOnAudioFocusChangeListener(this)
                .build();
        held = am.requestAudioFocus(request) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED;
        return held;
    }

    private void release() {
        if (am == null || !held)
            return;
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O)
            am.abandonAudioFocus(this);
        else if (request != null)
            am.abandonAudioFocusRequest(request);
        held = false;
    }

    @Override public void onAudioFocusChange(int focusChange) {
        final int mapped;
        switch (focusChange) {
        case AudioManager.AUDIOFOCUS_GAIN:
            mapped = UMP_FOCUS_GAIN;
            break;
        case AudioManager.AUDIOFOCUS_LOSS:
            // Permanent loss also revokes the request itself — forget we hold it, or the next
            // play() would skip re-requesting and we would keep playing unfocused forever.
            held = false;
            mapped = UMP_FOCUS_LOSS;
            break;
        case AudioManager.AUDIOFOCUS_LOSS_TRANSIENT:
            mapped = UMP_FOCUS_LOSS_TRANSIENT;
            break;
        case AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK:
            mapped = UMP_FOCUS_DUCK;
            break;
        default:
            return;   // AUDIOFOCUS_NONE and the request-result codes are not state changes
        }
        nativeFocusChange(mapped);
    }
}
