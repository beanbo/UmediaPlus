package org.umediaplus;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioTrack;
import android.os.SystemClock;
import java.util.ArrayDeque;
import java.util.Arrays;
import org.json.JSONException;
import org.json.JSONObject;

/** Decodes no containers. Ear supplies ordered PCM16 mono at 24 kHz. */
final class UmpLiveAudio {
    private static final int RATE = 24000;
    private static final int MAX_CHUNKS = 24;
    private static final int HEADER = 8;
    private static final int LEVEL_SAMPLES = RATE / 50;  // 20 ms of PCM per RMS reading
    private static volatile Sink current;

    private UmpLiveAudio() { }

    static synchronized void start(String id, boolean diagnostics) {
        if (current != null && current.active && !id.isEmpty() && id.equals(current.id)) return;
        stop();
        Sink next = new Sink(id, diagnostics);
        current = next;
        next.thread.start();
    }

    static synchronized void stop() {
        Sink prev = current;
        current = null;
        if (prev != null) prev.close();
    }

    static void push(byte[] pcm) {
        Sink sink = current;
        if (sink != null) sink.offer(pcm);
    }

    /** Three 0..100 bands packed into bytes at the playback head, or -1 after the buffer drains. */
    static int playbackMeter() {
        Sink sink = current;
        return sink == null ? -1 : sink.levelAtHead();
    }

    private static long uint(byte[] data, int at) {
        long value = 0;
        for (int i = 0; i < 4; i++) value = (value << 8) | (data[at + i] & 255);
        return value;
    }

    private static final class Chunk {
        final byte[] data;
        final long receivedAt;

        Chunk(byte[] data, long receivedAt) {
            this.data = data;
            this.receivedAt = receivedAt;
        }

        int samples() { return data.length / 2; }
    }

    private static final class Sink implements Runnable {
        final ArrayDeque<Chunk> queue = new ArrayDeque<>();
        final Thread thread = new Thread(this, "UmpLiveAudio");
        final String id;
        final boolean diagnostics;
        volatile boolean active = true;
        volatile AudioTrack track;
        long nextSeq, nextSample, rxFrames, rxSamples, seqGapFrames, seqGapSamples, invalidFrames;
        long pendingSamples, queueDrop, queuePeak, writeSamples, writeErrors, maxWaitMs;
        long lastReport, playedAtStop = -1;
        int underrunsAtStop = -1;
        final int[] levels = new int[128];  // RMS, low and high bands at the same playback position
        long squareSum;
        double lowPass, midPass, lowSquares, highSquares;

        Sink(String id, boolean diagnostics) {
            this.id = id;
            this.diagnostics = diagnostics;
            lastReport = SystemClock.elapsedRealtime();
            thread.setDaemon(true);
        }

        void offer(byte[] packet) {
            final long now = SystemClock.elapsedRealtime();
            synchronized (this) {
                if (!active) return;
                int prefix = diagnostics ? HEADER : 0;
                if (packet.length <= prefix || ((packet.length - prefix) & 1) != 0) {
                    invalidFrames++;
                    return;
                }
                int samples = (packet.length - prefix) / 2;
                if (diagnostics) {
                    long seq = uint(packet, 0), sample = uint(packet, 4);
                    if (seq < nextSeq || sample < nextSample) {
                        invalidFrames++;
                        return;
                    }
                    seqGapFrames += seq - nextSeq;
                    seqGapSamples += sample - nextSample;
                    nextSeq = seq + 1;
                    nextSample = sample + samples;
                }
                rxFrames++;
                rxSamples += samples;
                if (queue.size() == MAX_CHUNKS) {
                    int dropped = queue.removeFirst().samples();
                    pendingSamples -= dropped;
                    queueDrop += dropped;
                }
                byte[] pcm = diagnostics ? Arrays.copyOfRange(packet, prefix, packet.length) : packet;
                queue.addLast(new Chunk(pcm, now));
                pendingSamples += samples;
                queuePeak = Math.max(queuePeak, pendingSamples);
                notifyAll();
                if (now - lastReport < 5000) return;
                lastReport = now;
            }
            report(false);
        }

        private synchronized Chunk take() throws InterruptedException {
            while (active && queue.isEmpty()) wait();
            if (!active) return null;
            Chunk chunk = queue.removeFirst();
            pendingSamples -= chunk.samples();
            maxWaitMs = Math.max(maxWaitMs, SystemClock.elapsedRealtime() - chunk.receivedAt);
            return chunk;
        }

        private long played() {
            AudioTrack out = track;
            if (playedAtStop >= 0 || out == null) return Math.max(0, playedAtStop);
            try {
                return Math.min(writeSamples, Integer.toUnsignedLong(out.getPlaybackHeadPosition()));
            } catch (IllegalStateException ignored) { return 0; }
        }

        private static float loudness(long squares, int count) {
            if (squares == 0) return 0f;
            double db = 10.0 * Math.log10(squares / (count * 1073741824.0));
            return (float) Math.max(0.0, Math.min(1.0, (db + 52.0) / 46.0));
        }

        private synchronized void wrote(byte[] data, int offset, int bytes) {
            int inWindow = (int) (writeSamples % LEVEL_SAMPLES);
            for (int i = offset; i + 1 < offset + bytes; i += 2) {
                int sample = (data[i] & 255) | (data[i + 1] << 8);
                squareSum += sample * sample;
                lowPass += .112 * (sample - lowPass);  // ~450 Hz at 24 kHz
                midPass += .449 * (sample - midPass);  // ~2.3 kHz
                lowSquares += lowPass * lowPass;
                highSquares += (sample - midPass) * (sample - midPass);
                writeSamples++;
                if (++inWindow == LEVEL_SAMPLES) {
                    int slot = (int) (((writeSamples - 1) / LEVEL_SAMPLES) % levels.length);
                    levels[slot] = meter(LEVEL_SAMPLES);
                    inWindow = 0;
                    squareSum = 0;
                    lowSquares = highSquares = 0;
                }
            }
        }

        private int meter(int samples) {
            return Math.round(100 * loudness(squareSum, samples))
                 | (Math.round(100 * loudness((long) lowSquares, samples)) << 8)
                 | (Math.round(100 * loudness((long) highSquares, samples)) << 16);
        }

        synchronized int levelAtHead() {
            if (!active || track == null) return -1;
            long head = played();
            if (head >= writeSamples || writeSamples - head > (levels.length - 1) * LEVEL_SAMPLES) return -1;
            long window = head / LEVEL_SAMPLES;
            if (window == writeSamples / LEVEL_SAMPLES)
                return meter((int) (writeSamples % LEVEL_SAMPLES));
            return levels[(int) (window % levels.length)];
        }

        private int underruns() {
            AudioTrack out = track;
            if (underrunsAtStop >= 0 || out == null) return Math.max(0, underrunsAtStop);
            try { return out.getUnderrunCount(); } catch (IllegalStateException ignored) { return 0; }
        }

        private void report(boolean finalRecord) {
            if (!diagnostics || id.isEmpty()) return;
            JSONObject data = new JSONObject();
            try {
                synchronized (this) {
                    if (!active && !finalRecord) return;
                    long head = played();
                    data.put("op", "stats").put("id", id).put("final", finalRecord)
                        .put("rx_frames", rxFrames).put("rx_samples", rxSamples)
                        .put("seq_gap_frames", seqGapFrames).put("seq_gap_samples", seqGapSamples)
                        .put("invalid_frames", invalidFrames).put("queue_drop_samples", queueDrop)
                        .put("queue_peak_samples", queuePeak).put("write_samples", writeSamples)
                        .put("write_error_samples", writeErrors).put("played_samples", head)
                        .put("underruns", underruns()).put("max_wait_ms", maxWaitMs)
                        .put("stop_discard_samples", finalRecord ? Math.max(0, rxSamples - queueDrop - writeErrors - head) : 0);
                }
                String json = data.toString();
                if (finalRecord) UmpListener.note("HAIKU Live audio TV " + json);
                UmpVoiceLink.send(UmpVoiceLink.LIVE_CONTROL, json);
            } catch (JSONException ignored) { }
        }

        private static final float LIVE_GAIN = 2.0f;     // +6 dB voice boost for GPT-Live playback
        private static final float LIMIT_KNEE = 0.72f;
        private static final float LIMIT_CEIL = 0.92f;

        /** Boosts 16-bit LE mono PCM in place with a C1-smooth soft-knee peak limiter (no hard clipping). */
        private static byte[] boostPcm(byte[] src, int offset, int size) {
            byte[] dst = new byte[size];
            final float head = LIMIT_CEIL - LIMIT_KNEE;
            for (int i = 0; i + 1 < size; i += 2) {
                int lo = src[offset + i] & 0xff;
                int hi = src[offset + i + 1];
                float x = ((short) ((hi << 8) | lo)) / 32768f * LIVE_GAIN;
                float ax = Math.abs(x);
                if (ax > LIMIT_KNEE) {
                    float y = LIMIT_KNEE + head * (float) Math.tanh((ax - LIMIT_KNEE) / head);
                    x = x < 0f ? -y : y;
                }
                int s = Math.round(x * 32767f);
                if (s > 32767) s = 32767;
                else if (s < -32768) s = -32768;
                dst[i] = (byte) (s & 0xff);
                dst[i + 1] = (byte) ((s >> 8) & 0xff);
            }
            return dst;
        }

        @Override public void run() {
            AudioTrack out = null;
            try {
                int block = AudioTrack.getMinBufferSize(RATE, AudioFormat.CHANNEL_OUT_MONO,
                        AudioFormat.ENCODING_PCM_16BIT);
                if (block <= 0) throw new IllegalStateException("PCM24 playback unavailable");
                out = new AudioTrack.Builder()
                        .setAudioAttributes(new AudioAttributes.Builder()
                                .setUsage(AudioAttributes.USAGE_ASSISTANT)
                                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build())
                        .setAudioFormat(new AudioFormat.Builder().setSampleRate(RATE)
                                .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
                        .setTransferMode(AudioTrack.MODE_STREAM)
                        .setBufferSizeInBytes(Math.max(block, 9600)).build();
                track = out;
                if (!active) return;
                out.play();
                while (active) {
                    Chunk chunk = take();
                    if (chunk == null) break;
                    byte[] pcm = chunk.data;
                    int offset = 0;
                    while (active && offset < pcm.length) {
                        int size = Math.min(pcm.length - offset, 4 * LEVEL_SAMPLES);  // at most 40 ms per write
                        byte[] boosted = boostPcm(pcm, offset, size);
                        int written = out.write(boosted, 0, size, AudioTrack.WRITE_BLOCKING);
                        if (written <= 0) {
                            synchronized (this) { if (active) writeErrors += (pcm.length - offset) / 2; }
                            break;
                        }
                        wrote(boosted, 0, written);
                        offset += written;
                    }
                }
            } catch (InterruptedException ignored) {
                // The remote's Back button and a lost Ear link both end the session immediately.
            } catch (RuntimeException err) {
                if (active) {
                    UmpListener.note("HAIKU Live audio: " + err.getClass().getSimpleName());
                    UmpVoiceLink.send(UmpVoiceLink.LIVE_CONTROL, "{\"op\":\"stop\"}");
                }
            } finally {
                report(true);
                track = null;
                if (out != null) out.release();
            }
        }

        void close() {
            final AudioTrack out;
            synchronized (this) {
                playedAtStop = played();
                underrunsAtStop = underruns();
                active = false;
                queue.clear();
                pendingSamples = 0;
                out = track;
                notifyAll();
            }
            thread.interrupt();
            if (out != null) {
                try { out.pause(); out.flush(); } catch (IllegalStateException ignored) { }
            }
        }
    }
}
