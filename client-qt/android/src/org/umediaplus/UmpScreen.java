package org.umediaplus;

import android.app.Activity;
import android.graphics.Bitmap;
import android.os.Handler;
import android.os.Build;
import androidx.annotation.RequiresApi;
import android.os.HandlerThread;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.ArrayDeque;

/**
 * «Трой, что на экране?» — the pictures of Haiku.cpp's screen shot, every one copied with PixelCopy
 * from our own surfaces (nothing is captured from other apps), on this class's own thread:
 *  - captureScreen: Qt's UI from Qt's own SurfaceView — not read back through Qt, whose
 *    QQuickWindow::grabWindow() held the GUI thread for 4-5 s with the 4K screensaver on the GPU —
 *    and, for the player, the film's current frame, which is not in Qt's scene at all: it plays on its
 *    own SurfaceView under the translucent window. Both come back together, as pixels, via nativeShot;
 *  - captureWindow: the activity's own window (the music page), as a JPEG file via nativeFrame.
 */
public final class UmpScreen {

    private static native void nativeFrame(String path, String error);
    // Pixels are the Bitmaps' own bytes (ARGB_8888 is RGBA in memory, premultiplied), at most 1280
    // wide; null together with an error when that copy failed (video: "" and null when not asked for).
    private static native void nativeShot(byte[] ui, int uiWidth, int uiHeight, String uiError,
                                          byte[] video, int videoWidth, int videoHeight, String videoError);

    private static Handler handler;

    private UmpScreen() { }

    private static synchronized Handler handler() {
        if (handler == null) {
            HandlerThread thread = new HandlerThread("UmpScreen");
            thread.start();
            handler = new Handler(thread.getLooper());
        }
        return handler;
    }

    private static SurfaceView videoView() {
        SurfaceView v = null;
        try {
            v = UmpExoPlayer.currentVideoView();
        } catch (Throwable ignored) {
            // an APK without Media3 cannot load UmpExoPlayer: libVLC's plane below is the only one
        }
        if (v == null && UmpVout.sLast != null) v = UmpVout.sLast.getVideoView();
        return v;
    }

    /**
     * Qt's surface: the largest visible SurfaceView of Qt's own classes (org.qtproject…QtSurface) in
     * the window — the video plane's SurfaceViews are ours and are skipped. UI thread (the view tree).
     */
    private static SurfaceView qtSurface(View root) {
        SurfaceView best = null;
        ArrayDeque<View> todo = new ArrayDeque<>();
        if (root != null) todo.add(root);
        while (!todo.isEmpty()) {
            View v = todo.poll();
            if (v.getVisibility() != View.VISIBLE) continue;
            if (v instanceof SurfaceView) {
                if (v.getClass().getName().startsWith("org.qtproject.")
                        && (best == null || (long) v.getWidth() * v.getHeight()
                                            > (long) best.getWidth() * best.getHeight()))
                    best = (SurfaceView) v;
            } else if (v instanceof ViewGroup) {
                ViewGroup g = (ViewGroup) v;
                for (int i = 0; i < g.getChildCount(); i++) todo.add(g.getChildAt(i));
            }
        }
        return best;
    }

    /** One captureScreen request: both halves, delivered together. Touched on the UmpScreen thread only. */
    private static final class Shot {
        int pending;
        byte[] ui;
        int uiW, uiH;
        String uiError = "";
        byte[] video;
        int videoW, videoH;
        String videoError = "";

        void fail(boolean isUi, String error) {
            if (isUi) uiError = error; else videoError = error;
        }

        void done() {
            if (--pending != 0)
                return;
            try {
                nativeShot(ui, uiW, uiH, uiError, video, videoW, videoH, videoError);
            } catch (Throwable ignored) {
                // never take this thread (and with it the app) down over a screenshot
            }
        }
    }

    private static byte[] pixels(Bitmap bmp) {
        ByteBuffer buf = ByteBuffer.allocate(bmp.getByteCount());
        bmp.copyPixelsToBuffer(buf);
        return buf.array();
    }

    private static void failLater(Handler h, final Shot shot, final boolean isUi, final String error) {
        h.post(new Runnable() {
            @Override public void run() {
                shot.fail(isUi, error);
                shot.done();
            }
        });
    }

    /** Copies `v` at most 1280 wide; the result lands in `shot` on the UmpScreen thread. */
    @RequiresApi(24)
    private static void copy(SurfaceView v, final Handler h, final Shot shot, final boolean isUi) {
        try {
            if (v == null || v.getHolder() == null || v.getHolder().getSurface() == null
                || !v.getHolder().getSurface().isValid() || v.getWidth() <= 0 || v.getHeight() <= 0) {
                failLater(h, shot, isUi, isUi ? "no Qt surface" : "no video surface");
                return;
            }
            int w = Math.min(1280, v.getWidth());
            int ht = Math.max(1, Math.round(w * (float) v.getHeight() / v.getWidth()));
            final Bitmap bmp = Bitmap.createBitmap(w, ht, Bitmap.Config.ARGB_8888);
            PixelCopy.request(v, bmp, new PixelCopy.OnPixelCopyFinishedListener() {
                @Override public void onPixelCopyFinished(int result) {
                    try {
                        if (result != PixelCopy.SUCCESS) {
                            shot.fail(isUi, (isUi ? "PixelCopy ui " : "PixelCopy ") + result);
                        } else if (isUi) {
                            shot.ui = pixels(bmp);
                            shot.uiW = bmp.getWidth();
                            shot.uiH = bmp.getHeight();
                        } else {
                            shot.video = pixels(bmp);
                            shot.videoW = bmp.getWidth();
                            shot.videoH = bmp.getHeight();
                        }
                    } catch (Throwable t) {
                        shot.fail(isUi, String.valueOf(t));
                    } finally {
                        bmp.recycle();
                    }
                    shot.done();
                }
            }, h);
        } catch (Throwable t) {
            failLater(h, shot, isUi, String.valueOf(t));
        }
    }

    /**
     * Qt's UI and, with withVideo, the film's current frame. Returns at once; answers via nativeShot,
     * on the UmpScreen thread.
     */
    public static void captureScreen(final Activity a, final boolean withVideo) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.N) {
            String unavailable = "PixelCopy unavailable on Android 6";
            nativeShot(null, 0, 0, unavailable, null, 0, 0, withVideo ? unavailable : "");
            return;
        }
        final Shot shot = new Shot();
        shot.pending = withVideo ? 2 : 1;
        final Handler h;
        try {
            h = handler();
        } catch (Throwable t) {
            nativeShot(null, 0, 0, String.valueOf(t), null, 0, 0, withVideo ? String.valueOf(t) : "");
            return;
        }
        if (a == null || a.getWindow() == null) {
            failLater(h, shot, true, "no window");
            if (withVideo) failLater(h, shot, false, "no window");
            return;
        }
        // The view tree belongs to the UI thread: Qt's surface is looked up there, and both copies are
        // asked for from there in one go, so the UI and the film are taken at the same moment.
        a.runOnUiThread(new Runnable() {
            @Override public void run() {
                SurfaceView qt = null;
                try {
                    qt = qtSurface(a.getWindow().getDecorView());
                } catch (Throwable ignored) {
                    // left null: reported as "no Qt surface"
                }
                copy(qt, h, shot, true);
                if (withVideo) copy(videoView(), h, shot, false);
            }
        });
    }

    /**
     * Copies what the activity's own window shows to `path` — the music page (a WebView drawn in the
     * window) — JPEG at most 1280 wide. Qt's UI and the video plane are surfaces of their own and are
     * not in it. Answers via nativeFrame.
     */
    public static void captureWindow(final Activity a, final String path) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.O) {
            nativeFrame("", "Window capture requires Android 8");
            return;
        }
        try {
            if (a == null || a.getWindow() == null) { nativeFrame("", "no window"); return; }
            final android.view.View d = a.getWindow().getDecorView();
            int w = Math.min(1280, Math.max(1, d.getWidth()));
            int h = Math.max(1, Math.round(w * (float) d.getHeight() / Math.max(1, d.getWidth())));
            final Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            PixelCopy.request(a.getWindow(), bmp, new PixelCopy.OnPixelCopyFinishedListener() {
                @Override public void onPixelCopyFinished(int result) {
                    if (result != PixelCopy.SUCCESS) {
                        bmp.recycle();
                        nativeFrame("", "PixelCopy window " + result);
                        return;
                    }
                    try {
                        FileOutputStream os = new FileOutputStream(new File(path));
                        bmp.compress(Bitmap.CompressFormat.JPEG, 85, os);
                        os.close();
                        nativeFrame(path, "");
                    } catch (Throwable t) {
                        nativeFrame("", String.valueOf(t));
                    } finally {
                        bmp.recycle();
                    }
                }
            }, handler());
        } catch (Throwable t) {
            nativeFrame("", String.valueOf(t));
        }
    }
}
