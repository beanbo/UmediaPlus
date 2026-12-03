package org.umediaplus;

import android.accessibilityservice.AccessibilityService;
import android.content.Context;
import android.content.Intent;
import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;

/**
 * The remote's special keys (the owner, 06.11.2026):
 *
 *  - «Домой» opens UmediaPlus's own Home page instead of the TV's launcher. Only the accessibility service
 *    (UmpGuard, turned on once in the TV's settings) ever sees that key — the system handles it before any app.
 *    A short press: our Home (the app brought to the front first when another app is up). Held HOME_LONG_MS:
 *    the TV's own home screen, so the launcher, its settings and Алиса stay one long press away.
 *  - The voice key is push-to-talk for Трой: while it is held the microphone frames going to Трой Ear carry
 *    the PTT flag (UmpVoiceLink.ptt), Ear takes everything said meanwhile as a command — no name needed — and
 *    cuts it the moment the key is released. A tap (shorter than TAP_MS) is the name alone: Трой listens for the
 *    next phrase. Only while UmediaPlus is in front: in any other app the key does what it does there (Алиса).
 *    Which key it is depends on the remote: VOICE_ASSIST, ASSIST and SEARCH by default, more from Haiku's
 *    settings (haiku {pttKeys: "285,…"} through the remote queue) once the telemetry has shown the code.
 *  - OK ends the current phrase while Трой is listening for a command.
 *  - Every other key the TV sends that is not a plain D-pad / OK / Back / volume key is written to the telemetry
 *    («KEYS seen …», with who saw it), so an unknown remote button can be identified without adb.
 *
 * Called from UmpActivity.dispatchKeyEvent (keys the system lets through to the app) and from
 * UmpGuard.onKeyEvent (all keys, when the service is on). The two never both act on one press: the guard
 * consumes what it handles, and the activity then never receives it.
 */
public final class UmpKeys {
    private static final String TAG = "UmpKeys";

    private static native void nativeHome();
    private static native void nativePtt(int state, int heldMs, int keyCode);   // state: 1 down, 0 released, 2 tap
    private static native void nativeSeen(int keyCode, int scanCode, int source, boolean byGuard);

    static final long TAP_MS = 400;          // = Ear's ptt_min_s: a hold shorter than this sends nothing there
    static final long HOME_LONG_MS = 800;
    private static final int[] DEFAULT_PTT = {
        KeyEvent.KEYCODE_VOICE_ASSIST, KeyEvent.KEYCODE_ASSIST, KeyEvent.KEYCODE_SEARCH
    };
    private static volatile int[] extraPtt = new int[0];
    private static volatile boolean troySubmitEnabled;    // Haiku's listening card, set from the Qt thread

    // The key states: one remote, one press at a time. Touched from the main thread only (both callers run there).
    private static long pttDownAt = -1;
    private static int pttCode = 0;
    private static int submitKeyCode;
    private static long homeDownAt = -1;
    private static boolean homeLongDone = false;
    private static volatile boolean pendingHome = false;
    private static long lastSeenAt = 0;
    private static int lastSeenCode = 0;

    private UmpKeys() { }

    /** Extra push-to-talk key codes, comma-separated (Haiku setting "pttKeys"). */
    public static void setPttKeys(String csv) {
        if (csv == null) csv = "";
        java.util.ArrayList<Integer> out = new java.util.ArrayList<>();
        for (String p : csv.split("[,; ]+")) {
            try { if (!p.isEmpty()) out.add(Integer.parseInt(p.trim())); } catch (NumberFormatException ignored) { }
        }
        int[] a = new int[out.size()];
        for (int i = 0; i < a.length; i++) a[i] = out.get(i);
        extraPtt = a;
    }

    static boolean isPtt(int k) {
        for (int c : DEFAULT_PTT) if (c == k) return true;
        for (int c : extraPtt) if (c == k) return true;
        return false;
    }

    public static void setTroySubmitEnabled(boolean enabled) {
        troySubmitEnabled = enabled;
    }

    private static boolean ordinary(int k) {
        switch (k) {
            case KeyEvent.KEYCODE_DPAD_UP: case KeyEvent.KEYCODE_DPAD_DOWN: case KeyEvent.KEYCODE_DPAD_LEFT:
            case KeyEvent.KEYCODE_DPAD_RIGHT: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_BACK: case KeyEvent.KEYCODE_VOLUME_UP: case KeyEvent.KEYCODE_VOLUME_DOWN:
            case KeyEvent.KEYCODE_VOLUME_MUTE: case KeyEvent.KEYCODE_ESCAPE:
                return true;
            default:
                return false;
        }
    }

    private static void seen(KeyEvent e, boolean byGuard) {
        final int k = e.getKeyCode();
        if (e.getAction() != KeyEvent.ACTION_DOWN || e.getRepeatCount() != 0 || ordinary(k)) return;
        final long now = SystemClock.uptimeMillis();
        if (k == lastSeenCode && now - lastSeenAt < 300) return;   // the guard and the activity, one press
        lastSeenCode = k;
        lastSeenAt = now;
        try { nativeSeen(k, e.getScanCode(), e.getSource(), byGuard); } catch (Throwable ignored) { }
    }

    /** A key the activity or the guard sees. True = handled here (consume it). */
    public static boolean onKey(KeyEvent e, boolean byGuard) {
        seen(e, byGuard);
        final int k = e.getKeyCode();
        if (!isPtt(k)) {
            // Only the activity handles OK, before Qt or the music WebView can act on it.
            return !byGuard && (k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) && submitKey(e);
        }
        // In another app the key is that app's (or Алиса's); a press that began here still ends here.
        if (!UmpActivity.resumed() && pttDownAt < 0) return false;
        final int a = e.getAction();
        final long now = SystemClock.uptimeMillis();
        if (a == KeyEvent.ACTION_DOWN) {
            if (e.getRepeatCount() == 0 && pttDownAt < 0) {
                pttDownAt = now;
                pttCode = k;
                UmpVoiceLink.ptt(true);
                ptt(1, 0, k);
            }
            return true;
        }
        if (a == KeyEvent.ACTION_UP) {
            if (pttDownAt < 0) return true;
            final long held = now - pttDownAt;
            pttDownAt = -1;
            UmpVoiceLink.ptt(false);
            ptt(held < TAP_MS ? 2 : 0, (int) held, k);
            return true;
        }
        return true;
    }

    private static boolean submitKey(KeyEvent e) {
        final int code = e.getKeyCode();
        final int action = e.getAction();
        if (action == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0) {
            submitKeyCode = 0;
            if (!troySubmitEnabled || !UmpActivity.resumed() || pttDownAt >= 0 || !UmpListener.requestSubmit())
                return false;
            submitKeyCode = code;
            UmpListener.note("HAIKU remote OK: submit phrase");
        }
        if (submitKeyCode != code) return false;
        if (action == KeyEvent.ACTION_UP) submitKeyCode = 0;
        return true;
    }

    /** The activity left the front with a key still down (a dialog, the screen off). */
    public static void cancel() {
        submitKeyCode = 0;
        if (pttDownAt < 0) return;
        final long held = SystemClock.uptimeMillis() - pttDownAt;
        pttDownAt = -1;
        UmpVoiceLink.ptt(false);
        ptt(0, (int) held, pttCode);
    }

    private static void ptt(int state, int held, int code) {
        try { nativePtt(state, held, code); } catch (Throwable t) { Log.w(TAG, "nativePtt: " + t); }
    }

    /** «Домой» outside kids mode (UmpGuard). Always consumed: the TV's launcher only hears it as a long press. */
    public static boolean homeKey(AccessibilityService svc, KeyEvent e) {
        final int a = e.getAction();
        final long now = SystemClock.uptimeMillis();
        if (a == KeyEvent.ACTION_DOWN) {
            if (e.getRepeatCount() == 0) {
                homeDownAt = now;
                homeLongDone = false;
            } else if (!homeLongDone && homeDownAt >= 0 && now - homeDownAt >= HOME_LONG_MS) {
                homeLongDone = true;
                systemHome(svc);
            }
            return true;
        }
        if (a == KeyEvent.ACTION_UP) {
            final boolean longPress = homeLongDone || (homeDownAt >= 0 && now - homeDownAt >= HOME_LONG_MS);
            if (longPress && !homeLongDone) systemHome(svc);
            homeDownAt = -1;
            homeLongDone = false;
            if (!longPress) openHome(svc);
        }
        return true;
    }

    private static void systemHome(AccessibilityService svc) {
        Log.i(TAG, "Домой held: the TV's own home screen");
        try { svc.performGlobalAction(AccessibilityService.GLOBAL_ACTION_HOME); } catch (Exception ex) { Log.w(TAG, "home: " + ex); }
    }

    /** UmediaPlus's Home page: at once when the app is in front, else after it comes back (onResume). */
    static void openHome(Context ctx) {
        if (UmpActivity.resumed()) {
            home();
            return;
        }
        pendingHome = true;
        Intent i = ctx.getPackageManager().getLeanbackLaunchIntentForPackage(ctx.getPackageName());
        if (i == null) i = ctx.getPackageManager().getLaunchIntentForPackage(ctx.getPackageName());
        if (i == null) return;
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
        try {
            ctx.startActivity(i);
            Log.i(TAG, "Домой: back to UmediaPlus");
        } catch (Exception ex) {
            pendingHome = false;
            Log.w(TAG, "could not bring UmediaPlus back: " + ex);
        }
    }

    /** UmpActivity.onResume: a «Домой» pressed while another app was up lands on Home now. */
    static void onActivityResumed() {
        if (pendingHome) {
            pendingHome = false;
            home();
        }
    }

    /** The Home button arrived as a launcher intent (CATEGORY_HOME in onNewIntent), not via UmpGuard. */
    static void onHomeIntent() {
        if (UmpActivity.resumed()) {
            home();
        } else {
            pendingHome = true;
        }
    }

    private static void home() {
        try { nativeHome(); } catch (Throwable t) { Log.w(TAG, "nativeHome: " + t); }
    }
}
