package org.umediaplus;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.view.KeyEvent;

import org.qtproject.qt.android.bindings.QtActivity;

/**
 * The app's activity. It is Qt's own QtActivity plus the two callbacks Qt does not surface to us.
 *
 *  - onActivityResult: voice search is an activity (RecognizerIntent), and its answer arrives here.
 *    Qt's base class uses this callback for its own dialogs, so anything that is not ours is passed
 *    straight through untouched.
 *  - onNewIntent: the launcher's "continue watching" row starts us with a deep link. When the app is
 *    already running, that link arrives HERE and not in onCreate — and Android does not update
 *    getIntent() by itself, so without the setIntent() below the app would keep answering with the
 *    link it was originally launched from and every subsequent click would reopen the first episode.
 *
 * Subclassing QtActivity is the supported way to do this; the manifest names this class, and the
 * android.app.lib_name meta-data the Qt loader needs stays exactly as it was.
 *
 * It also says whether it is in front (resumed()): kids mode's guard (UmpGuard) brings it back when it is not;
 * and restart() starts the app over for Settings' «Перезапустить».
 */
public class UmpActivity extends QtActivity {

    private static volatile boolean sResumed = false;
    private static native void nativeUmediaCheckClosed(String request, String choice);
    private final UmpUmediaCheck umediaCheck = new UmpUmediaCheck(this, UmpActivity::nativeUmediaCheckClosed);

    public static boolean showUmediaCheck(Context ctx, String request) {
        if (!(ctx instanceof UmpActivity) || !sResumed || request == null || request.isEmpty()) return false;
        UmpActivity host = (UmpActivity) ctx;
        host.runOnUiThread(() -> {
            if (sResumed) host.umediaCheck.show(request);
            else nativeUmediaCheckClosed(request, "cancel");
        });
        return true;
    }

    public static void cancelUmediaCheck(Context ctx, String request) {
        if (ctx instanceof UmpActivity) {
            UmpActivity host = (UmpActivity) ctx;
            host.runOnUiThread(() -> host.umediaCheck.cancel(request));
        }
    }

    /** This activity is in front (between onResume and onPause). */
    public static boolean resumed() { return sResumed; }

    /**
     * «Перезапустить» in Settings (Updater.restart): the app again, in a fresh process. The new task is asked for
     * first, while we are in front (Android 10+ lets no app start itself from the background), and then the
     * process ends at once: the relaunch must land in a NEW process — Qt cannot start a second time in the one it
     * already ran in, and a still-living process would get the activity back. Returns only when there is no
     * launch intent to start (nothing is done then).
     */
    public static void restart(Context ctx) {
        PackageManager pm = ctx.getPackageManager();
        Intent i = pm.getLeanbackLaunchIntentForPackage(ctx.getPackageName());
        if (i == null) i = pm.getLaunchIntentForPackage(ctx.getPackageName());
        ComponentName c = i != null ? i.getComponent() : null;
        if (c == null) return;
        ctx.startActivity(Intent.makeRestartActivityTask(c));
        Runtime.getRuntime().exit(0);
    }

    @Override
    protected void onResume() {
        super.onResume();
        sResumed = true;
        UmpKeys.onActivityResumed();   // «Домой» pressed in another app: Home now
    }

    @Override
    protected void onPause() {
        sResumed = false;
        umediaCheck.finish("cancel");
        UmpKeys.cancel();              // the voice key still down: that press ends here
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        umediaCheck.finish("cancel");
        super.onDestroy();
    }

    // The remote's voice key (push-to-talk for Трой) and the unknown-key telemetry, for keys the system lets
    // through to the app (UmpKeys; with the accessibility service on, UmpGuard sees them first).
    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        if (UmpKeys.onKey(event, false)) return true;
        if (TroyLiveScene.remoteKey(this, event)) return true;
        return super.dispatchKeyEvent(event);
    }

    @Override
    public void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
    }

    // Memory pressure as the system reports it, into tv_debug.log (UmpMem, DebugRelay).
    @Override
    public void onTrimMemory(int level) {
        UmpMem.trim(level);
        super.onTrimMemory(level);
    }

    @Override
    public void onLowMemory() {
        UmpMem.trim(-1);
        super.onLowMemory();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        setIntent(intent);            // before super, so anything reading getIntent() sees the new one
        super.onNewIntent(intent);
        if (intent != null && Intent.ACTION_MAIN.equals(intent.getAction())
                && intent.hasCategory(Intent.CATEGORY_HOME)) {
            UmpKeys.onHomeIntent();
            return;
        }
        UmpDeepLink.deliver(intent);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        if (requestCode == UmpVoice.REQUEST) {
            UmpVoice.deliver(resultCode, data);
            return;
        }
        super.onActivityResult(requestCode, resultCode, data);
    }
}
