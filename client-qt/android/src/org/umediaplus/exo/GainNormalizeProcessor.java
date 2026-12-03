package org.umediaplus.exo;

import androidx.annotation.OptIn;
import androidx.media3.common.C;
import androidx.media3.common.audio.BaseAudioProcessor;
import androidx.media3.common.util.UnstableApi;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;

/**
 * The 16-bit PCM stage in front of the AudioTrack, for what AudioTrack volume cannot do (Leveller does
 * the sums; this class only feeds it):
 *
 *  - BOOST: the player's volume goes to 125 (">100 = boost, red HUD", as libVLC allowed); above 100 the
 *    samples are amplified here, through the leveller's limiter, up to 100 the player volume is used.
 *  - «Ровная громкость» (Settings.audioLevel, on by default since 06.11.2026): quiet scenes up, loud ones
 *    down, every film near one level, the dialogue channel of a 5.1 track lifted. See Leveller. Until
 *    then this was a peak compressor (-24 dBFS, 3:1, +8 dB) that was off unless switched on in the
 *    player for that one film: over 15 minutes of «Я, робот» it took the loudness range from 18 to
 *    12.6 LU; the leveller takes it to ~7.
 *
 * Both switch live (the leveller fades). The processor stays active for all 16-bit PCM (a straight copy
 * while neither is on) because an AudioProcessor cannot become active without a sink reconfiguration.
 * Encoded passthrough output (AC3 to an AV receiver) never goes through processors, so both are off there.
 */
@OptIn(markerClass = UnstableApi.class)
public final class GainNormalizeProcessor extends BaseAudioProcessor {

    private final Leveller leveller = new Leveller();
    private volatile float boost = 1f;
    private volatile boolean normalize;
    private volatile int inputChannels;
    private short[] pcm = new short[0];

    public void setBoost(float boost) {
        this.boost = Math.max(1f, Math.min(2f, boost));
    }

    public void setNormalize(boolean on) {
        normalize = on;
    }

    /** Channels of the PCM reaching the sink (6 = the decoder hands over 5.1 and the TV downmixes). */
    public int inputChannels() {
        return inputChannels;
    }

    /** The leveller's numbers since the previous call (JSON object, "" when it measured nothing). */
    public String takeStats() {
        return leveller.takeStats();
    }

    @Override
    protected AudioFormat onConfigure(AudioFormat inputAudioFormat) {
        if (inputAudioFormat.encoding != C.ENCODING_PCM_16BIT) {
            return AudioFormat.NOT_SET; // Inactive: float/24-bit output is not used by this app.
        }
        return inputAudioFormat;
    }

    @SuppressWarnings("deprecation") // Kept: older code paths still call flush() without metadata.
    @Deprecated
    @Override
    protected void onFlush() {
        prepare();
    }

    @Override
    protected void onFlush(StreamMetadata streamMetadata) {
        prepare();
    }

    private void prepare() {
        AudioFormat f = inputAudioFormat;
        inputChannels = f.channelCount;
        leveller.configure(f.channelCount, f.sampleRate);   // no-op for the same format
        leveller.flush();
    }

    @Override
    protected void onReset() {
        leveller.reset();
    }

    @Override
    public void queueInput(ByteBuffer input) {
        int remaining = input.remaining();
        if (remaining == 0) {
            return;
        }
        ByteBuffer out = replaceOutputBuffer(remaining);
        float b = boost;
        boolean on = normalize;
        int ch = Math.max(1, leveller.channels());
        int samples = remaining / (2 * ch) * ch;
        if (samples == 0 || !leveller.active(on, b)) {
            out.put(input);
            out.flip();
            return;
        }
        if (pcm.length < samples) pcm = new short[samples];
        int pos = input.position();
        input.order(ByteOrder.nativeOrder()).asShortBuffer().get(pcm, 0, samples);
        leveller.process(pcm, samples / ch, on, b);
        out.order(ByteOrder.nativeOrder()).asShortBuffer().put(pcm, 0, samples);
        out.position(out.position() + samples * 2);
        // A trailing partial frame (never happens with whole-frame PCM) is copied as is.
        input.position(pos + samples * 2);
        while (input.hasRemaining()) out.put(input.get());
        out.flip();
    }
}
