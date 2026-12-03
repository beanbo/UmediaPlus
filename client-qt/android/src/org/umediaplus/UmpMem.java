package org.umediaplus;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ComponentCallbacks2;
import android.content.Context;
import android.os.Build;
import android.os.Debug;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Memory telemetry for tv_debug.log (DebugRelay.h, «MEM …» lines). 03.11.2026 the owner suspected a leak behind a
 * day of lag: the log had no memory numbers at all, and two deaths of the process (02.11 ~21:19, 30.10 17:43) left
 * no CRASH mark — a kill by the system and a clean exit look the same there. Three things, all read by the Qt side
 * (nothing calls into C++ from here):
 *
 *  - sample(): the process's PSS, Java and native heap, and the system's free memory, once a minute (DebugRelay's
 *    worker thread, never the GUI thread); with full=true also the dumpsys-meminfo summary (Java / native /
 *    graphics / code / stack / other), which walks the process's maps and so runs only every ten minutes.
 *  - trim(): onTrimMemory / onLowMemory as they come (UmpActivity), drained with every shipped batch (2 s).
 *  - exitReasons(): why the previous processes ended (Android 11+), once at start.
 */
public final class UmpMem {
    private static final StringBuilder sEvents = new StringBuilder();

    private UmpMem() {}

    private static long mb(long bytes) { return bytes / (1024 * 1024); }

    /** One line, sizes in MB: «pss 380 java 41/256 native 120 · sys avail 910 low 0 [· java … total …]». */
    public static String sample(Context ctx, boolean full) {
        StringBuilder b = new StringBuilder();
        Runtime rt = Runtime.getRuntime();
        b.append("pss ").append(Debug.getPss() / 1024)
         .append(" java ").append(mb(rt.totalMemory() - rt.freeMemory())).append('/').append(mb(rt.maxMemory()))
         .append(" native ").append(mb(Debug.getNativeHeapAllocatedSize()));
        ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        if (am != null) {
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            b.append(" · sys avail ").append(mb(mi.availMem)).append(" of ").append(mb(mi.totalMem))
             .append(" low ").append(mi.lowMemory ? 1 : 0).append(" (at ").append(mb(mi.threshold)).append(')');
        }
        if (full) {
            Debug.MemoryInfo d = new Debug.MemoryInfo();
            Debug.getMemoryInfo(d);
            b.append(" · java ").append(stat(d, "summary.java-heap"))
             .append(" native ").append(stat(d, "summary.native-heap"))
             .append(" gfx ").append(stat(d, "summary.graphics"))
             .append(" code ").append(stat(d, "summary.code"))
             .append(" stack ").append(stat(d, "summary.stack"))
             .append(" other ").append(stat(d, "summary.private-other"))
             .append(" total ").append(stat(d, "summary.total-pss"));
        }
        return b.toString();
    }

    private static String stat(Debug.MemoryInfo d, String key) {
        try {
            return Long.toString(Long.parseLong(d.getMemoryStat(key)) / 1024);   // KB -> MB
        } catch (RuntimeException e) {
            return "?";
        }
    }

    /** From UmpActivity's onTrimMemory / onLowMemory. */
    public static void trim(int level) {
        String name;
        switch (level) {
            case ComponentCallbacks2.TRIM_MEMORY_RUNNING_MODERATE: name = "RUNNING_MODERATE"; break;
            case ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW: name = "RUNNING_LOW"; break;
            case ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL: name = "RUNNING_CRITICAL"; break;
            case ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN: name = "UI_HIDDEN"; break;
            case ComponentCallbacks2.TRIM_MEMORY_BACKGROUND: name = "BACKGROUND"; break;
            case ComponentCallbacks2.TRIM_MEMORY_MODERATE: name = "MODERATE"; break;
            case ComponentCallbacks2.TRIM_MEMORY_COMPLETE: name = "COMPLETE"; break;
            case -1: name = "onLowMemory"; break;
            default: name = Integer.toString(level);
        }
        if (level == ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN)
            return;   // every trip to the TV's home screen: not news about memory
        Runtime rt = Runtime.getRuntime();
        synchronized (sEvents) {
            sEvents.append("MEM trim ").append(name)
                   .append(" (java ").append(mb(rt.totalMemory() - rt.freeMemory()))
                   .append(" native ").append(mb(Debug.getNativeHeapAllocatedSize())).append(" MB)\n");
        }
    }

    /** The trim events since the last call, one per line, or null. */
    public static String drain() {
        synchronized (sEvents) {
            if (sEvents.length() == 0) return null;
            String s = sEvents.toString();
            sEvents.setLength(0);
            return s;
        }
    }

    /** How the last processes of this app ended, newest first, one per line («» before Android 11). */
    public static String exitReasons(Context ctx) {
        if (Build.VERSION.SDK_INT < 30) return "";
        ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
        if (am == null) return "";
        List<ApplicationExitInfo> list = am.getHistoricalProcessExitReasons(null, 0, 3);
        SimpleDateFormat f = new SimpleDateFormat("dd.MM HH:mm:ss", Locale.ROOT);
        StringBuilder b = new StringBuilder();
        for (ApplicationExitInfo e : list) {
            b.append("MEM previous exit ").append(f.format(new Date(e.getTimestamp())))
             .append(": ").append(reasonName(e.getReason()))
             .append(" status ").append(e.getStatus())
             .append(" importance ").append(e.getImportance())
             .append(" pss ").append(e.getPss() / 1024).append(" rss ").append(e.getRss() / 1024).append(" MB");
            String d = e.getDescription();
            if (d != null && !d.isEmpty()) b.append(" — ").append(d);
            b.append('\n');
        }
        return b.toString();
    }

    private static String reasonName(int r) {
        switch (r) {
            case ApplicationExitInfo.REASON_EXIT_SELF: return "EXIT_SELF";
            case ApplicationExitInfo.REASON_SIGNALED: return "SIGNALED";
            case ApplicationExitInfo.REASON_LOW_MEMORY: return "LOW_MEMORY";
            case ApplicationExitInfo.REASON_CRASH: return "CRASH (Java)";
            case ApplicationExitInfo.REASON_CRASH_NATIVE: return "CRASH_NATIVE";
            case ApplicationExitInfo.REASON_ANR: return "ANR";
            case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "INITIALIZATION_FAILURE";
            case ApplicationExitInfo.REASON_PERMISSION_CHANGE: return "PERMISSION_CHANGE";
            case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE: return "EXCESSIVE_RESOURCE_USAGE";
            case ApplicationExitInfo.REASON_USER_REQUESTED: return "USER_REQUESTED";
            case ApplicationExitInfo.REASON_USER_STOPPED: return "USER_STOPPED";
            case ApplicationExitInfo.REASON_DEPENDENCY_DIED: return "DEPENDENCY_DIED";
            case ApplicationExitInfo.REASON_OTHER: return "OTHER";
            default: return "UNKNOWN(" + r + ")";
        }
    }
}
