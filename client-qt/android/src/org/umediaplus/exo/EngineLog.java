package org.umediaplus.exo;

import android.util.Log;
import java.util.ArrayDeque;

/**
 * Telemetry lines for UmpExoPlayer.drainLog(): the C++ side pulls them and forwards them to the
 * gateway's tv_debug.log, where the existing grep recipes expect the prefixes "ENG WARN: ",
 * "ENG ERR: ", "ENG module: ", "avi: ". Written from the exo thread, the loader threads and the
 * audio thread, drained from the Qt thread - hence synchronized. Bounded: if nobody drains (the
 * harness, or telemetry off) the oldest lines go and a single "lines dropped" line says so.
 */
public final class EngineLog {

    private static final String TAG = "UmpExo";
    private static final int MAX_LINES = 400;

    private final ArrayDeque<String> lines = new ArrayDeque<>();
    private int dropped;
    private volatile boolean echoToLogcat = true;

    public void setEchoToLogcat(boolean echo) {
        echoToLogcat = echo;
    }

    public void add(String line) {
        if (echoToLogcat) {
            Log.i(TAG, line);
        }
        synchronized (lines) {
            if (lines.size() >= MAX_LINES) {
                lines.pollFirst();
                dropped++;
            }
            lines.addLast(line);
        }
    }

    public void info(String message) {
        add("ENG " + message);
    }

    public void module(String message) {
        add("ENG module: " + message);
    }

    public void warn(String message) {
        add("ENG WARN: " + message);
    }

    public void error(String message) {
        add("ENG ERR: " + message);
    }

    /** Everything since the last call, '\n'-separated ("" when nothing happened). */
    public String drain() {
        synchronized (lines) {
            if (lines.isEmpty() && dropped == 0) {
                return "";
            }
            StringBuilder sb = new StringBuilder(lines.size() * 64);
            if (dropped > 0) {
                sb.append("ENG WARN: ").append(dropped).append(" log lines dropped (not drained)");
                dropped = 0;
            }
            for (String l : lines) {
                if (sb.length() > 0) sb.append('\n');
                sb.append(l);
            }
            lines.clear();
            return sb.toString();
        }
    }
}
