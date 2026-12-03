package org.umediaplus;

import android.content.Context;
import android.media.AudioManager;
import android.os.Build;

import org.json.JSONObject;

import java.io.BufferedOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;

/**
 * The microphone's stream to «Трой Ear» on the PC (tools/troy_ear, CONTRACT.md §7): every 100 ms frame
 * UmpListener reads goes out over one plain TCP connection, and the PC's verdicts — the name heard, the
 * command, the voice-enrollment steps — come back on it and go to the native side (Haiku::onEar).
 *
 * Frame: u32 big-endian length (type + data), u8 type, data. AUDIO data is u32 seq, u64 capture_ms,
 * u16 flags (all big-endian, like the length), i8 floor dB, then 1600 int16 little-endian samples.
 *
 * Why a plain java.net.Socket on our own threads: Qt's GUI thread has measurable stalls (DebugRelay logs
 * «UI STALL» of seconds), and the reading thread must never wait on the network either (the first probe
 * that shipped clips from its reading thread lost 3-4 s of audio per clip). offer() therefore only
 * copies a frame into a bounded queue; a sender thread writes, a reader thread parses. When the queue
 * is full (Wi-Fi stalled) the oldest frames go and the next frame carries the «gap» flag — the PC resets
 * its VAD on it instead of stitching speech across a hole.
 *
 * Link «up» = the PC answered (HELLO_ACK or PONG); «down» after 3 s without a PONG. Reconnects back off
 * 1, 2, 5, 10 s; only a link that stayed up STABLE_MS starts the back-off over (an Ear that acknowledges
 * and drops at once must not get a reconnect every second). Each start() gets its own generation (the
 * pattern of UmpListener): threads and the «connected» flag of an older one never touch the current
 * connection, so stop()+start() in quick succession is safe. A PONG goes to the native side only when the
 * PC's health or mode in it changed (Haiku lets Ear decide only while it says healthy / "on").
 * Everything new here is off until the PC switches it on (haiku {ear: …}); the fallback is the old path.
 */
public final class UmpVoiceLink {

    // PC → TV messages, already framed off: type and the JSON text. Link state changes.
    private static native void nativeEar(int type, String json);
    private static native void nativeLink(boolean up);

    static final int HELLO = 1, AUDIO = 2, CTX = 3, FEEDBACK = 4, ENROLL = 5, PING = 6, LIVE_CONTROL = 7;
    static final int HELLO_ACK = 65, PONG = 70;
    static final int LIVE_STATE = 72, LIVE_AUDIO = 73, LIVE_VISUAL = 74;
    static final int F_TROY_SPEAKING = 1, F_TV_IN_SPEECH = 2, F_WINDOW_OPEN = 4, F_PLAYER_PLAYING = 8, F_GAP = 16;
    // The remote's voice key is held (UmpKeys, 06.11.2026): Ear takes what is said meanwhile as a command to Трой
    // and cuts it when the flag goes (CONTRACT.md §7).
    static final int F_PTT = 32;
    static final int F_SUBMIT = 64;    // the remote's OK ends the phrase after this frame (CONTRACT.md §7)

    private static final int FRAME = 1600;                 // 100 ms at 16 kHz, what UmpListener reads
    private static final int AUDIO_FRAMES = 50;            // 5 s queued at most
    private static final int CONTROL_FRAMES = 32;
    private static final long PING_MS = 1000, DEAD_MS = 3000, STABLE_MS = 15000;
    private static final int[] BACKOFF_S = { 1, 2, 5, 10 };

    private static final Object LOCK = new Object();       // generation, socket, up
    private static final Object Q = new Object();          // the two queues
    private static final ArrayDeque<byte[]> audio = new ArrayDeque<>();
    private static final ArrayDeque<byte[]> control = new ArrayDeque<>();
    private static volatile int generation;
    private static volatile boolean wanted, connected, up;
    private static volatile boolean gap;                    // frames were dropped since the last one sent
    private static volatile int stateFlags;                 // window_open / player_playing, from Haiku (CTX)
    private static volatile boolean pttHeld;                // the voice key is down (UmpKeys)
    private static volatile boolean liveCanceled;
    static volatile String liveVisualId = "";
    static String visualPeer(String id) {
        synchronized (LOCK) {
            return !id.isEmpty() && id.equals(liveVisualId) && socket != null && socket.isConnected()
                    ? socket.getInetAddress().getHostAddress() : "";
        }
    }
    private static volatile long lastPong;
    private static volatile long upAt;                      // when the current link went up
    private static String pongState;                        // health + mode of the last PONG passed on (reader thread)
    private static Socket socket;                           // the current generation's, under LOCK
    private static int seq;                                 // touched only by UmpListener's thread

    private UmpVoiceLink() { }

    private static void note(String s) { UmpListener.note(s); }

    private static void earSafe(int type, String json) {
        try { nativeEar(type, json); } catch (Throwable ignored) { }
    }

    private static void linkSafe(boolean on) {
        try { nativeLink(on); } catch (Throwable ignored) { }
    }

    /** Connects (and keeps reconnecting) to Ear at host:port. Idempotent for the same arguments. */
    public static void start(final String host, final int port, final String token, final int apk) {
        synchronized (LOCK) {
            stopLocked();
            final int my = ++generation;
            wanted = true;
            Thread t = new Thread(new Runnable() {
                @Override public void run() { session(my, host, port, token, apk); }
            }, "UmpVoiceLink");
            t.setDaemon(true);
            t.start();
        }
    }

    public static void stop() {
        synchronized (LOCK) { stopLocked(); }
    }

    private static void stopLocked() {
        liveVisualId = "";
        UmpLiveAudio.stop();
        generation++;
        wanted = false;
        connected = false;
        closeQuietly(socket);
        socket = null;
        synchronized (Q) { audio.clear(); control.clear(); Q.notifyAll(); }
        if (up) {
            up = false;
            linkSafe(false);
        }
    }

    public static boolean isUp() { return up; }

    /** Haiku's dialog state for the AUDIO flags (window open, our player playing); sent along with CTX. */
    public static void state(boolean windowOpen, boolean playerPlaying) {
        stateFlags = (windowOpen ? F_WINDOW_OPEN : 0) | (playerPlaying ? F_PLAYER_PLAYING : 0);
    }

    /** The remote's voice key down / up: every frame offered meanwhile carries F_PTT. */
    public static void ptt(boolean held) {
        pttHeld = held;
    }

    /** A JSON message to Ear (CTX, FEEDBACK, ENROLL). False when there is no connection to send it on. */
    public static boolean send(int type, String json) {
        if (type == LIVE_CONTROL && json != null) {
            try {
                if ("stop".equals(new JSONObject(json).optString("op"))) {
                    liveCanceled = true;
                    liveVisualId = "";
                    UmpLiveAudio.stop();
                }
            } catch (org.json.JSONException ignored) { return false; }
        }
        if (!connected || json == null) return false;
        byte[] f = frame(type, json.getBytes(StandardCharsets.UTF_8));
        synchronized (Q) {
            if (control.size() >= CONTROL_FRAMES) control.pollFirst();
            control.addLast(f);
            Q.notifyAll();
        }
        return true;
    }

    /** The TV's own volume (music stream) in percent, for CTX; -1 when unknown. */
    public static int musicVolume(Context c) {
        try {
            AudioManager a = (AudioManager) c.getSystemService(Context.AUDIO_SERVICE);
            if (a.isStreamMute(AudioManager.STREAM_MUSIC)) return 0;
            int max = Math.max(1, a.getStreamMaxVolume(AudioManager.STREAM_MUSIC));
            return Math.round(100f * a.getStreamVolume(AudioManager.STREAM_MUSIC) / max);
        } catch (Throwable t) {
            return -1;
        }
    }

    /**
     * One frame from UmpListener's reading thread, with its capture flags. Only copies it
     * into the queue — never waits, never throws.
     */
    static void offer(short[] pcm, int flags, double floorDb) {
        if (!connected) return;
        try {
            final int n = Math.min(FRAME, pcm.length);
            byte[] f = new byte[4 + 1 + 15 + FRAME * 2];
            int o = 0;
            o = putInt(f, o, 1 + 15 + FRAME * 2);
            f[o++] = (byte) AUDIO;
            o = putInt(f, o, ++seq);
            final long now = System.currentTimeMillis();
            o = putInt(f, o, (int) (now >>> 32));
            o = putInt(f, o, (int) now);
            int fl = (flags & (F_TROY_SPEAKING | F_TV_IN_SPEECH | F_SUBMIT)) | stateFlags | (pttHeld ? F_PTT : 0);
            synchronized (Q) {
                if (gap) { fl |= F_GAP; gap = false; }
                f[o++] = (byte) (fl >> 8);
                f[o++] = (byte) fl;
                f[o++] = (byte) Math.max(-128, Math.min(127, Math.round(floorDb)));
                for (int i = 0; i < n; i++) {
                    f[o++] = (byte) pcm[i];
                    f[o++] = (byte) (pcm[i] >> 8);
                }
                if (audio.size() >= AUDIO_FRAMES) {
                    audio.pollFirst();
                    gap = true;                     // the frame after the hole says so
                }
                audio.addLast(f);
                Q.notifyAll();
            }
        } catch (Throwable ignored) {
        }
    }

    private static int putInt(byte[] b, int o, int v) {
        b[o] = (byte) (v >>> 24); b[o + 1] = (byte) (v >>> 16); b[o + 2] = (byte) (v >>> 8); b[o + 3] = (byte) v;
        return o + 4;
    }

    private static byte[] frame(int type, byte[] data) {
        byte[] f = new byte[5 + data.length];
        putInt(f, 0, 1 + data.length);
        f[4] = (byte) type;
        System.arraycopy(data, 0, f, 5, data.length);
        return f;
    }

    private static void closeQuietly(Socket s) {
        if (s == null) return;
        try { s.close(); } catch (Throwable ignored) { }
    }

    private static String hello(String token, int apk) {
        try {
            JSONObject h = new JSONObject();
            h.put("v", 1);
            h.put("device", Build.MANUFACTURER + " " + Build.MODEL);
            h.put("apk", apk);
            h.put("rate", 16000);
            h.put("frame_ms", 100);
            h.put("live_pcm", true);
            h.put("live_audio_stats", true);
            h.put("live_visuals", true);
            h.put("token", token == null ? "" : token);
            return h.toString();
        } catch (Throwable t) {
            return "{\"v\":1}";
        }
    }

    // ---- the connection ------------------------------------------------------------------------------

    private static void session(final int my, String host, int port, String token, int apk) {
        int fails = 0;
        String lastWhy = null;
        note("HAIKU ear: connecting to " + host + ":" + port);
        while (generation == my) {
            Socket s = new Socket();
            boolean wasUp = false;
            String why;
            try {
                s.setTcpNoDelay(true);
                s.connect(new InetSocketAddress(host, port), 2000);
                synchronized (LOCK) {
                    if (generation != my) { closeQuietly(s); break; }
                    socket = s;
                }
                synchronized (Q) { audio.clear(); control.clear(); gap = false; }
                lastPong = System.currentTimeMillis();      // the 3 s start now, not at the last session
                pongState = null;
                final Socket sock = s;
                Thread reader = new Thread(new Runnable() {
                    @Override public void run() { read(my, sock); }
                }, "UmpVoiceLink-in");
                reader.setDaemon(true);
                reader.start();
                OutputStream out = new BufferedOutputStream(s.getOutputStream(), 16384);
                out.write(frame(HELLO, hello(token, apk).getBytes(StandardCharsets.UTF_8)));
                out.flush();
                synchronized (LOCK) {
                    // a session replaced while it was connecting must not switch the new one's sending on (or off)
                    if (generation != my) break;
                    connected = true;
                }
                write(my, s, out);
                why = "closed";
            } catch (Throwable t) {
                why = t.getClass().getSimpleName() + (t.getMessage() != null ? ": " + t.getMessage() : "");
            } finally {
                closeQuietly(s);
                synchronized (LOCK) {
                    // only this generation's flag: a session that stalled in connect() and gives up after a newer
                    // one connected would otherwise silence offer()/send() for good while PONGs keep the link up
                    if (generation == my) {
                        connected = false;
                        liveVisualId = "";
                        UmpLiveAudio.stop();
                    }
                    if (socket == s) socket = null;
                    if (generation == my && up) {
                        wasUp = true;
                        up = false;
                        linkSafe(false);
                    }
                }
            }
            if (generation != my) break;
            // Only a session the PC answered counts as a connection. One line per kind of failure, not one
            // per retry: Ear may be off for hours, or take the connection and drop it at once (a PC that
            // refuses HELLO, or adb reverse with nothing behind it) — that backs off like a refusal.
            // A link that stayed up for a while starts over; one the PC dropped soon after its HELLO_ACK (an Ear
            // that crashes on the first AUDIO) backs off like a refusal, logged once per kind.
            final boolean stable = wasUp && System.currentTimeMillis() - upAt >= STABLE_MS;
            final String kind = (wasUp ? "short " : "") + why.replaceAll("[0-9]+", "#");
            if (stable) note("HAIKU ear: link lost (" + why + ")");
            else if (!kind.equals(lastWhy)) note(wasUp ? "HAIKU ear: link lost soon after it came up (" + why + ")"
                                                       : "HAIKU ear: cannot connect (" + why + ")");
            lastWhy = stable ? null : kind;
            if (stable) fails = 0;
            int wait = BACKOFF_S[Math.min(fails, BACKOFF_S.length - 1)];
            if (!stable) fails++;
            for (int i = 0; i < wait * 10 && generation == my; i++) {
                try { Thread.sleep(100); } catch (InterruptedException e) { return; }
            }
        }
    }

    /** The sender: queued control messages first, then audio; a PING every second. */
    private static void write(int my, Socket s, OutputStream out) throws IOException {
        long nextPing = 0;
        while (generation == my && !s.isClosed()) {
            byte[] f;
            boolean more;
            synchronized (Q) {
                if (control.isEmpty() && audio.isEmpty()) {
                    try { Q.wait(200); } catch (InterruptedException e) { return; }
                }
                f = control.pollFirst();
                if (f == null) f = audio.pollFirst();
                more = !control.isEmpty() || !audio.isEmpty();
            }
            final long now = System.currentTimeMillis();
            if (now >= nextPing) {
                out.write(frame(PING, ("{\"t\":" + now + "}").getBytes(StandardCharsets.UTF_8)));
                nextPing = now + PING_MS;
                if (f == null) out.flush();
            }
            if (f != null) {
                out.write(f);
                if (!more) out.flush();
            }
        }
    }

    /**
     * The reader: frames off the socket by hand (a timed-out read keeps what it has, which DataInputStream
     * would not), PONG keeps the link alive, everything else goes to the native side. It also closes the
     * socket after 3 s without a PONG — that unblocks a sender stuck in a write to a stalled peer.
     */
    private static void read(int my, Socket s) {
        byte[] buf = new byte[16384];
        int have = 0;
        try {
            s.setSoTimeout(500);
            InputStream in = s.getInputStream();
            while (generation == my && !s.isClosed()) {
                int n;
                try {
                    n = in.read(buf, have, buf.length - have);
                } catch (SocketTimeoutException e) {
                    n = 0;
                }
                if (n < 0) throw new IOException("closed by the PC");
                have += n;
                int off = 0;
                while (have - off >= 5) {
                    int len = ((buf[off] & 0xff) << 24) | ((buf[off + 1] & 0xff) << 16)
                            | ((buf[off + 2] & 0xff) << 8) | (buf[off + 3] & 0xff);
                    if (len < 1 || len > (1 << 20)) throw new IOException("bad frame length " + len);
                    if (have - off < 4 + len) {
                        if (4 + len > buf.length) {                    // a frame bigger than the buffer
                            byte[] bigger = new byte[4 + len];
                            System.arraycopy(buf, off, bigger, 0, have - off);
                            buf = bigger;
                            have -= off;
                            off = 0;
                        }
                        break;
                    }
                    final int type = buf[off + 4] & 0xff;
                    if (type == LIVE_AUDIO) {
                        if (generation == my) {
                            lastPong = System.currentTimeMillis();
                            UmpLiveAudio.push(java.util.Arrays.copyOfRange(buf, off + 5, off + 4 + len));
                        }
                    } else {
                        received(my, type, new String(buf, off + 5, len - 1, StandardCharsets.UTF_8));
                    }
                    off += 4 + len;
                }
                if (off > 0) {
                    System.arraycopy(buf, off, buf, 0, have - off);
                    have -= off;
                }
                if (System.currentTimeMillis() - lastPong > DEAD_MS) {
                    note("HAIKU ear: no answer from the PC for 3 s");
                    break;
                }
            }
        } catch (Throwable ignored) {
            // the sender notices the closed socket and reports
        } finally {
            closeQuietly(s);
            synchronized (Q) { Q.notifyAll(); }
        }
    }

    private static void received(int my, int type, String json) {
        if (generation != my) return;
        lastPong = System.currentTimeMillis();     // anything from the PC proves it is alive
        if (!up && (type == HELLO_ACK || type == PONG)) {
            synchronized (LOCK) {                   // under the lock: a stop() racing this cannot leave "up"
                if (generation != my) return;       // reported after its own "down"
                up = true;
                upAt = System.currentTimeMillis();
                linkSafe(true);
            }
        }
        if (type == HELLO_ACK) pongState = null;
        if (type == LIVE_STATE) {
            try {
                JSONObject event = new JSONObject(json);
                String state = event.optString("state");
                String id = event.optString("id");
                synchronized (LOCK) {
                    if (generation != my) return;
                    if ("connecting".equals(state)) liveCanceled = false;
                    else if (!liveVisualId.isEmpty() && !liveVisualId.equals(id)) return;
                    liveVisualId = !liveCanceled && ("connecting".equals(state) || "active".equals(state)) ? id : "";
                    if ("active".equals(state) && !liveCanceled) UmpLiveAudio.start(id, event.optBoolean("stats"));
                    else UmpLiveAudio.stop();
                }
            } catch (org.json.JSONException ignored) { UmpLiveAudio.stop(); }
        }
        if (type != PONG) {
            earSafe(type, json);
            return;
        }
        // once a second: on to Haiku only when the PC's health / mode changed
        String st;
        try {
            JSONObject o = new JSONObject(json);
            st = o.optBoolean("healthy", true) + "/" + o.optString("mode", "");
        } catch (Throwable t) {
            return;
        }
        if (!st.equals(pongState)) {
            final boolean first = pongState == null;
            pongState = st;
            if (!first || !st.equals("true/")) earSafe(type, json);
        }
    }
}
