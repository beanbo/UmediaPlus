package org.umediaplus.exo;

import java.util.Arrays;
import java.util.Locale;

/**
 * «Ровная громкость»: quiet scenes louder, loud scenes quieter, and every film near the same level, so
 * one volume setting suits them all (asked for on 06.11.2026 after «Я, робот»: whispers, then explosions).
 *
 * Plain Java on interleaved 16-bit PCM, no Android or Media3 types: GainNormalizeProcessor runs it in
 * the ExoPlayer audio sink, and tests/leveller runs the same file on the PC over real film audio.
 *
 * Four stages, all without latency (a 32-frame block's gain is computed from that block; the limiter
 * also sees the next block of the same buffer):
 *
 *  1. Detector: the stereo the TV will play (a 5.1 track weighted the way a stereo downmix folds it),
 *     K-weighted (ITU-R BS.1770, the curve LUFS meters use: bass rumble counts less, the voice band a
 *     little more), mean square per block.
 *  2. Slow leveller: the loudness over ~0.4 s is steered towards TARGET_DB at RATIO:1 both ways, within
 *     +MAX_BOOST_DB / -MAX_CUT_DB. Going down is quick (0.5 s), coming back up slow (2 s), so a pause in
 *     the dialogue does not pump the room tone up; below GATE_DB (a silence) the gain holds. This is the
 *     stage that makes a quietly mixed film and a loud one end up alike.
 *  3. Fast compressor above the target (5 ms attack, 250 ms release): the first second of an explosion,
 *     before the slow stage has come down.
 *  4. Peak limiter at -1 dBFS, instant attack, 80 ms release. The clamp after it is a rounding guard.
 *
 * With five or more channels (5.1, 7.1) the centre channel, where the dialogue is, is lifted by
 * CENTRE_LIFT_DB before the TV downmixes it. Switching on or off fades over FADE_S, so a toggle in the
 * middle of a film does not click.
 *
 * The volume boost above 100 (the red HUD) is applied here too: one more gain in front of the limiter.
 */
public final class Leveller {

    public static final int BLOCK = 32;

    static final double TARGET_DB = -20.0;
    static final double RATIO = 4.0;
    static final double MAX_BOOST_DB = 13.0;
    static final double MAX_CUT_DB = 18.0;
    static final double GATE_DB = -48.0;
    static final double REL_GATE_DB = 12.0;     // BS.1770-style relative gate in dB: pauses >12 dB below active speech hold gain
    static final double LOUDNESS_TAU_S = 0.4;
    static final double PROG_UP_TAU_S = 0.8;    // active program level (dB) rises quickly on speech/music
    static final double PROG_DOWN_TAU_S = 3.5;  // decays in dB so quiet scenes after explosions open within ~3-4 s
    static final double GAIN_DOWN_TAU_S = 0.6;
    static final double GAIN_UP_TAU_S = 3.5;
    static final double COMP_THRESHOLD_DB = TARGET_DB + 3.5;
    static final double COMP_RATIO = 4.0;
    static final double COMP_KNEE_DB = 6.0;
    static final double COMP_ATTACK_S = 0.005;
    static final double COMP_RELEASE_S = 0.30;
    static final double LIMIT_RELEASE_S = 0.08;
    static final double CEILING = 32767.0 * 0.8912509381337456;   // -1 dBFS
    static final double CENTRE_LIFT_DB = 3.0;
    static final double FADE_S = 0.25;

    private static final double FULL_SCALE_SQ = 32768.0 * 32768.0;
    private static final double LIFT = Math.pow(10, CENTRE_LIFT_DB / 20);
    private static final double TINY = 1e-15;

    // ---- format ----
    private int channels;
    private int rate;
    private double[] weights = new double[0];
    private int centre = -1;

    // ---- K-weighting per channel (ITU-R BS.1770): summing energy after per-channel filtering avoids
    //      stereo phase cancellation on wide music / LtRt surround-encoded 2.0 tracks (09.12.2026). ----
    private double sb0, sb1, sb2, sa1, sa2;
    private double ha1, ha2;
    private double[] x1 = new double[0], x2 = new double[0];
    private double[] y1 = new double[0], y2 = new double[0];
    private double[] z1 = new double[0], z2 = new double[0];

    // ---- per-block coefficients ----
    private double loudCoef, progUpCoef, progDownCoef, attCoef, relCoef, downCoef, upCoef, limRelCoef, fadeStep;

    // ---- state ----
    private double loudEnv;      // mean square over ~0.4 s
    private double progDb = -60; // running active program level in dB (0.8 s up / 3.5 s down) for the relative gate
    private double fastEnv;      // mean square, 5 ms up / 300 ms down
    private double agcDb;        // the slow leveller's gain
    private double limR = 1;     // limiter reduction, 0..1
    private double amount;       // 0 = off .. 1 = on (the fade)
    private double prevGain = 1; // gain at the end of the previous block
    private double prevLift = 1;
    private boolean idle = true; // neutral: output == input

    // ---- per-buffer scratch ----
    private double[] blkGain = new double[0];
    private double[] blkPeak = new double[0];
    private double[] blkLift = new double[0];

    // ---- statistics for the telemetry: written on the audio thread, read anywhere (approximate) ----
    private static final int HIST = 90;   // 1 dB bins, -90..0 dB
    private final int[] histIn = new int[HIST];
    private final int[] histOut = new int[HIST];
    private int statEvery = 150;          // blocks between two samples (~0.1 s)
    private int statCountdown;
    private double statAgcMin = 99, statAgcMax = -99, statCompMin, statLimMin;
    private volatile boolean statReset;

    /** Sets the format. A new format (or the first call) starts from the neutral state. */
    public void configure(int channelCount, int sampleRate) {
        int ch = Math.max(1, channelCount);
        int sr = Math.max(8000, sampleRate);
        if (ch == channels && sr == rate) return;
        channels = ch;
        rate = sr;
        weights = detectorWeights(ch);
        centre = ch >= 5 ? 2 : -1;   // FL FR FC ... in Android's and FFmpeg's order alike
        x1 = new double[ch];
        x2 = new double[ch];
        y1 = new double[ch];
        y2 = new double[ch];
        z1 = new double[ch];
        z2 = new double[ch];

        double k = Math.tan(Math.PI * 1681.974450955533 / sr);
        double q = 0.7071752369554196;
        double vh = Math.pow(10, 3.999843853973347 / 20);
        double vb = Math.pow(vh, 0.4996667741545416);
        double a0 = 1 + k / q + k * k;
        sb0 = (vh + vb * k / q + k * k) / a0;
        sb1 = 2 * (k * k - vh) / a0;
        sb2 = (vh - vb * k / q + k * k) / a0;
        sa1 = 2 * (k * k - 1) / a0;
        sa2 = (1 - k / q + k * k) / a0;
        k = Math.tan(Math.PI * 38.13547087602444 / sr);
        q = 0.5003270373238773;
        a0 = 1 + k / q + k * k;
        ha1 = 2 * (k * k - 1) / a0;
        ha2 = (1 - k / q + k * k) / a0;

        double blockS = (double) BLOCK / sr;
        loudCoef = Math.exp(-blockS / LOUDNESS_TAU_S);
        progUpCoef = Math.exp(-blockS / PROG_UP_TAU_S);
        progDownCoef = Math.exp(-blockS / PROG_DOWN_TAU_S);
        attCoef = Math.exp(-blockS / COMP_ATTACK_S);
        relCoef = Math.exp(-blockS / COMP_RELEASE_S);
        downCoef = Math.exp(-blockS / GAIN_DOWN_TAU_S);
        upCoef = Math.exp(-blockS / GAIN_UP_TAU_S);
        limRelCoef = Math.exp(-blockS / LIMIT_RELEASE_S);
        fadeStep = blockS / FADE_S;
        statEvery = Math.max(1, (int) Math.round(0.1 / blockS));
        reset();
    }

    public int channels() {
        return channels;
    }

    /** Back to neutral (a new stream, or after the fade-out finished). */
    public void reset() {
        Arrays.fill(x1, 0);
        Arrays.fill(x2, 0);
        Arrays.fill(y1, 0);
        Arrays.fill(y2, 0);
        Arrays.fill(z1, 0);
        Arrays.fill(z2, 0);
        loudEnv = fastEnv = 0;
        progDb = -60;
        agcDb = 0;
        limR = 1;
        amount = 0;
        prevGain = 1;
        prevLift = 1;
        idle = true;
    }

    /** A seek: the filters forget the old waveform, the film's level stays known. */
    public void flush() {
        Arrays.fill(x1, 0);
        Arrays.fill(x2, 0);
        Arrays.fill(y1, 0);
        Arrays.fill(y2, 0);
        Arrays.fill(z1, 0);
        Arrays.fill(z2, 0);
    }

    /** False when the samples would come out unchanged: off, no boost, nothing left to fade out. */
    public boolean active(boolean on, double boost) {
        return on || boost > 1.0001 || !idle;
    }

    /**
     * Processes {@code frames} interleaved frames of {@code pcm} in place.
     *
     * @param on    «Ровная громкость» is switched on
     * @param boost linear gain on top (1 = none; the player's volume above 100)
     */
    public void process(short[] pcm, int frames, boolean on, double boost) {
        if (frames <= 0 || channels == 0) return;
        if (!active(on, boost)) return;
        idle = false;
        if (statReset) clearStats();
        final int ch = channels;
        final int nb = (frames + BLOCK - 1) / BLOCK;
        if (blkGain.length < nb) {
            int n = Math.max(nb, 64);
            blkGain = new double[n];
            blkPeak = new double[n];
            blkLift = new double[n];
        }
        final double fadeTarget = on ? 1 : 0;
        final double[] w = weights;
        final int c0 = centre;

        // Pass 1: per-channel K-weighted energy, envelopes, relative-gated AGC and fast compressor.
        for (int b = 0; b < nb; b++) {
            final int f0 = b * BLOCK;
            final int n = Math.min(BLOCK, frames - f0);
            if (amount < fadeTarget) amount = Math.min(1, amount + fadeStep);
            else if (amount > fadeTarget) amount = Math.max(0, amount - fadeStep);
            final double lift = c0 >= 0 ? 1 + amount * (LIFT - 1) : 1;

            double sumSq = 0;
            double peak = 0;
            for (int c = 0; c < ch; c++) {
                final double wc = w[c];
                final boolean isCentre = (c == c0);
                if (wc <= 0) {
                    for (int i = 0; i < n; i++) {
                        double s = pcm[(f0 + i) * ch + c];
                        double a = s < 0 ? -s : s;
                        if (a > peak) peak = a;
                    }
                    continue;
                }
                double px1 = x1[c], px2 = x2[c], py1 = y1[c], py2 = y2[c], pz1 = z1[c], pz2 = z2[c];
                double chSq = 0;
                for (int i = 0; i < n; i++) {
                    double s = pcm[(f0 + i) * ch + c];
                    if (isCentre) s *= lift;
                    double a = s < 0 ? -s : s;
                    if (a > peak) peak = a;
                    double y = sb0 * s + sb1 * px1 + sb2 * px2 - sa1 * py1 - sa2 * py2;
                    double z = y - 2 * py1 + py2 - ha1 * pz1 - ha2 * pz2;
                    px2 = px1;
                    px1 = s;
                    py2 = py1;
                    py1 = y;
                    pz2 = pz1;
                    pz1 = z;
                    chSq += z * z;
                }
                // Denormals after a long silence would slow the filter down to a crawl on a TV CPU.
                x1[c] = Math.abs(px1) < TINY ? 0 : px1;
                x2[c] = Math.abs(px2) < TINY ? 0 : px2;
                y1[c] = Math.abs(py1) < TINY ? 0 : py1;
                y2[c] = Math.abs(py2) < TINY ? 0 : py2;
                z1[c] = Math.abs(pz1) < TINY ? 0 : pz1;
                z2[c] = Math.abs(pz2) < TINY ? 0 : pz2;
                sumSq += wc * chSq;
            }

            final double ms = sumSq / n / FULL_SCALE_SQ;
            loudEnv = ms + (loudEnv - ms) * loudCoef;
            fastEnv = ms > fastEnv ? ms + (fastEnv - ms) * attCoef : ms + (fastEnv - ms) * relCoef;
            final double level = 10 * Math.log10(loudEnv + 1e-12);
            if (level > GATE_DB) {
                progDb = level > progDb
                        ? level + (progDb - level) * progUpCoef
                        : level + (progDb - level) * progDownCoef;
                double want = (TARGET_DB - level) * (1 - 1 / RATIO);
                if (want > MAX_BOOST_DB) want = MAX_BOOST_DB;
                else if (want < -MAX_CUT_DB) want = -MAX_CUT_DB;
                if (want < agcDb) {
                    // Turning down: always track louder passages promptly.
                    agcDb = want + (agcDb - want) * downCoef;
                } else if (level >= progDb - REL_GATE_DB) {
                    // Turning up: hold through short dialogue pauses; lift sustained quiet scenes.
                    agcDb = want + (agcDb - want) * upCoef;
                }
            }
            final double compDb = -reductionDb(10 * Math.log10(fastEnv + 1e-12) + agcDb);
            final double gainDb = amount * (agcDb + compDb);
            blkGain[b] = boost * Math.pow(10, gainDb / 20);
            blkPeak[b] = peak;
            blkLift[b] = lift;

            if (--statCountdown <= 0) {
                statCountdown = statEvery;
                if (level > -89) {
                    histIn[bin(level)]++;
                    histOut[bin(level + gainDb + 20 * Math.log10(limR))]++;
                }
                if (amount > 0.99) {
                    statAgcMin = Math.min(statAgcMin, agcDb);
                    statAgcMax = Math.max(statAgcMax, agcDb);
                    statCompMin = Math.min(statCompMin, compDb);
                }
            }
        }

        // Pass 2: the limiter (looking one block ahead inside this buffer), then the gain ramps.
        final boolean neutral = amount == 0 && boost <= 1.0001;
        final double ceiling = neutral ? 32767.0 : CEILING;
        double g0 = prevGain;
        double l0 = prevLift;
        for (int b = 0; b < nb; b++) {
            final int f0 = b * BLOCK;
            final int n = Math.min(BLOCK, frames - f0);
            final double g = blkGain[b];
            double cap = ceiling / Math.max(1, blkPeak[b]);
            if (b + 1 < nb) cap = Math.min(cap, ceiling / Math.max(1, blkPeak[b + 1]));
            final double need = Math.min(1, cap / g);
            limR = Math.min(need, 1 + (limR - 1) * limRelCoef);   // instant attack, 80 ms release
            final double g1 = g * limR;
            final double l1 = blkLift[b];
            final double gStep = (g1 - g0) / n;
            final double lStep = (l1 - l0) / n;
            for (int i = 0; i < n; i++) {
                final double gi = g0 + gStep * (i + 1);
                final int base = (f0 + i) * ch;
                for (int c = 0; c < ch; c++) {
                    double v = pcm[base + c] * gi;
                    if (c == c0) v *= l0 + lStep * (i + 1);
                    if (v > CEILING_GUARD) v = CEILING_GUARD;
                    else if (v < -CEILING_GUARD) v = -CEILING_GUARD;
                    pcm[base + c] = (short) (v < 0 ? v - 0.5 : v + 0.5);
                }
            }
            g0 = g1;
            l0 = l1;
            if (limR < 1) statLimMin = Math.min(statLimMin, 20 * Math.log10(limR));
        }
        prevGain = g0;
        prevLift = l0;

        // Faded out completely and back at unity: the next buffers are copied untouched.
        if (neutral && Math.abs(prevGain - 1) < 1e-4 && Math.abs(prevLift - 1) < 1e-4 && limR > 0.9999) {
            reset();
        }
    }

    private static final double CEILING_GUARD = 32767.0;

    /** Static curve of the fast compressor: dB of reduction for a level, soft knee. */
    static double reductionDb(double levelDb) {
        double over = levelDb - COMP_THRESHOLD_DB;
        if (2 * over < -COMP_KNEE_DB) return 0;
        double slope = 1 - 1 / COMP_RATIO;
        if (2 * Math.abs(over) <= COMP_KNEE_DB) {
            double x = over + COMP_KNEE_DB / 2;
            return slope * x * x / (2 * COMP_KNEE_DB);
        }
        return slope * over;
    }

    private static int bin(double db) {
        int i = (int) Math.floor(db + HIST);
        return i < 0 ? 0 : (i >= HIST ? HIST - 1 : i);
    }

    private void clearStats() {
        statReset = false;
        Arrays.fill(histIn, 0);
        Arrays.fill(histOut, 0);
        statAgcMin = 99;
        statAgcMax = -99;
        statCompMin = 0;
        statLimMin = 0;
    }

    /**
     * What the leveller did since the previous call, for the telemetry: the short-term loudness in and
     * out as 10th/50th/95th percentiles (dB, K-weighted), the slow gain's range, the deepest compressor
     * and limiter reduction. Empty when nothing was measured.
     */
    public String takeStats() {
        int[] in = histIn.clone();
        int[] out = histOut.clone();
        double agcMin = statAgcMin, agcMax = statAgcMax, comp = statCompMin, lim = statLimMin;
        statReset = true;
        int total = 0;
        for (int v : in) total += v;
        if (total == 0) return "";
        StringBuilder sb = new StringBuilder();
        sb.append("{\"ch\":").append(channels)
          .append(",\"in\":").append(percentiles(in, total))
          .append(",\"out\":").append(percentiles(out, total));
        if (agcMax >= agcMin) {
            sb.append(String.format(Locale.ROOT, ",\"gain\":[%.1f,%.1f]", agcMin, agcMax));
        }
        sb.append(String.format(Locale.ROOT, ",\"comp\":%.1f,\"lim\":%.1f}", comp, lim));
        return sb.toString();
    }

    private static String percentiles(int[] h, int total) {
        return "[" + pct(h, total, 0.10) + "," + pct(h, total, 0.50) + "," + pct(h, total, 0.95) + "]";
    }

    private static int pct(int[] h, int total, double p) {
        int want = (int) Math.ceil(total * p);
        int acc = 0;
        for (int i = 0; i < h.length; i++) {
            acc += h[i];
            if (acc >= want) return i - HIST;
        }
        return 0;
    }

    /** Per-channel energy weights matching a stereo downmix without phase cancellation. */
    private static double[] detectorWeights(int ch) {
        double[] w = new double[ch];
        if (ch == 1) {
            w[0] = 1.0;
        } else if (ch == 2) {
            w[0] = w[1] = 0.5;
        } else if (ch == 5) {
            // 5.0: FL FR FC BL BR. Energy weights matching stereo fold-down (centre at -3 dB into both sides = 0.5).
            w[0] = w[1] = 0.5;
            w[2] = 0.5;
            w[3] = w[4] = 0.25;
        } else if (ch >= 6) {
            // 5.1 / 7.1: FL FR FC LFE BL BR [SL SR]; LFE excluded from loudness detector.
            w[0] = w[1] = 0.5;
            w[2] = 0.5;
            w[3] = 0.0;
            double sw = 0.5 / (ch - 4);
            for (int c = 4; c < ch; c++) w[c] = sw;
        } else {
            for (int c = 0; c < ch; c++) w[c] = 1.0 / ch;
        }
        return w;
    }
}
