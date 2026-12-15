package org.umediaplus;

import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaPlayer;
import android.media.MediaRecorder;
import android.media.audiofx.Visualizer;
import android.os.Handler;
import android.os.Looper;

/**
 * The always-on microphone behind the app's voice assistant («Трой», src/Haiku.cpp): the TV's own microphone array, cut into
 * phrases, each phrase handed to the native side, which asks Home Assistant what was said.
 *
 * Why CAMCORDER: on the Yandex TV Station (YNDX-00101, Android 11) it is the only source routed to
 * the built-in far-field array that carries speech. VOICE_RECOGNITION / VOICE_COMMUNICATION /
 * UNPROCESSED land on a separate mono input that stays silent, MIC / DEFAULT give a flat raw channel
 * with no speech in it (probe of 15.10.2026, docs/17-android-tv.md). The stream comes with the TV's
 * own sound already removed — a film playing at the time never showed up in the phrases — and Alice
 * keeps recording the same array alongside without either side being silenced.
 *
 * Phrase cutting is plain energy against a running noise floor: the floor is measured over the first
 * second, then follows quiet frames quickly and louder ones within a few seconds (a TV turned up is a
 * new floor, not one endless phrase). A phrase starts after 200 ms above floor + rise, ends after
 * 900 ms back under it (700 ms cut «начни уборку в | зале» in two at the pause before the room) — 1.2 s once it holds
 * 4 s of sound, a long phrase has pauses to find a word in —, has only a 60 s fuse (a 10 s cap cut long phrases
 * until 26.10.2026), and keeps 500 ms from before its start so the first
 * syllable — the wake word — is not clipped. With «Трой Ear» switched on every frame also streams to
 * the PC (UmpVoiceLink), which then decides itself; these phrases stay as the fallback. Phrases go out through JNI straight from this thread:
 * the callback only copies the bytes, so reading never stalls (the probe that shipped clips from its
 * reading thread lost 3-4 s of audio per clip).
 *
 * The answer is spoken with MediaPlayer from a file the native side has already downloaded (HA
 * streams TTS chunked from a one-shot URL, which MediaPlayer refuses). The microphone keeps cutting
 * phrases while it plays — echo cancellation keeps our own voice out — but marks them, and the native
 * side takes only «Трой, …» from them: that is how he can be interrupted (stopSay).
 */
public final class UmpListener {

    // A finished phrase, and an early look at one still being spoken; id ties the two together,
    // duringSpeech says our own answer was playing (then only a «Трой, …» phrase counts).
    private static native void nativePhrase(byte[] pcm16le, int rate, double peakDb, int id, boolean duringSpeech);
    private static native void nativePeek(byte[] pcm16le, int rate, int id, boolean duringSpeech);
    private static native void nativeNote(String line);
    // The spoken answer: started (with its length) and finished, and its loudness while it plays.
    // Трой's on-screen spark (UmpTroy) reads the loudness straight from here.
    private static native void nativeSpeech(boolean speaking, int durationMs);
    private static native void nativeLevel(float level);

    private static final int RATE = 16000;
    private static final int FRAME = RATE / 10;          // 100 ms

    private static final Object LOCK = new Object();
    private static Thread thread;
    // Each start() gets its own generation; a loop reads only while it is the current one. stop()
    // then start() in quick succession therefore never lets the old loop's exit stop the new one.
    private static volatile int generation;
    private static volatile boolean live;
    private static volatile double rise = 10.0;
    private static volatile long muteUntil;
    private static volatile boolean hearing;            // a phrase in progress: Haiku keeps «Слушаю» up meanwhile
    private static boolean submitRequested;             // under LOCK, taken after the next full microphone frame
    private static MediaPlayer player;
    private static Visualizer visualizer;
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static final Runnable levelTick = new Runnable() {
        @Override public void run() {
            Visualizer v = visualizer;
            if (v == null) return;
            try {
                Visualizer.MeasurementPeakRms m = new Visualizer.MeasurementPeakRms();
                v.getMeasurementPeakRms(m);
                // mRms is in millibels, -9600 (silence) .. 0 (full scale); speech sits around -3500.
                float level = Math.max(0f, Math.min(1f, (m.mRms + 6000) / 4500f));
                UmpTroy.voiceLevel = level;
                MediaPlayer mp = player;
                if (mp != null) UmpTroy.voicePosMs = mp.getCurrentPosition();   // the card scrolls with it
                nativeLevelSafe(level);
            } catch (Throwable ignored) {
            }
            main.postDelayed(this, 50);
        }
    };

    private static void nativeLevelSafe(float l) {
        try { nativeLevel(l); } catch (Throwable ignored) { }
    }

    private static void speechSafe(boolean on, int ms) {
        try { nativeSpeech(on, ms); } catch (Throwable ignored) { }
    }

    private static void startLevels(MediaPlayer p) {
        stopLevels();
        try {
            Visualizer v = new Visualizer(p.getAudioSessionId());
            v.setMeasurementMode(Visualizer.MEASUREMENT_MODE_PEAK_RMS);
            v.setEnabled(true);
            visualizer = v;
            main.post(levelTick);
        } catch (Throwable t) {
            note("HAIKU say: no level meter (" + t + ")");
        }
    }

    private static void stopLevels() {
        main.removeCallbacks(levelTick);
        if (visualizer != null) {
            try { visualizer.setEnabled(false); visualizer.release(); } catch (Throwable ignored) { }
            visualizer = null;
        }
        UmpTroy.voiceLevel = 0f;
        UmpTroy.voicePosMs = -1;
        nativeLevelSafe(0f);
    }

    private UmpListener() { }

    static void note(String s) {           // UmpVoiceLink logs through here too
        try {
            nativeNote(s);
        } catch (Throwable ignored) {
        }
    }

    /** Starts listening (idempotent). False when the microphone could not be opened. */
    public static boolean start(double riseDb) {
        synchronized (LOCK) {
            if (live) return true;
            if (riseDb > 0) rise = riseDb;
            final AudioRecord rec;
            try {
                int min = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
                rec = new AudioRecord(MediaRecorder.AudioSource.CAMCORDER, RATE, AudioFormat.CHANNEL_IN_MONO,
                                      AudioFormat.ENCODING_PCM_16BIT, Math.max(min * 4, RATE * 2));   // 1 s
                if (rec.getState() != AudioRecord.STATE_INITIALIZED) {
                    rec.release();
                    note("HAIKU mic: not initialized");
                    return false;
                }
                rec.startRecording();
                if (rec.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) {
                    rec.release();
                    note("HAIKU mic: refused to record");
                    return false;
                }
            } catch (Throwable t) {
                note("HAIKU mic: " + t);
                return false;
            }
            final int my = ++generation;
            live = true;
            thread = new Thread(new Runnable() {
                @Override public void run() { loop(rec, my); }
            }, "UmpListener");
            thread.start();
            return true;
        }
    }

    public static void stop() {
        synchronized (LOCK) {
            generation++;
            live = false;
            submitRequested = false;
        }
    }

    static boolean requestSubmit() {
        synchronized (LOCK) {
            if (!live) return false;
            submitRequested = true;
            return true;
        }
    }

    public static boolean isRunning() {
        return live;
    }

    /** Somebody is talking into the microphone right now (a phrase in progress). */
    public static boolean hearing() {
        return live && hearing;
    }

    private static double db(short[] b, int n) {
        double sum = 0;
        for (int i = 0; i < n; i++) sum += (double) b[i] * b[i];
        double rms = Math.sqrt(sum / Math.max(1, n));
        return rms < 1e-3 ? -120.0 : 20.0 * Math.log10(rms / 32768.0);
    }

    private static byte[] pcmBytes(short[] s, int len) {
        byte[] out = new byte[len * 2];
        for (int i = 0; i < len; i++) {
            out[2 * i] = (byte) (s[i] & 0xff);
            out[2 * i + 1] = (byte) ((s[i] >> 8) & 0xff);
        }
        return out;
    }

    private static void loop(AudioRecord rec, int my) {
        // The ring is written before the onset test, so it already holds the two frames that started the
        // phrase: 7 frames keep 500 ms from before the first loud one (3 kept only ~100 ms and could clip
        // the «Т» of the name; Amazon keeps 500 ms too).
        final int preRoll = 7;
        final int maxLen = RATE * 60;                   // a fuse (a TV left talking), not a limit: the end is a pause
        final int longAfter = 40;                       // loud frames (4 s): from then on a phrase ends after 1.2 s
        // Early looks at a phrase still being spoken (its first 0.75 s and 1.4 s with the old 3-frame
        // pre-roll): the native side runs STT on them and, when the wake word is there, shows Трой at
        // once — and stops his own voice if he is talking — instead of waiting for the phrase to end.
        // They fire at the same moment after the onset as before; the longer pre-roll only adds 400 ms
        // in front (left at 0.75 s, the first look would come one frame after the onset — useless).
        final int extraRoll = FRAME * (preRoll - 3);
        final int[] peekAt = { RATE * 3 / 4 + extraRoll, RATE * 14 / 10 + extraRoll };
        short[] frame = new short[FRAME];
        short[][] ring = new short[preRoll][FRAME];
        short[] phrase = new short[maxLen + FRAME * preRoll];
        int ringPos = 0, ringFill = 0;
        double floor = 0;
        int calib = 0;
        double calibSum = 0;
        boolean inSpeech = false, startedSpeaking = false;
        int loud = 0, quiet = 0, len = 0, loudFrames = 0, phraseNo = 0, peeks = 0;
        double peak = -120;
        note("HAIKU mic: listening (CAMCORDER " + RATE + " Hz)");
        try {
            while (generation == my) {
                int got = 0;
                while (got < FRAME && generation == my) {
                    int k = rec.read(frame, got, FRAME - got);
                    if (k <= 0) {
                        note("HAIKU mic: read error " + k);
                        break;
                    }
                    got += k;
                }
                if (got < FRAME) break;
                final boolean submit;
                synchronized (LOCK) {
                    if (generation != my) break;
                    submit = submitRequested;
                    submitRequested = false;
                }
                double d = db(frame, FRAME);
                final boolean speaking = System.currentTimeMillis() < muteUntil;
                // Every frame, the first second included, also goes to the PC's ear (UmpVoiceLink, off
                // unless switched on). The submit flag travels with the final audio, in capture order.
                // Wrapped: offer() catches its own errors, but a class that fails to load or verify must not
                // end this loop (and the microphone) — the link is optional, listening is not.
                try {
                    int flags = (speaking ? UmpVoiceLink.F_TROY_SPEAKING : 0)
                                | (inSpeech ? UmpVoiceLink.F_TV_IN_SPEECH : 0)
                                | (submit ? UmpVoiceLink.F_SUBMIT : 0);
                    UmpVoiceLink.offer(frame, flags, calib < 10 ? d : floor);
                } catch (Throwable ignored) {
                }
                if (calib < 10) {                     // first second: measure the room
                    calibSum += d;
                    if (++calib == 10) {
                        floor = calibSum / 10;
                        note("HAIKU mic: floor " + Math.round(floor) + " dB");
                    }
                    continue;
                }
                // While our own answer plays the TV's echo cancellation keeps it out of this source, so
                // the room is still heard — that is what lets «Трой, …» interrupt him. Such phrases go
                // out marked; the native side takes only those that start with the wake word.
                // How loud the room is above its floor — Трой's spark follows it while listening.
                UmpTroy.micLevel = (float) Math.max(0, Math.min(1, (d - floor - 4) / 20.0));
                if (!inSpeech) {
                    if (!speaking) {
                        floor = d < floor ? floor * 0.7 + d * 0.3 : floor * 0.97 + d * 0.03;
                        floor = Math.max(-80, Math.min(-15, floor));
                    }
                    System.arraycopy(frame, 0, ring[ringPos], 0, FRAME);
                    ringPos = (ringPos + 1) % preRoll;
                    if (ringFill < preRoll) ringFill++;
                    loud = d > floor + rise ? loud + 1 : 0;
                    if (loud >= 2) {                  // 200 ms above the floor
                        inSpeech = true;
                        hearing = true;
                        startedSpeaking = speaking;
                        phraseNo++;
                        peeks = 0;
                        quiet = 0;
                        len = 0;
                        loudFrames = loud;
                        peak = d;
                        for (int i = 0; i < ringFill; i++) {
                            System.arraycopy(ring[(ringPos + preRoll - ringFill + i) % preRoll], 0, phrase, len, FRAME);
                            len += FRAME;
                        }
                    }
                } else {
                    System.arraycopy(frame, 0, phrase, len, FRAME);
                    len += FRAME;
                    peak = Math.max(peak, d);
                    if (d > floor + rise) loudFrames++;
                    quiet = d < floor + rise - 3 ? quiet + 1 : 0;
                    if (!submit && peeks < peekAt.length && len >= peekAt[peeks] && quiet < 9) {
                        peeks++;
                        try { nativePeek(pcmBytes(phrase, len), RATE, phraseNo, startedSpeaking || speaking); }
                        catch (Throwable ignored) { }
                    }
                }
                if (inSpeech && (submit || quiet >= (loudFrames >= longAfter ? 12 : 9) || len + FRAME > maxLen)) {
                    inSpeech = false;
                    hearing = false;
                    loud = 0;
                    ringFill = 0;
                    // At least 300 ms of actual sound (a whispered «Трой, …» has less to spare).
                    // Wrapped like nativePeek: a JNI failure must not end the loop (and the microphone).
                    if (loudFrames >= 3) {
                        try { nativePhrase(pcmBytes(phrase, len), RATE, peak, phraseNo, startedSpeaking || speaking); }
                        catch (Throwable ignored) { }
                    }
                }
            }
        } catch (Throwable t) {
            note("HAIKU mic: " + t);
        } finally {
            hearing = false;
            try { rec.stop(); } catch (Throwable ignored) { }
            rec.release();
            synchronized (LOCK) {
                if (generation == my) {              // ended by itself (read error), not by stop()
                    live = false;
                    submitRequested = false;
                }
            }
            note("HAIKU mic: stopped");
        }
    }

    private static final int TTS_BOOST_MB = 300;   // +3.0 dB via Android LoudnessEnhancer on top of normalized Silero
    private static volatile android.media.audiofx.LoudnessEnhancer ttsBoost;

    private static void releaseBoost() {
        android.media.audiofx.LoudnessEnhancer le = ttsBoost;
        ttsBoost = null;
        if (le != null) {
            try { le.setEnabled(false); } catch (Throwable ignored) { }
            try { le.release(); } catch (Throwable ignored) { }
        }
    }

    private static void attachBoost(MediaPlayer p) {
        releaseBoost();
        try {
            int sid = p.getAudioSessionId();
            if (sid <= 0) return;
            android.media.audiofx.LoudnessEnhancer le = new android.media.audiofx.LoudnessEnhancer(sid);
            le.setTargetGain(TTS_BOOST_MB);
            le.setEnabled(true);
            ttsBoost = le;
        } catch (Throwable ignored) {
        }
    }

    private static final int[] MP3_BR_V1_L3 = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    private static final int[] MP3_BR_V2_L3 = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    private static final int[] MP3_SR_V1 = {44100, 48000, 32000, 0};
    private static final int[] MP3_SR_V2 = {22050, 24000, 16000, 0};
    private static final int[] MP3_SR_V25 = {11025, 12000, 8000, 0};

    /** Exact frame-counted MP3 duration (ms), or -1 if not Layer 3 MP3. Avoids MediaPlayer's 10x VBR-without-Xing bug. */
    private static int mp3DurationMs(String path) {
        if (path == null) return -1;
        java.io.File f = new java.io.File(path);
        long lenLong = f.length();
        if (lenLong < 32 || lenLong > 4 * 1024 * 1024) return -1;
        byte[] data = new byte[(int) lenLong];
        try (java.io.FileInputStream in = new java.io.FileInputStream(f)) {
            int off = 0;
            while (off < data.length) {
                int r = in.read(data, off, data.length - off);
                if (r <= 0) break;
                off += r;
            }
            int n = off;
            int pos = 0;
            if (n >= 10 && data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
                int sz = ((data[6] & 0x7f) << 21) | ((data[7] & 0x7f) << 14) | ((data[8] & 0x7f) << 7) | (data[9] & 0x7f);
                pos = 10 + sz + ((data[5] & 0x10) != 0 ? 10 : 0);
            }
            double totalMs = 0.0;
            int frames = 0;
            while (pos + 4 <= n) {
                int b0 = data[pos] & 0xff, b1 = data[pos + 1] & 0xff;
                if (b0 != 0xff || (b1 & 0xe0) != 0xe0) {
                    if (frames > 0) break;
                    pos++;
                    continue;
                }
                int ver = (b1 >> 3) & 3;
                int layer = (b1 >> 1) & 3;
                int b2 = data[pos + 2] & 0xff;
                int brIdx = (b2 >> 4) & 0xf;
                int srIdx = (b2 >> 2) & 3;
                int pad = (b2 >> 1) & 1;
                if (ver == 1 || layer != 1 || brIdx == 0 || brIdx == 15 || srIdx == 3) {
                    if (frames > 0) break;
                    pos++;
                    continue;
                }
                int sr = (ver == 3) ? MP3_SR_V1[srIdx] : (ver == 2 ? MP3_SR_V2[srIdx] : MP3_SR_V25[srIdx]);
                int br = ((ver == 3) ? MP3_BR_V1_L3[brIdx] : MP3_BR_V2_L3[brIdx]) * 1000;
                int spf = (ver == 3) ? 1152 : 576;
                int flen = ((ver == 3 ? 144 : 72) * br) / sr + pad;
                if (flen < 4 || pos + flen > n) break;
                frames++;
                totalMs += (spf * 1000.0) / sr;
                pos += flen;
            }
            return frames >= 2 ? (int) Math.round(totalMs) : -1;
        } catch (Throwable ignored) {
            return -1;
        }
    }

    /** Cuts the spoken answer short — «Трой, …» said over it. No «finished» callback follows. */
    public static void stopSay() {
        main.post(new Runnable() {
            @Override public void run() {
                MediaPlayer p = player;
                if (p == null) return;
                player = null;
                stopLevels();
                releaseBoost();
                try { p.stop(); } catch (Throwable ignored) { }
                p.release();
                muteUntil = 0;
            }
        });
    }

    /** Plays the spoken answer (a local file); phrases heard meanwhile go out marked duringSpeech. */
    public static void say(final String file) {
        final int exactMs = mp3DurationMs(file);
        muteUntil = System.currentTimeMillis() + (exactMs > 0 ? exactMs + 2000 : 15000);
        new Handler(Looper.getMainLooper()).post(new Runnable() {
            @Override public void run() {
                try {
                    if (player != null) {
                        stopLevels();
                        releaseBoost();
                        player.release();
                        player = null;
                    }
                    final MediaPlayer mp = new MediaPlayer();
                    player = mp;
                    mp.setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_MEDIA)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build());
                    mp.setDataSource(file);
                    mp.setOnPreparedListener(new MediaPlayer.OnPreparedListener() {
                        @Override public void onPrepared(MediaPlayer p) {
                            int durMs = exactMs > 0 ? exactMs : Math.max(0, p.getDuration());
                            muteUntil = System.currentTimeMillis() + durMs + 700;
                            attachBoost(p);
                            p.start();
                            speechSafe(true, durMs);
                            startLevels(p);
                        }
                    });
                    mp.setOnCompletionListener(new MediaPlayer.OnCompletionListener() {
                        @Override public void onCompletion(MediaPlayer p) {
                            muteUntil = System.currentTimeMillis() + 500;
                            stopLevels();
                            releaseBoost();
                            speechSafe(false, 0);
                            p.release();
                            if (player == p) player = null;
                        }
                    });
                    mp.setOnErrorListener(new MediaPlayer.OnErrorListener() {
                        @Override public boolean onError(MediaPlayer p, int what, int extra) {
                            note("HAIKU say: error " + what + "/" + extra);
                            muteUntil = 0;
                            stopLevels();
                            releaseBoost();
                            speechSafe(false, 0);
                            p.release();
                            if (player == p) player = null;
                            return true;
                        }
                    });
                    mp.prepareAsync();
                } catch (Throwable t) {
                    note("HAIKU say: " + t);
                    muteUntil = 0;
                }
            }
        });
    }
}
