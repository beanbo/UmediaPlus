package org.umediaplus.exo;

import java.io.Closeable;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.Proxy;
import java.net.URL;

/**
 * The reader of «Трой 3D»'s direct stream (tools/troy_3d, GET /live/&lt;session&gt;; the TV takes it through
 * the gateway's /show/kv3d/&lt;session&gt;/direct): the encoder's H.264 frames as they leave the PC, without
 * HLS's segments and playlist in between.
 *
 * <pre>
 *   "UMPLIVE1"                                            8 bytes, once
 *   [u32 BE length][u8 flags][3 x 0][u64 BE pts, us]      16 bytes per record, then `length` bytes:
 *   one access unit, Annex B (a key frame carries its SPS and PPS)
 *   flags: 1 = key frame, 2 = the end of the stream (length 0; the service closed it on purpose)
 * </pre>
 *
 * A new reader gets the current group of pictures from its key frame at once. A reader too slow for
 * the stream is skipped to the next key frame by the service, so every frame after a gap decodes.
 * Plain java.io / java.net on purpose: the PC test (tools/troy_3d/test) runs this very class.
 */
public final class LiveRecordStream implements Closeable {
    public static final int FLAG_KEY = 1;
    public static final int FLAG_END = 2;
    /** A 1080p60 key frame at 14 Mbit/s is ~150 KB; anything near this is a broken stream. */
    public static final int MAX_FRAME = 4 << 20;
    private static final byte[] MAGIC = {'U', 'M', 'P', 'L', 'I', 'V', 'E', '1'};

    /** One record; `data` is reused and grows, the frame is its first `length` bytes. */
    public static final class Frame {
        public byte[] data = new byte[256 << 10];
        public int length;
        public boolean key;
        public long ptsUs;
    }

    private final HttpURLConnection conn;
    private final InputStream in;
    private final byte[] head = new byte[16];
    private long bytes;

    private LiveRecordStream(HttpURLConnection conn, InputStream in) {
        this.conn = conn;
        this.in = in;
    }

    /** Connects and checks the answer and the magic; IOException says what was wrong. */
    public static LiveRecordStream open(String url, String userAgent, int connectTimeoutMs,
                                        int readTimeoutMs) throws IOException {
        // Never through a proxy: the gateway is on the LAN (and Qt's system-proxy lesson, direct-mode).
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection(Proxy.NO_PROXY);
        boolean ok = false;
        try {
            c.setConnectTimeout(connectTimeoutMs);
            c.setReadTimeout(readTimeoutMs);
            c.setUseCaches(false);
            c.setRequestProperty("Accept-Encoding", "identity");
            if (userAgent != null && !userAgent.isEmpty()) c.setRequestProperty("User-Agent", userAgent);
            int code = c.getResponseCode();
            if (code != 200) throw new IOException("HTTP " + code);
            InputStream in = c.getInputStream();
            byte[] magic = new byte[MAGIC.length];
            readFully(in, magic, 0, magic.length);
            for (int i = 0; i < MAGIC.length; i++) {
                if (magic[i] != MAGIC[i]) throw new IOException("not a direct stream (no UMPLIVE1)");
            }
            LiveRecordStream s = new LiveRecordStream(c, in);
            s.bytes = MAGIC.length;
            ok = true;
            return s;
        } finally {
            if (!ok) c.disconnect();
        }
    }

    /**
     * The next frame into `f`; false at the stream's own end (the end record). Anything else that
     * stops the stream - the socket closed, a read timeout, a record that makes no sense - throws.
     */
    public boolean next(Frame f) throws IOException {
        while (true) {
            readFully(in, head, 0, 16);
            bytes += 16;
            long len = ((head[0] & 0xffL) << 24) | ((head[1] & 0xff) << 16) | ((head[2] & 0xff) << 8) | (head[3] & 0xff);
            int flags = head[4] & 0xff;
            if (len == 0) {
                if ((flags & FLAG_END) != 0) return false;
                continue;   // an empty record: nothing to show, the line is alive
            }
            if (len > MAX_FRAME) throw new IOException("record of " + len + " bytes: not a frame");
            int n = (int) len;
            if (f.data.length < n) f.data = new byte[Math.max(n, f.data.length * 2)];
            readFully(in, f.data, 0, n);
            bytes += n;
            f.length = n;
            f.key = (flags & FLAG_KEY) != 0;
            long pts = 0;
            for (int i = 8; i < 16; i++) pts = (pts << 8) | (head[i] & 0xff);
            f.ptsUs = pts;
            return true;
        }
    }

    /** Bytes taken off the stream so far (headers included). */
    public long bytesRead() {
        return bytes;
    }

    /** Also from another thread: a read blocked in next() ends with an IOException. */
    @Override
    public void close() {
        try {
            conn.disconnect();
        } catch (RuntimeException ignored) {
            // Already gone.
        }
    }

    private static void readFully(InputStream in, byte[] b, int off, int len) throws IOException {
        int got = 0;
        while (got < len) {
            int r = in.read(b, off + got, len - got);
            if (r < 0) throw new EOFException("the stream closed");
            got += r;
        }
    }

    /**
     * The first NAL unit of `type` (7 = SPS, 8 = PPS) in an Annex B access unit, with a 4-byte start
     * code in front, as MediaFormat's csd-0 / csd-1 want it; null when the frame has none.
     */
    public static byte[] findNal(byte[] data, int length, int type) {
        int start = -1;   // the first byte of the wanted NAL (its header)
        int i = 0;
        while (i + 3 <= length) {
            boolean sc = data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1;
            if (!sc) {
                i++;
                continue;
            }
            if (start >= 0) {
                int end = i;
                while (end > start && data[end - 1] == 0) end--;   // the next start code's leading zero(s)
                return withStartCode(data, start, end);
            }
            int nal = i + 3;
            if (nal < length && (data[nal] & 0x1f) == type) start = nal;
            i = nal;
        }
        return start >= 0 ? withStartCode(data, start, length) : null;
    }

    private static byte[] withStartCode(byte[] data, int from, int to) {
        byte[] out = new byte[4 + to - from];
        out[3] = 1;
        System.arraycopy(data, from, out, 4, to - from);
        return out;
    }
}
