package org.umediaplus.exo;

import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Build;
import android.view.Surface;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicLongArray;

/**
 * «Трой 3D» without HLS: the PC's H.264 frames (LiveRecordStream) straight into a MediaCodec that
 * draws on the TV's video plane. Through HLS a remote key reached the picture in 2.2-2.65 s at best
 * (10.11.2026: a 0.5 s segment, a playlist polled once a second, ExoPlayer's hold-back) - for turning
 * a panorama with the remote that reads as a broken remote. Here a frame is on screen as soon as it
 * is decoded: what is left is the encoder, the LAN and the decoder.
 *
 * No ExoPlayer in here: Media3 has no source for "frames as they come" short of a custom
 * MediaSource + SampleStream + a live clock, and its renderer would still schedule by a media clock
 * that this stream does not have. The owner (UmpExoPlayer) lends the Surface and takes it back for
 * the HLS it falls back to whenever this engine reports anything but a picture.
 *
 * Two threads: "ump-live-in" reads the stream and feeds the decoder, and owns the codec from creating
 * it to releasing it; "ump-live-out" takes decoded frames and releases them to the Surface. The listener
 * is called on those threads.
 *
 * When a frame is shown: the stream's pts are the PC's capture clock, not ours, so only their
 * differences mean anything. The smallest (time decoded - pts) of the last 1-2 s is the path at its
 * fastest; a frame is due MARGIN after that path would have delivered it, which gives a jitter buffer
 * of MARGIN and nothing more. A frame that comes later than that is shown at once - never dropped:
 * it is decoded already, and holding or skipping it buys no latency back.
 */
public final class UmpLiveDirect {
    public interface Listener {
        void onVideoSize(UmpLiveDirect engine, int width, int height);

        void onFirstFrame(UmpLiveDirect engine);

        /**
         * The engine is over by itself and its decoder has let go of the Surface. cleanEnd: the
         * service closed the stream on purpose (the last frame stays on the plane); otherwise `why`
         * says what broke. Never called after stop().
         */
        void onEnded(UmpLiveDirect engine, String why, boolean cleanEnd);
    }

    private static final String MIME = "video/avc";
    private static final int CONNECT_TIMEOUT_MS = 1_500;
    // The PC sends 60 frames a second, a still scene included: three seconds of nothing is a dead line.
    private static final int READ_TIMEOUT_MS = 3_000;
    private static final long MARGIN_NS = 20_000_000L;
    // Hand a frame over this long before it is due: SurfaceFlinger latches it at the vsync at or after
    // its timestamp, and it has to be queued by then.
    private static final long LEAD_NS = 11_000_000L;
    private static final long CLOCK_JUMP_US = 500_000L;
    private static final int RING = 64;

    private final String url;
    private final String userAgent;
    private final Surface surface;
    private final Listener listener;
    private final EngineLog log;
    private final Object lock = new Object();
    private final Thread inThread;

    private volatile boolean stopped;
    private volatile boolean paused;
    private volatile boolean outDone;       // the output thread is told to finish
    private volatile String failure;        // set by the output thread; the input thread reports it
    private volatile LiveRecordStream stream;
    private volatile MediaCodec codec;      // created and released by the input thread only
    private volatile Thread outThread;

    // ---- counters (any thread reads) ----
    private volatile long bytes;
    private volatile long queued;
    private volatile long decoded;
    private volatile long rendered;
    private volatile long skippedInput;     // frames not fed (waiting for a key frame)
    private volatile long lateFrames;       // shown at once because they came after their time
    private volatile long clockResets;
    private volatile float decodeMs = -1;   // input queued -> output ready, smoothed
    private volatile float jitterMs;        // how much later than the fastest path, smoothed
    private volatile float maxJitterMs;     // since the last vitals()
    private volatile String decoderName = "";
    private volatile int width, height;
    private volatile float fps;
    private volatile long connectedAfterMs = -1, decoderAfterMs = -1;
    private final long startedNs = System.nanoTime();

    // pts -> when it was queued, for decodeMs.
    private final AtomicLongArray ringPts = new AtomicLongArray(RING);
    private final AtomicLongArray ringNs = new AtomicLongArray(RING);

    // ---- output thread only ----
    private long minA = Long.MAX_VALUE, minB = Long.MAX_VALUE, bucketStartNs;
    private long firstPtsUs = -1, lastPtsUs = -1, ptsCount;
    private boolean firstShown;

    public UmpLiveDirect(String url, String userAgent, Surface surface, Listener listener, EngineLog log) {
        this.url = url;
        this.userAgent = userAgent;
        this.surface = surface;
        this.listener = listener;
        this.log = log;
        inThread = new Thread(this::runInput, "ump-live-in");
        inThread.setDaemon(true);
    }

    public void start() {
        inThread.start();
    }

    /**
     * Ends the engine and waits (bounded) until its decoder has let go of the Surface. From any
     * thread but the engine's own; nothing is reported to the listener afterwards.
     */
    public void stop() {
        synchronized (lock) {   // not while the decoder is being created: none appears after this
            stopped = true;
        }
        LiveRecordStream s = stream;
        if (s != null) s.close();
        inThread.interrupt();
        try {
            inThread.join(1_500);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        if (codec != null) log.warn("direct: the decoder is still held 1.5 s after stop");
    }

    /** Paused: frames are still decoded (the picture stays current) but not shown. */
    public void setPaused(boolean p) {
        paused = p;
    }

    public long bytes() {
        return bytes;
    }

    public long queued() {
        return queued;
    }

    public long decoded() {
        return decoded;
    }

    public long rendered() {
        return rendered;
    }

    public long skippedInput() {
        return skippedInput;
    }

    public long lateFrames() {
        return lateFrames;
    }

    public String decoderName() {
        return decoderName;
    }

    public float fps() {
        return fps;
    }

    public float decodeMs() {
        return decodeMs;
    }

    public float jitterMs() {
        return jitterMs;
    }

    /** One line for the log: where the frames are and what the path costs. */
    public String vitals() {
        float mj = maxJitterMs;
        maxJitterMs = 0;
        return String.format(Locale.ROOT,
                "in %d dec %d shown %d (decoder holds %d), skipped %d, decode %.0f ms, jitter %.0f ms (max %.0f), "
                        + "late %d, clock resets %d, %d KB, %s %dx%d %.0f fps; connected in %d ms, decoder in %d ms",
                queued, decoded, rendered, Math.max(0, queued - decoded), skippedInput, decodeMs, jitterMs, mj,
                lateFrames, clockResets, bytes / 1024, decoderName, width, height, fps,
                connectedAfterMs, decoderAfterMs);
    }

    // =====================================================================================
    // Input thread: the stream, the decoder's input, the decoder's life
    // =====================================================================================

    private void runInput() {
        String why = null;
        boolean clean = false;
        try {
            LiveRecordStream s = LiveRecordStream.open(url, userAgent, CONNECT_TIMEOUT_MS, READ_TIMEOUT_MS);
            stream = s;
            connectedAfterMs = (System.nanoTime() - startedNs) / 1_000_000;
            LiveRecordStream.Frame f = new LiveRecordStream.Frame();
            boolean waitKey = true;
            while (!stopped && failure == null) {
                if (!s.next(f)) {
                    clean = true;
                    break;
                }
                bytes = s.bytesRead();
                if (waitKey && !f.key) {
                    skippedInput++;
                    continue;
                }
                if (codec == null && !openCodec(f)) break;   // stopped meanwhile
                waitKey = !feed(f);
            }
            if (clean) drain();
        } catch (IOException e) {
            why = e.getClass().getSimpleName() + ": " + e.getMessage();
        } catch (RuntimeException e) {   // MediaCodec.CodecException, IllegalStateException
            why = "decoder: " + e;
        } finally {
            Thread.interrupted();   // stop() interrupts us; the join in releaseCodec() must still wait
            LiveRecordStream s = stream;
            if (s != null) s.close();
            releaseCodec();
            if (!stopped) {
                String f = failure;
                if (f != null) {
                    clean = false;
                    why = f;
                }
                if (!clean && why == null) why = "stopped";
                listener.onEnded(this, clean ? "the stream ended" : why, clean);
            }
        }
    }

    /** The decoder on the Surface, configured from the key frame `key`; false when stop() came first. */
    private boolean openCodec(LiveRecordStream.Frame key) throws IOException {
        byte[] sps = LiveRecordStream.findNal(key.data, key.length, 7);
        byte[] pps = LiveRecordStream.findNal(key.data, key.length, 8);
        Exception last = null;
        // The Surface takes one producer at a time, and the one before us (ExoPlayer's decoder) may
        // still be on its way out: a refused configure is tried again, with a new codec each time.
        for (int attempt = 0; attempt < 8; attempt++) {
            synchronized (lock) {
                if (stopped) return false;
                MediaCodec c = null;
                try {
                    c = MediaCodec.createDecoderByType(MIME);
                    String name = c.getName();
                    MediaFormat fmt = MediaFormat.createVideoFormat(MIME, 1920, 1080);   // the stream says the real size
                    if (sps != null) fmt.setByteBuffer("csd-0", ByteBuffer.wrap(sps));
                    if (pps != null) fmt.setByteBuffer("csd-1", ByteBuffer.wrap(pps));
                    fmt.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 2 << 20);
                    // A frame out for every frame in, no waiting for frames that would reorder (the PC's
                    // encoder makes none): Android 11's key, and Amlogic's own for the TV's decoder
                    // (OMX.amlogic.avc.decoder.awesome2) - the one Moonlight sets for these chips.
                    if (Build.VERSION.SDK_INT >= 30) fmt.setInteger("low-latency", 1);
                    if (name.toLowerCase(Locale.ROOT).contains("amlogic")) fmt.setInteger("vendor.low-latency.enable", 1);
                    if (Build.VERSION.SDK_INT >= 23) fmt.setInteger(MediaFormat.KEY_PRIORITY, 0);
                    c.configure(fmt, surface, null, 0);
                    try {
                        c.setVideoScalingMode(MediaCodec.VIDEO_SCALING_MODE_SCALE_TO_FIT);
                    } catch (RuntimeException ignored) {
                        // The plane is sized by the app anyway.
                    }
                    c.start();
                    decoderName = name;
                    decoderAfterMs = (System.nanoTime() - startedNs) / 1_000_000;
                    codec = c;
                    Thread t = new Thread(this::runOutput, "ump-live-out");
                    t.setDaemon(true);
                    outThread = t;
                    t.start();
                    if (attempt > 0) log.info("direct: decoder configured at try " + (attempt + 1));
                    return true;
                } catch (IOException | RuntimeException e) {
                    last = e;
                    if (c != null) {
                        try {
                            c.release();
                        } catch (RuntimeException ignored) {
                            // Nothing to release then.
                        }
                    }
                }
            }
            try {
                Thread.sleep(60);
            } catch (InterruptedException e) {
                return false;   // stop()
            }
        }
        throw new IOException("no decoder on the plane: " + last);
    }

    /** Queues one frame; false when it could not be fed whole (the next one fed must be a key frame). */
    private boolean feed(LiveRecordStream.Frame f) throws IOException {
        MediaCodec c = codec;
        long t0 = System.nanoTime();
        int idx;
        while (true) {
            if (stopped || failure != null) return true;
            idx = c.dequeueInputBuffer(10_000);
            if (idx >= 0) break;
            // The stream backs up in the socket meanwhile and the service skips us to a key frame; a
            // decoder that takes nothing for two seconds is not coming back.
            if (System.nanoTime() - t0 > 2_000_000_000L) throw new IOException("the decoder takes no input for 2 s");
        }
        ByteBuffer b = c.getInputBuffer(idx);
        if (b == null || b.capacity() < f.length) {
            c.queueInputBuffer(idx, 0, 0, f.ptsUs, 0);
            skippedInput++;
            return false;
        }
        b.clear();
        b.put(f.data, 0, f.length);
        int slot = (int) (queued % RING);
        ringPts.set(slot, f.ptsUs);
        ringNs.set(slot, System.nanoTime());
        c.queueInputBuffer(idx, 0, f.length, f.ptsUs, f.key ? MediaCodec.BUFFER_FLAG_KEY_FRAME : 0);
        queued++;
        return true;
    }

    /** The stream's own end: let the frames already in the decoder reach the screen. */
    private void drain() {
        MediaCodec c = codec;
        if (c == null) return;
        int idx = c.dequeueInputBuffer(20_000);   // end of stream: the decoder gives out what it holds
        if (idx >= 0) c.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM);
        long until = System.nanoTime() + 300_000_000L;
        while (!stopped && failure == null && decoded < queued && System.nanoTime() < until) {
            try {
                Thread.sleep(10);
            } catch (InterruptedException e) {
                return;
            }
        }
    }

    private void releaseCodec() {
        outDone = true;
        Thread t = outThread;
        if (t != null) {
            t.interrupt();
            try {
                t.join(500);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        MediaCodec c = codec;
        if (c == null) return;
        try {
            c.stop();
        } catch (RuntimeException ignored) {
            // In an error state already; release() is what frees the Surface.
        }
        try {
            c.release();
        } catch (RuntimeException e) {
            log.warn("direct: decoder release: " + e);
        }
        codec = null;
    }

    // =====================================================================================
    // Output thread: decoded frames to the Surface
    // =====================================================================================

    private void runOutput() {
        MediaCodec c = codec;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        try {
            while (!outDone && !stopped) {
                int idx = c.dequeueOutputBuffer(info, 10_000);
                if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    outputFormat(c.getOutputFormat());
                    continue;
                }
                if (idx < 0) continue;
                long readyNs = System.nanoTime();
                decoded++;
                noteDecodeTime(info.presentationTimeUs, readyNs);
                if (paused || info.size == 0) {
                    c.releaseOutputBuffer(idx, false);
                    continue;
                }
                long dueNs = schedule(info.presentationTimeUs, readyNs);
                long wait = dueNs - LEAD_NS - readyNs;
                if (wait > 0) {
                    try {
                        Thread.sleep(wait / 1_000_000, (int) (wait % 1_000_000));
                    } catch (InterruptedException e) {
                        c.releaseOutputBuffer(idx, false);
                        return;   // stop() or the end
                    }
                }
                c.releaseOutputBuffer(idx, Math.max(dueNs, System.nanoTime()));
                rendered++;
                noteFrameRate(info.presentationTimeUs);
                if (!firstShown) {
                    firstShown = true;
                    listener.onFirstFrame(this);
                }
            }
        } catch (RuntimeException e) {
            // The decoder died: the input thread reports it (and releases the codec).
            if (!outDone && !stopped) {
                failure = "decoder: " + e;
                LiveRecordStream s = stream;
                if (s != null) s.close();   // wakes the input thread out of its read
            }
        }
    }

    private void outputFormat(MediaFormat f) {
        int w = f.containsKey(MediaFormat.KEY_WIDTH) ? f.getInteger(MediaFormat.KEY_WIDTH) : 0;
        int h = f.containsKey(MediaFormat.KEY_HEIGHT) ? f.getInteger(MediaFormat.KEY_HEIGHT) : 0;
        if (f.containsKey("crop-left") && f.containsKey("crop-right")) {
            w = f.getInteger("crop-right") + 1 - f.getInteger("crop-left");
        }
        if (f.containsKey("crop-top") && f.containsKey("crop-bottom")) {
            h = f.getInteger("crop-bottom") + 1 - f.getInteger("crop-top");
        }
        if (w <= 0 || h <= 0 || (w == width && h == height)) return;
        width = w;
        height = h;
        listener.onVideoSize(this, w, h);
    }

    /** When the frame with this pts, decoded at readyNs, is due on screen (System.nanoTime base). */
    private long schedule(long ptsUs, long readyNs) {
        long off = readyNs / 1000 - ptsUs;
        if (readyNs - bucketStartNs > 1_000_000_000L) {   // the minimum of the last 1-2 s, in two buckets
            minB = minA;
            minA = Long.MAX_VALUE;
            bucketStartNs = readyNs;
        }
        long min = Math.min(minA, minB);
        if (min != Long.MAX_VALUE && Math.abs(off - min) > CLOCK_JUMP_US) {
            // The PC's clock started over (a new capture), or the line stood for half a second: what
            // was the fastest path says nothing about now.
            minA = Long.MAX_VALUE;
            minB = Long.MAX_VALUE;
            min = Long.MAX_VALUE;
            clockResets++;
        }
        // Well ahead of the fastest path so far: the decoder is working through a backlog (the group of
        // pictures a new reader is handed, a stall on the line) - show it now and get to the live edge.
        boolean catchingUp = min != Long.MAX_VALUE && off < min - 5_000;
        if (off < minA) minA = off;
        if (off < min) min = off;
        if (catchingUp) return readyNs;
        float j = (off - min) / 1000f;
        jitterMs = jitterMs * 0.95f + j * 0.05f;
        if (j > maxJitterMs) maxJitterMs = j;
        if ((off - min) * 1000 > MARGIN_NS) lateFrames++;
        return (ptsUs + min) * 1000 + MARGIN_NS;
    }

    private void noteDecodeTime(long ptsUs, long readyNs) {
        for (int i = 0; i < RING; i++) {
            if (ringPts.get(i) == ptsUs) {
                long at = ringNs.get(i);
                if (at > 0 && readyNs >= at) {
                    float ms = (readyNs - at) / 1_000_000f;
                    decodeMs = decodeMs < 0 ? ms : decodeMs * 0.9f + ms * 0.1f;
                }
                return;
            }
        }
    }

    private void noteFrameRate(long ptsUs) {
        if (firstPtsUs < 0 || ptsUs <= lastPtsUs) {   // the first frame, or the clock started over
            firstPtsUs = ptsUs;
            ptsCount = 0;
        }
        lastPtsUs = ptsUs;
        ptsCount++;
        if (ptsCount == 31 || (ptsCount > 31 && ptsCount % 600 == 0)) {
            float raw = (ptsCount - 1) * 1_000_000f / (lastPtsUs - firstPtsUs);
            float best = raw;
            for (float std : new float[] {24f, 25f, 30f, 50f, 60f}) {
                if (Math.abs(raw - std) <= std * 0.06f) best = std;   // a few skipped frames are not a new rate
            }
            fps = best;
        }
    }
}
