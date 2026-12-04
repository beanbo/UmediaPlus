package org.umediaplus;

import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;

/** Remote key handling within Umedia+, including Home intents when Android launches it as Home. */
public final class UmpKeys {
    private static final String TAG = "UmpKeys";

    private static native void nativeHome();
    private static native void nativePtt(int state, int heldMs, int keyCode);   // state: 1 down, 0 released, 2 tap
    private static native void nativeSeen(int keyCode, int scanCode, int source);

    static final long TAP_MS = 400;          // = Ear's ptt_min_s: a hold shorter than this sends nothing there
    private static final int[] DEFAULT_PTT = {
        KeyEvent.KEYCODE_VOICE_ASSIST, KeyEvent.KEYCODE_ASSIST, KeyEvent.KEYCODE_SEARCH
    };
    private static volatile int[] extraPtt = new int[0];
    private static volatile boolean troySubmitEnabled;    // Haiku's listening card, set from the Qt thread

    // The key states: one remote, one press at a time. Touched from the main thread only (both callers run there).
    private static long pttDownAt = -1;
    private static int pttCode = 0;
    private static int submitKeyCode;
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

    private static void seen(KeyEvent e) {
        final int k = e.getKeyCode();
        if (e.getAction() != KeyEvent.ACTION_DOWN || e.getRepeatCount() != 0 || ordinary(k)) return;
        final long now = SystemClock.uptimeMillis();
        if (k == lastSeenCode && now - lastSeenAt < 300) return;
        lastSeenCode = k;
        lastSeenAt = now;
        try { nativeSeen(k, e.getScanCode(), e.getSource()); } catch (Throwable ignored) { }
    }

    /** Returns true if the activity handled the key. */
    public static boolean onKey(KeyEvent e) {
        seen(e);
        final int k = e.getKeyCode();
        if (!isPtt(k)) {
            // Only the activity handles OK, before Qt or the music WebView can act on it.
            return (k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER) && submitKey(e);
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

    /** Deliver a launcher intent that arrived before the activity resumed. */
    static void onActivityResumed() {
        if (pendingHome) {
            pendingHome = false;
            home();
        }
    }

    /** The Home button arrived as a launcher intent (CATEGORY_HOME in onNewIntent). */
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
