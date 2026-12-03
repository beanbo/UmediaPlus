package org.umediaplus.exo;

import android.os.SystemClock;
import androidx.annotation.Nullable;
import androidx.annotation.OptIn;
import androidx.media3.common.C;
import androidx.media3.common.ParserException;
import androidx.media3.common.util.UnstableApi;
import androidx.media3.datasource.DataSourceException;
import androidx.media3.datasource.HttpDataSource;
import androidx.media3.exoplayer.upstream.LoadErrorHandlingPolicy;
import androidx.media3.exoplayer.upstream.Loader;
import java.io.FileNotFoundException;
import java.io.IOException;

/**
 * Network errors on a TV at home are transient: Wi-Fi hiccups, the router, the CDN resetting a
 * connection. libVLC gave up and the QML stall watchdog had to kick it with seeks. Here a
 * transient failure is retried FOREVER (the player keeps buffering and resumes by itself), with a
 * capped backoff 0.5 s, 1 s, 2 s ... 5 s; each retry is logged as "ENG WARN: load retry N: <cause>".
 * What is not transient fails fast so the player can report an error (and the C++ side can fall back
 * to libVLC before the first frame): HTTP 4xx other than 408/429 after 3 attempts (the CDN link
 * expired or never existed), and the errors Media3 itself treats as fatal (unparseable media,
 * missing local file, cleartext blocked, reading past the end).
 *
 * "Forever" holds only once the media has shown a picture. Before its first frame a failing load
 * gets a time budget (PRE_START_BUDGET_MS since open, and at least two failures, so a single hiccup
 * of a slow start is still retried): retried silently past it, the player sat "buffering" until the
 * C++ side's 30 s no-picture watchdog handed the file to libVLC and PINNED it there as a file this
 * engine cannot play - a CDN 503 wave or a gateway restart at open cost the episode ExoPlayer for
 * the rest of the run. Giving up here surfaces as ERROR_CODE_IO_*, which the C++ side falls back on
 * without pinning. A time budget, not an attempt count: with the 10 s connect / 15 s read timeouts
 * six attempts take a minute, and Media3 resets its errorCount whenever a few bytes got through.
 * The counters (loadErrors(), lastError(), lastErrorAtMs()) go into the stats JSON so that the
 * watchdog can tell "still failing to load" from "loaded but no picture" on its own.
 */
@OptIn(markerClass = UnstableApi.class)
public final class UmpLoadErrorPolicy implements LoadErrorHandlingPolicy {

    private static final int FATAL_HTTP_ATTEMPTS = 3;
    private static final long PRE_START_BUDGET_MS = 12_000;
    private static final int PRE_START_MIN_ERRORS = 2;
    private final EngineLog log;

    // Per media (onOpen() resets them). Written on ExoPlayer's playback thread (getRetryDelayMsFor)
    // and on the exo thread (onOpen/onStarted), read from both - hence volatile.
    private volatile long openedAtMs;
    private volatile boolean started;
    private volatile int loadErrors;
    private volatile long lastErrorAtMs;
    private volatile String lastError = "";

    public UmpLoadErrorPolicy(EngineLog log) {
        this.log = log;
    }

    /** A new media is being opened (elapsedRealtime). */
    public void onOpen(long nowMs) {
        openedAtMs = nowMs;
        started = false;
        loadErrors = 0;
        lastErrorAtMs = 0;
        lastError = "";
    }

    /** The media showed its first frame: from here on transient load errors are retried forever. */
    public void onStarted() {
        started = true;
    }

    /** Load errors of the current media so far (every retry counts). */
    public int loadErrors() {
        return loadErrors;
    }

    /** elapsedRealtime of the last load error of the current media, 0 if none. */
    public long lastErrorAtMs() {
        return lastErrorAtMs;
    }

    public String lastError() {
        return lastError;
    }

    @Nullable
    @Override
    public FallbackSelection getFallbackSelectionFor(FallbackOptions fallbackOptions,
                                                     LoadErrorInfo loadErrorInfo) {
        return null; // Single-URL progressive media: nothing to fall back to.
    }

    @Override
    public long getRetryDelayMsFor(LoadErrorInfo info) {
        IOException e = info.exception;
        int attempt = info.errorCount;
        long now = SystemClock.elapsedRealtime();
        String what = describe(e);
        lastError = what;
        lastErrorAtMs = now;
        int errors = ++loadErrors; // only this (playback) thread increments
        if (e instanceof HttpDataSource.InvalidResponseCodeException) {
            int code = ((HttpDataSource.InvalidResponseCodeException) e).responseCode;
            if (code >= 400 && code < 500 && code != 408 && code != 429) {
                if (attempt >= FATAL_HTTP_ATTEMPTS) {
                    log.error("load failed: HTTP " + code + " after " + attempt + " attempts");
                    return C.TIME_UNSET;
                }
            }
        } else if (isFatal(e)) {
            log.error("load failed (not retried): " + what);
            return C.TIME_UNSET;
        }
        if (!started && errors >= PRE_START_MIN_ERRORS && now - openedAtMs >= PRE_START_BUDGET_MS) {
            // TIME_UNSET = DONT_RETRY_FATAL: onPlayerError with ERROR_CODE_IO_* (see the class comment).
            log.error("load failed before the first frame (" + errors + " errors in "
                    + (now - openedAtMs) + " ms): " + what);
            return C.TIME_UNSET;
        }
        long delay = Math.min(5000L, 500L << Math.min(4, Math.max(0, attempt - 1)));
        log.warn("load retry " + attempt + ": " + what + " (next try in " + delay + " ms)");
        return delay;
    }

    @Override
    public int getMinimumLoadableRetryCount(int dataType) {
        return Integer.MAX_VALUE;
    }

    private static boolean isFatal(IOException e) {
        return e instanceof ParserException
                || e instanceof FileNotFoundException
                || e instanceof HttpDataSource.CleartextNotPermittedException
                || e instanceof Loader.UnexpectedLoaderException
                || DataSourceException.isCausedByPositionOutOfRange(e);
    }

    static String describe(@Nullable Throwable e) {
        if (e == null) return "unknown";
        StringBuilder sb = new StringBuilder(e.getClass().getSimpleName());
        if (e.getMessage() != null) sb.append(": ").append(e.getMessage());
        Throwable c = e.getCause();
        if (c != null && c != e) {
            sb.append(" <- ").append(c.getClass().getSimpleName());
            if (c.getMessage() != null) sb.append(": ").append(c.getMessage());
        }
        String s = sb.toString();
        return s.length() > 300 ? s.substring(0, 300) : s;
    }
}
