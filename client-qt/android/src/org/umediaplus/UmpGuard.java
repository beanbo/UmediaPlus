package org.umediaplus;

import android.accessibilityservice.AccessibilityService;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.provider.Settings;
import android.speech.RecognizerIntent;
import android.util.Log;
import android.view.KeyEvent;
import android.view.accessibility.AccessibilityEvent;

import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * Kids mode's door (docs/27-kids-mode.md, stage 6): while kids mode is on, the remote's «Домой» and recent-apps
 * keys bring the child back to UmediaPlus instead of the TV's launcher, and another app that takes the screen
 * anyway (the launcher, an app Алиса opened) gives it back to UmediaPlus a moment later.
 *
 * An accessibility service, because nothing else can: an ordinary app neither sees the Home key nor may start
 * itself from the background (Android 10+). A grown-up turns it on once in the TV's settings — Специальные
 * возможности → Umedia+ (KidsMode.openGuardSettings opens that screen). Until kids mode is on it does nothing at
 * all: every key passes, no window is looked at. It reads no window content (canRetrieveWindowContent false) —
 * only which app came to the front.
 *
 * Not the TV's home screen (CATEGORY_HOME): that would change the TV's start and the grown-ups' Home too, and YaOS
 * may not let another app take its launcher's place.
 *
 * Kids mode is told by the Qt side (setKidsMode, from KidsMode) and kept in SharedPreferences, so the service knows
 * it with the app's activity gone (the system restarts the service with the process).
 *
 * Never a fight: the screen off, the TV's own screensaver, the system's dialogs, the installer, a speech recognizer
 * and the keyboard are left alone; more than five returns in a minute pause the guard for ten (a crash at start, a
 * system screen nobody thought of).
 */
public class UmpGuard extends AccessibilityService {
    private static final String TAG = "UmpGuard";
    private static final String PREFS = "ump_guard";
    private static final long SETTLE_MS = 900;        // another app in front this long: back to UmediaPlus
    private static final int MAX_RETURNS = 5;         // …at most this many times a minute,
    private static final long PAUSE_MS = 10 * 60 * 1000L;   // else the guard rests this long

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Set<String> leaveAlone = new HashSet<>();
    private long windowStart, pausedUntil;
    private int returns;
    private String front = "";

    // ---- from the Qt side (KidsMode.cpp) ---------------------------------------------------------------

    /** Kids mode on or off, as it is now. */
    public static void setKidsMode(Context ctx, boolean on) {
        if (ctx == null) return;
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putBoolean("kids", on).apply();
    }

    /** Is the service turned on in the TV's accessibility settings. */
    public static boolean enabled(Context ctx) {
        if (ctx == null) return false;
        final String list = Settings.Secure.getString(ctx.getContentResolver(), Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES);
        if (list == null) return false;
        final String pkg = ctx.getPackageName(), cls = UmpGuard.class.getName();
        for (String s : list.split(":")) {
            if (s.equalsIgnoreCase(pkg + "/" + cls)) return true;
            if (cls.startsWith(pkg) && s.equalsIgnoreCase(pkg + "/" + cls.substring(pkg.length()))) return true;
        }
        return false;
    }

    /** The TV's accessibility settings, where a grown-up turns the service on or off. False: no such screen. */
    public static boolean openSettings(Context ctx) {
        if (ctx == null) return false;
        try {
            Intent i = new Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            ctx.startActivity(i);
            return true;
        } catch (Exception e) {
            Log.w(TAG, "no accessibility settings screen: " + e);
            return false;
        }
    }

    // ---- the service ----------------------------------------------------------------------------------------

    private boolean kids() {
        return getSharedPreferences(PREFS, MODE_PRIVATE).getBoolean("kids", false);
    }

    @Override
    protected void onServiceConnected() {
        leaveAlone.clear();
        leaveAlone.add(getPackageName());
        leaveAlone.add("android");                    // the system's own dialogs (the chooser, «приложение не отвечает»)
        leaveAlone.add("com.android.systemui");
        // Whoever handles these, whatever the firmware calls them: installing an update, speech recognition,
        // a permission question — and the TV's screensavers and the keyboard.
        final PackageManager pm = getPackageManager();
        addHandlers(pm, new Intent(Intent.ACTION_VIEW).setType("application/vnd.android.package-archive"));
        addHandlers(pm, new Intent(Intent.ACTION_INSTALL_PACKAGE));
        addHandlers(pm, new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH));
        addHandlers(pm, new Intent("android.content.pm.action.REQUEST_PERMISSIONS"));
        try {
            for (ResolveInfo r : pm.queryIntentServices(new Intent("android.service.dreams.DreamService"), 0))
                if (r.serviceInfo != null) leaveAlone.add(r.serviceInfo.packageName);
            for (ResolveInfo r : pm.queryIntentServices(new Intent("android.view.InputMethod"), 0))
                if (r.serviceInfo != null) leaveAlone.add(r.serviceInfo.packageName);
        } catch (Exception e) {
            Log.w(TAG, "could not list screensavers and keyboards: " + e);
        }
        Log.i(TAG, "on; leaves alone " + leaveAlone.size() + " packages; kids mode " + (kids() ? "on" : "off"));
    }

    private void addHandlers(PackageManager pm, Intent i) {
        try {
            for (ResolveInfo r : pm.queryIntentActivities(i, PackageManager.MATCH_DEFAULT_ONLY))
                if (r.activityInfo != null) leaveAlone.add(r.activityInfo.packageName);
        } catch (Exception ignored) {
        }
    }

    // Since 06.11.2026 the service is also the remote's (UmpKeys): outside kids mode «Домой» opens UmediaPlus's own
    // Home (held: the TV's launcher), the voice key is Трой's push-to-talk while UmediaPlus is in front, and unknown
    // keys are logged. Everything else passes untouched.
    @Override
    protected boolean onKeyEvent(KeyEvent e) {
        final int k = e.getKeyCode();
        if (k == KeyEvent.KEYCODE_HOME || k == KeyEvent.KEYCODE_APP_SWITCH) {
            if (kids() && SystemClock.uptimeMillis() >= pausedUntil) {
                if (e.getAction() == KeyEvent.ACTION_UP) {
                    Log.i(TAG, (k == KeyEvent.KEYCODE_HOME ? "Home" : "recent apps") + " in kids mode: staying in UmediaPlus");
                    if (!UmpActivity.resumed()) bringBack("key");
                    else if (k == KeyEvent.KEYCODE_HOME) UmpKeys.openHome(this);   // the kids Home page
                }
                return true;   // the down and the up are both ours: the launcher never hears it
            }
            if (k == KeyEvent.KEYCODE_HOME) return UmpKeys.homeKey(this, e);
            return false;
        }
        return UmpKeys.onKey(e, true);
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent ev) {
        if (ev == null || ev.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) return;
        final CharSequence p = ev.getPackageName();
        front = p == null ? "" : p.toString();
        if (!kids() || leaveAlone.contains(front)) return;
        // Another app in front: if it stays there, UmediaPlus comes back. A dialog over UmediaPlus leaves it
        // resumed and is not touched.
        handler.removeCallbacks(check);
        handler.postDelayed(check, SETTLE_MS);
    }

    private final Runnable check = new Runnable() {
        @Override
        public void run() {
            if (!kids() || UmpActivity.resumed() || leaveAlone.contains(front)) return;
            final PowerManager power = (PowerManager) getSystemService(POWER_SERVICE);
            if (power != null && !power.isInteractive()) return;   // the screen is off: nobody to bring back
            bringBack("window " + front);
        }
    };

    private void bringBack(String why) {
        final long now = SystemClock.uptimeMillis();
        if (now < pausedUntil) return;
        if (now - windowStart > 60 * 1000L) { windowStart = now; returns = 0; }
        if (++returns > MAX_RETURNS) {
            pausedUntil = now + PAUSE_MS;
            Log.w(TAG, "more than " + MAX_RETURNS + " returns in a minute - resting for ten minutes");
            return;
        }
        // What the launcher's own tile does: the app's task to the front as it was (UmpActivity is singleTop).
        Intent i = getPackageManager().getLeanbackLaunchIntentForPackage(getPackageName());
        if (i == null) i = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (i == null) return;
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
        try {
            startActivity(i);
            Log.i(TAG, "back to UmediaPlus (" + why + ")");
        } catch (Exception e) {
            Log.w(TAG, "could not bring UmediaPlus back: " + e);
        }
    }

    @Override
    public void onInterrupt() {
    }
}
