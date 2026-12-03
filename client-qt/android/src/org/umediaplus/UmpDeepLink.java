package org.umediaplus;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;

/**
 * Turns a launch URI into a "open this title at this episode" instruction for the native side.
 *
 * The links come from the TV launcher's own "continue watching" row (see UmpWatchNext), so the shape
 * is ours to define and is deliberately dull:
 *
 *     umediaplus://title/tt0903747?s=2&e=5
 *
 * The season/episode pair is optional — a film carries neither.
 *
 * Cold start and warm start take different routes and both have to work: onCreate's intent is read
 * once the QML side is up (pending()), while a link arriving at an already-running app comes through
 * UmpActivity.onNewIntent and is pushed with deliver().
 */
public final class UmpDeepLink {

    private static native void nativeOpen(String id, int season, int episode);

    private UmpDeepLink() { }

    /** Read the intent the activity was started with. Safe to call before anything has arrived. */
    public static void pending(Activity activity) {
        if (activity != null)
            deliver(activity.getIntent());
    }

    public static void deliver(Intent intent) {
        if (intent == null)
            return;
        final Uri uri = intent.getData();
        if (uri == null || !"umediaplus".equals(uri.getScheme()))
            return;
        // umediaplus://title/<id> — the id is the first path segment, the host says what kind of
        // thing it is (only "title" today, but the host is there so a later "search" or "person"
        // link does not have to break the format).
        if (!"title".equals(uri.getHost()))
            return;
        final java.util.List<String> segs = uri.getPathSegments();
        if (segs == null || segs.isEmpty())
            return;
        final String id = segs.get(0);
        if (id == null || id.isEmpty())
            return;
        nativeOpen(id, intParam(uri, "s"), intParam(uri, "e"));
    }

    private static int intParam(Uri uri, String key) {
        try {
            final String v = uri.getQueryParameter(key);
            return v == null || v.isEmpty() ? 0 : Integer.parseInt(v);
        } catch (Exception e) {
            return 0;
        }
    }
}
