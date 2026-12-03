package org.umediaplus.avi;

import java.util.concurrent.atomic.AtomicLong;

/**
 * Counters and telemetry shared between the AVI extractor (which runs on ExoPlayer's loader
 * thread, one instance per media period) and UmpExoPlayer (which reads them for getStatsJson()).
 *
 * The extractors are created deep inside ProgressiveMediaSource, so the player cannot reach them;
 * instead the factory hands every extractor it creates this one object. Counters are per media:
 * UmpExoPlayer calls {@link #reset()} from open().
 */
public final class AviStats {

    /** Receives the "avi: ..." telemetry lines (UmpExoPlayer forwards them to drainLog()). */
    public interface LogSink {
        void log(String line);
    }

    /** Not-coded (vop_coded=0) MPEG-4 VOPs removed before the decoder, incl. packed placeholders. */
    public final AtomicLong nvopsDropped = new AtomicLong();
    /** Packed-bitstream chunks (two VOPs in one chunk) split into separate samples. */
    public final AtomicLong packedUnpacked = new AtomicLong();
    /** B-VOPs seen in the stream (0 for the I/P-only LostFilm class). */
    public final AtomicLong bframes = new AtomicLong();
    /** Open-GOP B-VOPs dropped right after a seek/start because their past reference is gone. */
    public final AtomicLong leadingBDropped = new AtomicLong();
    /** Longest run of consecutive not-coded VOPs seen so far (the "Decoder stuck" trigger). */
    public final AtomicLong longestNvopRun = new AtomicLong();

    /** Set once the first VOL says MPEG-4 Advanced Simple (or B-frames / packed are seen). */
    private volatile boolean mpeg4Asp;
    /** Hint from the gateway probe (/api/streams video.bframes) before the extractor knows. */
    private volatile boolean hintAsp;

    private volatile LogSink sink;

    public void setLogSink(LogSink sink) {
        this.sink = sink;
    }

    public void reset() {
        nvopsDropped.set(0);
        packedUnpacked.set(0);
        bframes.set(0);
        leadingBDropped.set(0);
        longestNvopRun.set(0);
        mpeg4Asp = false;
        hintAsp = false;
    }

    public void setHintAsp(boolean asp) {
        hintAsp = asp;
    }

    void setMpeg4Asp(boolean asp) {
        mpeg4Asp = asp;
    }

    /** True when the current media's MPEG-4 video needs an ASP-capable decoder. */
    public boolean isMpeg4Asp() {
        return mpeg4Asp || hintAsp;
    }

    void log(String message) {
        LogSink s = sink;
        if (s != null) {
            s.log("avi: " + message);
        }
    }

    /** {"nvopsDropped":N,"packedUnpacked":N,"bframes":N,"leadingBDropped":N,"longestNvopRun":N}. */
    public String toJson() {
        return "{\"nvopsDropped\":" + nvopsDropped.get()
                + ",\"packedUnpacked\":" + packedUnpacked.get()
                + ",\"bframes\":" + bframes.get()
                + ",\"leadingBDropped\":" + leadingBDropped.get()
                + ",\"longestNvopRun\":" + longestNvopRun.get() + "}";
    }
}
