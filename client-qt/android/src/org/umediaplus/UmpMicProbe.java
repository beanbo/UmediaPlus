package org.umediaplus;

import android.Manifest;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.media.AudioDeviceInfo;
import android.media.AudioFormat;
import android.media.AudioManager;
import android.media.AudioRecord;
import android.media.AudioRecordingConfiguration;
import android.os.Build;
import android.speech.RecognitionService;
import android.speech.RecognizerIntent;
import android.util.Base64;

import java.util.List;

/**
 * Microphone probe for the "TV that listens without Alice" experiment.
 *
 * The idea: keep the TV's microphone open inside this app and hand speech to Home Assistant, which
 * recognises it locally and passes it to its own assistant — so nothing depends on Yandex's servers.
 * Whether that can work at all is unknown: on the Yandex TV Station the far-field microphones belong
 * to Alice, and reports say a third-party app hears only the remote's microphone, or nothing. This
 * class answers that question on the real device before anything is built on top of it.
 *
 * It is driven from the PC through the gateway's remote queue (actions micprobe / micwatch / micstop,
 * routed by Main.qml through MicProbe.cpp) and reports through the debug relay, i.e. into
 * tv_debug.log on the gateway, every line prefixed "MIC ":
 *
 *  - survey: the input devices, who else is recording right now (Alice), the speech recognizers
 *    installed, then a few seconds from each audio source with per-second levels and, optionally,
 *    the audio itself as a base64 clip ("MIC CLIP ...") that the PC can turn back into a WAV;
 *  - watch:  the always-on mode. One source stays open for up to half an hour, levels are logged
 *    every second, and every stretch of speech (energy above the noise floor) is cut out and shipped
 *    as a clip — exactly what a wake-word-less listener would hand to Home Assistant.
 *
 * Only one probe runs at a time; micstop ends it. Nothing here starts on its own.
 */
public final class UmpMicProbe {

    private static native void nativeLog(String line);

    private static final Object LOCK = new Object();
    private static Thread worker;
    private static volatile boolean stopRequested;
    private static int clipSeq;

    // VOICE_RECOGNITION first: it is the source an assistant would use (AGC/NS tuned for speech).
    private static final int[] SOURCES = {6, 1, 9, 0, 5, 7};
    private static final int CLIP_CHUNK = 3000;   // base64 chars per log line

    private UmpMicProbe() { }

    private static void log(String s) {
        try {
            nativeLog("MIC " + s);
        } catch (Throwable ignored) {
        }
    }

    public static void survey(final Context ctx, final int seconds, final boolean clips) {
        start("survey", new Runnable() {
            @Override public void run() { doSurvey(ctx, Math.max(1, Math.min(seconds, 15)), clips); }
        });
    }

    public static void watch(final Context ctx, final int source, final int seconds, final double riseDb,
                             final boolean clips) {
        start("watch", new Runnable() {
            @Override public void run() {
                doWatch(ctx, source, Math.max(5, Math.min(seconds, 1800)), riseDb > 0 ? riseDb : 12.0, clips);
            }
        });
    }

    public static void stop() {
        stopRequested = true;
        log("stop requested");
    }

    private static void start(final String name, final Runnable job) {
        synchronized (LOCK) {
            if (worker != null && worker.isAlive()) {
                log(name + " ignored: a probe is already running (send micstop first)");
                return;
            }
            stopRequested = false;
            worker = new Thread(new Runnable() {
                @Override public void run() {
                    log("begin " + name);
                    try {
                        job.run();
                    } catch (Throwable t) {
                        log("FAILED " + name + ": " + t);
                    }
                    log("end " + name);
                }
            }, "UmpMicProbe");
            worker.start();
        }
    }

    // ---- environment ----------------------------------------------------------------------------

    private static String srcName(int s) {
        switch (s) {
            case 0: return "DEFAULT";
            case 1: return "MIC";
            case 5: return "CAMCORDER";
            case 6: return "VOICE_RECOGNITION";
            case 7: return "VOICE_COMMUNICATION";
            case 9: return "UNPROCESSED";
            case 10: return "VOICE_PERFORMANCE";
            case 1999: return "HOTWORD";
            default: return "src" + s;
        }
    }

    private static String devType(int t) {
        switch (t) {
            case AudioDeviceInfo.TYPE_BUILTIN_MIC: return "BUILTIN_MIC";
            case AudioDeviceInfo.TYPE_BLUETOOTH_SCO: return "BT_SCO";
            case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP: return "BT_A2DP";
            case AudioDeviceInfo.TYPE_USB_DEVICE: return "USB_DEVICE";
            case AudioDeviceInfo.TYPE_USB_HEADSET: return "USB_HEADSET";
            case AudioDeviceInfo.TYPE_WIRED_HEADSET: return "WIRED_HEADSET";
            case AudioDeviceInfo.TYPE_TELEPHONY: return "TELEPHONY";
            case AudioDeviceInfo.TYPE_FM_TUNER: return "FM_TUNER";
            case AudioDeviceInfo.TYPE_TV_TUNER: return "TV_TUNER";
            case AudioDeviceInfo.TYPE_REMOTE_SUBMIX: return "REMOTE_SUBMIX";
            case AudioDeviceInfo.TYPE_HDMI: return "HDMI";
            case AudioDeviceInfo.TYPE_LINE_ANALOG: return "LINE_ANALOG";
            case AudioDeviceInfo.TYPE_IP: return "IP";
            case AudioDeviceInfo.TYPE_BUS: return "BUS";
            default: return "type" + t;
        }
    }

    private static String describe(AudioDeviceInfo d) {
        if (d == null) return "none";
        StringBuilder b = new StringBuilder();
        b.append(devType(d.getType())).append(" id=").append(d.getId())
         .append(" name=\"").append(d.getProductName()).append('"');
        if (Build.VERSION.SDK_INT >= 28 && d.getAddress() != null && !d.getAddress().isEmpty())
            b.append(" addr=").append(d.getAddress());
        int[] ch = d.getChannelCounts();
        if (ch != null && ch.length > 0) {
            b.append(" ch=");
            for (int i = 0; i < ch.length; i++) b.append(i > 0 ? "," : "").append(ch[i]);
        }
        int[] rates = d.getSampleRates();
        if (rates != null && rates.length > 0) {
            b.append(" rates=");
            for (int i = 0; i < rates.length; i++) b.append(i > 0 ? "," : "").append(rates[i]);
        }
        return b.toString();
    }

    private static void logRecorders(AudioManager am, String when) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.N) return;
        try {
            List<AudioRecordingConfiguration> cfgs = am.getActiveRecordingConfigurations();
            if (cfgs == null || cfgs.isEmpty()) {
                log("recorders " + when + ": none visible");
                return;
            }
            for (AudioRecordingConfiguration c : cfgs) {
                StringBuilder b = new StringBuilder("recorders " + when + ": session=")
                        .append(c.getClientAudioSessionId())
                        .append(" source=").append(srcName(c.getClientAudioSource()))
                        .append(" fmt=").append(c.getFormat().getSampleRate()).append("Hz/")
                        .append(c.getFormat().getChannelCount()).append("ch")
                        .append(" dev=").append(describe(c.getAudioDevice()));
                if (Build.VERSION.SDK_INT >= 29) b.append(" silenced=").append(c.isClientSilenced());
                log(b.toString());
            }
        } catch (Throwable t) {
            log("recorders " + when + ": " + t);
        }
    }

    private static void logEnvironment(Context ctx, AudioManager am) {
        log("device " + Build.MANUFACTURER + " " + Build.MODEL + " sdk=" + Build.VERSION.SDK_INT
            + " permission=" + (ctx.checkSelfPermission(Manifest.permission.RECORD_AUDIO)
                                == PackageManager.PERMISSION_GRANTED ? "granted" : "DENIED")
            + " micMute=" + am.isMicrophoneMute() + " mode=" + am.getMode()
            + " unprocessed=" + (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N
                ? am.getProperty(AudioManager.PROPERTY_SUPPORT_AUDIO_SOURCE_UNPROCESSED) : "unavailable"));
        AudioDeviceInfo[] ins = am.getDevices(AudioManager.GET_DEVICES_INPUTS);
        log("inputs: " + (ins == null ? 0 : ins.length));
        if (ins != null)
            for (AudioDeviceInfo d : ins) log("  input " + describe(d));
        logRecorders(am, "before");
        try {
            PackageManager pm = ctx.getPackageManager();
            List<ResolveInfo> svc = pm.queryIntentServices(new Intent(RecognitionService.SERVICE_INTERFACE), 0);
            StringBuilder b = new StringBuilder("recognizer services:");
            if (svc != null) for (ResolveInfo r : svc) b.append(' ').append(r.serviceInfo.packageName)
                                                          .append('/').append(r.serviceInfo.name);
            log(b.toString());
            List<ResolveInfo> act = pm.queryIntentActivities(new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH), 0);
            b = new StringBuilder("recognizer activities:");
            if (act != null) for (ResolveInfo r : act) b.append(' ').append(r.activityInfo.packageName)
                                                          .append('/').append(r.activityInfo.name);
            log(b.toString());
        } catch (Throwable t) {
            log("recognizers: " + t);
        }
    }

    // ---- capture --------------------------------------------------------------------------------

    private static final class Rec {
        AudioRecord r;
        int rate;
    }

    private static Rec open(int source) {
        for (int rate : new int[]{16000, 48000, 44100}) {
            int min = AudioRecord.getMinBufferSize(rate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
            if (min <= 0) continue;
            AudioRecord r = null;
            try {
                r = new AudioRecord(source, rate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT,
                                    Math.max(min * 4, rate));   // >= 0.5 s of buffer
                if (r.getState() == AudioRecord.STATE_INITIALIZED) {
                    Rec x = new Rec();
                    x.r = r;
                    x.rate = rate;
                    return x;
                }
                log(srcName(source) + " @" + rate + ": not initialized");
            } catch (Throwable t) {
                log(srcName(source) + " @" + rate + ": " + t);
            }
            if (r != null) r.release();
        }
        return null;
    }

    /** dBFS of a block; -120 for digital silence. */
    private static double db(short[] buf, int from, int n) {
        double sum = 0;
        for (int i = from; i < from + n; i++) sum += (double) buf[i] * buf[i];
        double rms = n > 0 ? Math.sqrt(sum / n) : 0;
        return rms < 1e-3 ? -120.0 : 20.0 * Math.log10(rms / 32768.0);
    }

    private static int peak(short[] buf, int n) {
        int p = 0;
        for (int i = 0; i < n; i++) {
            int a = Math.abs((int) buf[i]);
            if (a > p) p = a;
        }
        return p;
    }

    private static String f1(double v) {
        return String.format(java.util.Locale.US, "%.1f", v);
    }

    /** Reads exactly n samples (or fewer on error/stop). Returns how many arrived. */
    private static int readFully(AudioRecord r, short[] buf, int n) {
        int got = 0;
        while (got < n && !stopRequested) {
            int k = r.read(buf, got, n - got);
            if (k <= 0) {
                log("read error " + k);
                break;
            }
            got += k;
        }
        return got;
    }

    /** Ships PCM as a base64 clip; 48 kHz is decimated to 16 kHz to keep the log small. */
    private static void sendClip(String what, short[] pcm, int n, int rate) {
        int outRate = rate;
        short[] out = pcm;
        int outN = n;
        if (rate == 48000) {
            outRate = 16000;
            outN = n / 3;
            out = new short[outN];
            for (int i = 0; i < outN; i++)
                out[i] = (short) (((int) pcm[3 * i] + pcm[3 * i + 1] + pcm[3 * i + 2]) / 3);
        }
        byte[] bytes = new byte[outN * 2];
        for (int i = 0; i < outN; i++) {
            bytes[2 * i] = (byte) (out[i] & 0xff);
            bytes[2 * i + 1] = (byte) ((out[i] >> 8) & 0xff);
        }
        String b64 = Base64.encodeToString(bytes, Base64.NO_WRAP);
        int chunks = (b64.length() + CLIP_CHUNK - 1) / CLIP_CHUNK;
        int id;
        synchronized (LOCK) { id = ++clipSeq; }
        log("CLIP " + id + " BEGIN " + what + " rate=" + outRate + " samples=" + outN + " chunks=" + chunks);
        for (int i = 0; i < chunks; i++) {
            log("CLIP " + id + " " + (i + 1) + "/" + chunks + " "
                + b64.substring(i * CLIP_CHUNK, Math.min(b64.length(), (i + 1) * CLIP_CHUNK)));
            // The relay ships its ring every 2 s and keeps at most 500 lines: pace the clip so a long
            // one never overflows it.
            try { Thread.sleep(30); } catch (InterruptedException ignored) { }
        }
        log("CLIP " + id + " END");
    }

    // ---- survey ---------------------------------------------------------------------------------

    private static void doSurvey(Context ctx, int seconds, boolean clips) {
        AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
        logEnvironment(ctx, am);
        for (int source : SOURCES) {
            if (stopRequested) break;
            Rec x = open(source);
            if (x == null) {
                log(srcName(source) + ": cannot open");
                continue;
            }
            String name = srcName(source);
            AudioRecord r = x.r;
            try {
                r.startRecording();
                log(name + " @" + x.rate + ": recordingState=" + r.getRecordingState()
                    + (Build.VERSION.SDK_INT >= 24 ? " routed=" + describe(r.getRoutedDevice()) : ""));
                int total = x.rate * seconds;
                short[] pcm = new short[total];
                int sec = x.rate;
                int got = 0;
                double maxDb = -120;
                int zeros = 0;
                for (int s = 0; s < seconds && !stopRequested; s++) {
                    int k = 0;
                    while (k < sec && !stopRequested) {
                        int m = r.read(pcm, got + k, sec - k);
                        if (m <= 0) { log(name + ": read error " + m); break; }
                        k += m;
                    }
                    if (k == 0) break;
                    double d = db(pcm, got, k);
                    int p = 0;
                    for (int i = got; i < got + k; i++) {
                        int a = Math.abs((int) pcm[i]);
                        if (a > p) p = a;
                        if (pcm[i] == 0) zeros++;
                    }
                    if (d > maxDb) maxDb = d;
                    log(name + " t=" + (s + 1) + "s level=" + f1(d) + "dB peak=" + p);
                    got += k;
                    if (s == 0 && Build.VERSION.SDK_INT >= 29) {
                        AudioRecordingConfiguration c = r.getActiveRecordingConfiguration();
                        if (c != null) log(name + ": silenced=" + c.isClientSilenced());
                        logRecorders(am, "during " + name);
                    }
                }
                log(name + " summary: samples=" + got + " max=" + f1(maxDb) + "dB zeroSamples="
                    + (got > 0 ? (100L * zeros / got) : 100) + "%");
                if (clips && got > 0 && maxDb > -119) sendClip("src=" + name, pcm, got, x.rate);
            } catch (Throwable t) {
                log(name + ": " + t);
            } finally {
                try { r.stop(); } catch (Throwable ignored) { }
                r.release();
            }
        }
    }

    // ---- watch (always-on) ----------------------------------------------------------------------

    private static void doWatch(Context ctx, int source, int seconds, double riseDb, boolean clips) {
        AudioManager am = (AudioManager) ctx.getSystemService(Context.AUDIO_SERVICE);
        logEnvironment(ctx, am);
        Rec x = open(source);
        if (x == null) {
            log("watch: cannot open " + srcName(source));
            return;
        }
        AudioRecord r = x.r;
        String name = srcName(source);
        final int rate = x.rate;
        final int frame = rate / 10;                 // 100 ms
        final int maxUtter = rate * 8;                // cut an utterance at 8 s
        final int preRoll = 5;                        // frames kept: the 3 that trigger + 200 ms before
        short[] buf = new short[frame];
        short[] utter = new short[maxUtter + frame * preRoll];
        short[][] ring = new short[preRoll][frame];
        int ringPos = 0, ringFill = 0;
        double floor = -60;                           // noise floor estimate, dBFS
        boolean inSpeech = false;
        int loud = 0, quiet = 0, uLen = 0, utterances = 0;
        double secMax = -120, secSum = 0;
        int secFrames = 0;
        long started = System.currentTimeMillis();
        int lastSilenceCheck = -1;
        try {
            r.startRecording();
            log("watch " + name + " @" + rate + " for " + seconds + "s, rise=" + f1(riseDb) + "dB, recordingState="
                + r.getRecordingState() + (Build.VERSION.SDK_INT >= 24 ? " routed=" + describe(r.getRoutedDevice()) : ""));
            int frames = seconds * 10;
            for (int f = 0; f < frames && !stopRequested; f++) {
                int k = readFully(r, buf, frame);
                if (k < frame) break;
                double d = db(buf, 0, frame);
                secMax = Math.max(secMax, d);
                secSum += d;
                secFrames++;
                // The floor follows quiet frames quickly and loud ones very slowly, so speech does not
                // drag it up but a TV that starts playing louder raises it within a few seconds.
                if (!inSpeech) floor = d < floor ? floor * 0.7 + d * 0.3 : floor * 0.995 + d * 0.005;
                boolean isLoud = d > floor + riseDb;
                if (!inSpeech) {
                    System.arraycopy(buf, 0, ring[ringPos], 0, frame);
                    ringPos = (ringPos + 1) % preRoll;
                    if (ringFill < preRoll) ringFill++;
                    loud = isLoud ? loud + 1 : 0;
                    if (loud >= 3) {                  // 300 ms above the floor: speech starts
                        inSpeech = true;
                        quiet = 0;
                        uLen = 0;
                        for (int i = 0; i < ringFill; i++) {
                            short[] fr = ring[(ringPos + preRoll - ringFill + i) % preRoll];
                            System.arraycopy(fr, 0, utter, uLen, frame);
                            uLen += frame;
                        }
                        log("speech start t=" + f1((System.currentTimeMillis() - started) / 1000.0)
                            + "s level=" + f1(d) + " floor=" + f1(floor));
                    }
                } else {
                    System.arraycopy(buf, 0, utter, uLen, frame);
                    uLen += frame;
                    quiet = d < floor + riseDb - 3 ? quiet + 1 : 0;
                    if (quiet >= 8 || uLen + frame > utter.length) {   // 800 ms of quiet, or 8 s
                        inSpeech = false;
                        loud = 0;
                        ringFill = 0;
                        utterances++;
                        log("speech end #" + utterances + " dur=" + f1(uLen / (double) rate) + "s peak="
                            + peak(utter, uLen));
                        if (clips) sendClip("utterance=" + utterances + " src=" + name, utter, uLen, rate);
                    }
                }
                if (secFrames == 10) {
                    int t = (f + 1) / 10;
                    log("t=" + t + "s avg=" + f1(secSum / secFrames) + " max=" + f1(secMax) + " floor=" + f1(floor)
                        + (inSpeech ? " SPEECH" : ""));
                    secFrames = 0;
                    secSum = 0;
                    secMax = -120;
                    if (Build.VERSION.SDK_INT >= 29 && t / 15 != lastSilenceCheck) {
                        lastSilenceCheck = t / 15;
                        AudioRecordingConfiguration c = r.getActiveRecordingConfiguration();
                        if (c != null && c.isClientSilenced()) log("SILENCED by the system at t=" + t + "s");
                    }
                }
            }
            log("watch summary: utterances=" + utterances + " floor=" + f1(floor));
        } finally {
            try { r.stop(); } catch (Throwable ignored) { }
            r.release();
        }
    }
}
