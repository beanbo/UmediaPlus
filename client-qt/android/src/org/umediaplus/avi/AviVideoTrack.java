package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MimeTypes;
import androidx.media3.extractor.TrackOutput;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Locale;

/**
 * The video stream of an AVI. For MPEG-4 Part 2 (XviD/DivX - every .avi the app plays) the chunks
 * are rewritten before they reach the decoder; everything else is passed through one chunk = one
 * sample, as Media3 does.
 *
 * What the MPEG-4 path fixes (evidence: the codec census of the files actually watched):
 *
 * 1. NOT-CODED VOPs ARE DROPPED. LostFilm's XviD rips (two thirds of all watch time) carry 670-1228
 *    VOPs per episode with vop_coded=0 - 7-byte "repeat the previous picture" frames, mostly in
 *    fades at act breaks. Every one of the 32 libVLC "Decoder stuck" freezes on the TV came a fixed
 *    time after a run of 90+ of them: the Amlogic MediaCodec takes such input and emits no picture,
 *    and after ~2 s without output the pipeline stalls. ffmpeg's decoder skips them outright
 *    (FRAME_SKIPPED), so removing them here is exactly what every software player does; the
 *    previous frame simply stays on screen until the next real frame's timestamp. The bit is read
 *    from the VOP header using the VOL's vop_time_increment_resolution, not guessed from the size.
 *
 * 2. PACKED BITSTREAM IS UNPACKED (DivX "...p" user data: old Supernatural s06, Grey's Anatomy). A
 *    chunk holding two VOPs ("P(n+2) B(n)") is split in place into two samples - that already is
 *    decode order - and the not-coded placeholder DivX puts in the P's display slot is dropped
 *    like any other not-coded VOP. Checked on both files: the placeholder is the vop_coded=0 P-VOP
 *    carrying the packed P's time, while the 8-byte B-VOPs next to it are real (static) B-frames;
 *    ffmpeg's size-based unpacker (<= 19 bytes = placeholder) would swap those. The decoded
 *    pictures of the unpacked output are identical to ffmpeg decoding the packed original. The 'p'
 *    flag in the DivX user data is cleared so no decoder tries to unpack a second time.
 *
 * 3. B-FRAME TIMESTAMPS ARE PRESENTATION TIMES. AVI stores no timestamps, only chunk order =
 *    decode order; Media3's AviExtractor stamps chunk i with i * frameDuration, which hands a
 *    MediaCodec B-frames "from the past" (Desperate Housewives, Supernatural s12). Here every
 *    reference frame is held back until the next reference arrives and is shown at that chunk's
 *    time - ffmpeg's demuxer rule, which matches PyAV's pts exactly on a real Desperate Housewives
 *    file. From the first reference after a reset on, pictures then follow the VOP clock
 *    (modulo_time_base + vop_time_increment, ISO/IEC 14496-2 6.3.5); that also places the B-frames
 *    of packed streams, where the chunk-order rule breaks down. A clock time more than 8 frames off
 *    its chunk's time is not trusted (the rule is used and the clock re-anchored).
 *    Streams whose VOL says low_delay=1 (the I/P-only class) keep pts = chunk time.
 *
 * 4. After a seek the open-GOP B-VOPs that follow the keyframe in decode order are dropped (their
 *    forward reference lies before the seek point; ffmpeg skips them for the same reason).
 */
/* package */ final class AviVideoTrack extends AviTrack {

    private static final int CHUNK_TYPE_VIDEO_COMPRESSED = ('d' << 16) | ('c' << 24);
    private static final int CHUNK_TYPE_VIDEO_UNCOMPRESSED = ('d' << 16) | ('b' << 24);
    /** Largest VOP accepted as "not coded": header + stuffing is ~7 bytes; ffmpeg's cap is 19. */
    private static final int MAX_NOT_CODED_VOP_SIZE = 64;
    /** A VOP-clock timestamp further than this from its chunk's time is not trusted. */
    private static final int MAX_CLOCK_SKEW_FRAMES = 8;
    /** Not-coded runs at least this long (frames) get a telemetry line. ~2 s at 24 fps. */
    private static final int LOGGED_RUN_FRAMES = 48;

    private final boolean isMpeg4;
    private final boolean isH264;
    private final boolean isMsMpeg4;
    /** Every frame is a keyframe (MJPEG). */
    private final boolean intraOnly;
    @Nullable private final String mimeType;
    private boolean formatOutput;
    /** I-VOPs seen while probing for the VOL (see probeChunk). */
    private int probeIVops;
    private boolean extraDataProbed;

    // MPEG-4 stream state.
    @Nullable private Mpeg4Headers.Vol vol;
    private int vosProfile = -1;
    private boolean packed;
    private boolean reorder;
    private boolean asp;
    private final Mpeg4Headers.Vop vop = new Mpeg4Headers.Vop();

    // Headers (VOL/VOS/GOV/user data) that arrived in front of a VOP we dropped.
    private byte[] headerCarry = new byte[0];
    private int headerCarryLength;

    // Display-order timestamps (reorder mode).
    @Nullable private Unit pendingRef;
    private final ArrayList<Unit> pendingB = new ArrayList<>();
    private int refsSinceReset;
    private boolean needKeyframe = true;
    private int lastChunkSeen = -1;
    private int seekKeyChunk = -1;
    // VOP clock: whole seconds of the last two references (B-VOPs count from the older one).
    private long secondsCurrent;
    private long secondsPrevious;
    private boolean anchorValid;
    private long anchorUs;          // pts = anchorUs + VOP clock time

    // Not-coded run telemetry.
    private int notCodedRun;
    private int notCodedRunStartChunk;

    private final ArrayDeque<byte[]> pool = new ArrayDeque<>();
    private byte[] scratch = new byte[64 * 1024];

    private static final class Unit {
        byte[] data;
        int length;
        int chunk;
        boolean key;
        long vopTimeUs = C.TIME_UNSET; // VOP clock time since the last reset, when known
    }

    AviVideoTrack(int streamId, AviStreamHeaderChunk header, StreamFormatChunk format,
                  @Nullable String label, TrackOutput output, AviStats stats) {
        super(streamId, CHUNK_TYPE_VIDEO_COMPRESSED, CHUNK_TYPE_VIDEO_UNCOMPRESSED, header, format,
                label, output, stats);
        this.mimeType = format.mimeType;
        this.isMpeg4 = MimeTypes.VIDEO_MP4V.equals(mimeType);
        this.isH264 = MimeTypes.VIDEO_H264.equals(mimeType);
        this.isMsMpeg4 = MimeTypes.VIDEO_MP42.equals(mimeType)
                || MimeTypes.VIDEO_MP43.equals(mimeType);
        this.intraOnly = MimeTypes.VIDEO_MJPEG.equals(mimeType);
        output.durationUs(durationUs());
    }

    @Override
    long durationUs() {
        return header.getDurationUs();
    }

    boolean isFormatOutput() {
        return formatOutput;
    }

    /** Presentation time of frame {@code chunk} in decode order: chunk * dwScale / dwRate. */
    long chunkTimeUs(int chunk) {
        return header.unitsToUs(chunk);
    }

    /** The frame shown at {@code timeUs}: floor((t+1) * rate / (scale * 1e6)) (inverts chunkTimeUs). */
    int frameAt(long timeUs) {
        if (header.scale <= 0 || header.rate <= 0) return 0;
        long f = AviStreamHeaderChunk.mulDiv(Math.max(0, timeUs) + 1, header.rate,
                (long) header.scale * C.MICROS_PER_SECOND);
        return (int) Math.min(Integer.MAX_VALUE, f);
    }

    // ---- Format ----------------------------------------------------------------------------

    /** Non-MPEG-4 video: the header says all there is to say. */
    void outputFormatFromHeader() {
        if (!isMpeg4) {
            output.format(baseFormat().build());
            formatOutput = true;
        }
    }

    /** MPEG-4: the first chunk read with no format out yet (a read that did not start with a probe). */
    void probeFirstChunk(byte[] data, int offset, int size) {
        if (!probeChunk(data, offset, size)) {
            outputMpeg4Format(null);
        }
    }

    /**
     * MPEG-4: called with the video chunks at the head of movi (before idx1 is read) until one
     * carries the VOL, which goes into csd-0 - so a player that seeks straight to a resume point
     * still hands the decoder the VOL, and B-frame timing (reorder) and ASP are decided from a real
     * VOL rather than from the first B-VOP met mid-stream. The VOL is nearly always in the first
     * chunk; if not, the strf extradata is tried, then the following chunks (writers that repeat
     * the VOL at keyframes). A second I-VOP without one means the stream has none: the format then
     * goes out without it. Returns whether the format is out.
     */
    boolean probeChunk(byte[] data, int offset, int size) {
        if (formatOutput) return true;
        int end = offset + size;
        int firstVop = -1;
        for (int p = Mpeg4Headers.findStartCode(data, offset, end); p >= 0 && p + 3 < end; ) {
            int code = data[p + 3] & 0xff;
            int next = Mpeg4Headers.findStartCode(data, p + 4, end);
            int segmentEnd = next < 0 ? end : next;
            if (code == Mpeg4Headers.VOP_START) {
                firstVop = p;
                if (p + 4 < end && ((data[p + 4] & 0xff) >> 6) == Mpeg4Headers.VOP_I) {
                    probeIVops++;
                }
                break;
            }
            inspectHeader(data, p, code, segmentEnd, /* patch= */ false);
            if (next < 0) break;
            p = next;
        }
        if (vol != null) {
            int headerEnd = firstVop < 0 ? end : firstVop;
            byte[] csd = null;
            if (headerEnd > offset) {
                csd = Arrays.copyOfRange(data, offset, headerEnd);
                clearPackedFlag(csd, 0, csd.length);
            }
            outputMpeg4Format(csd);
            return true;
        }
        if (!extraDataProbed) {
            extraDataProbed = true;
            byte[] extra = format.extraData;
            for (int p = Mpeg4Headers.findStartCode(extra, 0, extra.length);
                 p >= 0 && p + 3 < extra.length; ) {
                int next = Mpeg4Headers.findStartCode(extra, p + 4, extra.length);
                int code = extra[p + 3] & 0xff;
                if (code != Mpeg4Headers.VOP_START) {
                    inspectHeader(extra, p, code, next < 0 ? extra.length : next, /* patch= */ false);
                }
                if (next < 0) break;
                p = next;
            }
            if (vol != null) {
                byte[] csd = extra.clone();
                clearPackedFlag(csd, 0, csd.length);
                stats.log("VOL taken from the strf extradata (none in the first video chunk)");
                outputMpeg4Format(csd);
                return true;
            }
        }
        if (probeIVops >= 2) {
            outputMpeg4Format(null);
            return true;
        }
        return false;
    }

    /** Header-only fallback when no video chunk could be probed (keeps prepare from hanging). */
    void outputFallbackFormat() {
        if (!formatOutput) {
            outputMpeg4Format(null);
        }
    }

    private Format.Builder baseFormat() {
        Format.Builder b = new Format.Builder()
                .setId(streamId)
                .setSampleMimeType(mimeType)
                .setWidth(format.width)
                .setHeight(format.height)
                .setFrameRate(header.getFrameRate())
                // Room for the largest frame: the muxer's suggestion, or 1.5 bytes per pixel.
                .setMaxInputSize(Math.max(header.suggestedBufferSize,
                        Math.max(64 * 1024, format.width * format.height * 3 / 2)) + 64);
        if (label != null && !label.isEmpty()) {
            b.setLabel(label);
        }
        return b;
    }

    private void outputMpeg4Format(@Nullable byte[] csd) {
        Format.Builder b = baseFormat();
        if (csd != null) {
            b.setInitializationData(Collections.singletonList(csd));
        }
        if (vol != null && vol.pixelWidthHeightRatio > 0 && vol.pixelWidthHeightRatio != 1f) {
            b.setPixelWidthHeightRatio(vol.pixelWidthHeightRatio);
        }
        output.format(b.build());
        formatOutput = true;
        decideTimestampMode();
        stats.log(String.format(Locale.ROOT,
                "video %s %dx%d %.3f fps (%d/%d), %s, profile 0x%02x, %s%s -> %s",
                StreamFormatChunk.fourccToString(format.compression), format.width, format.height,
                header.getFrameRate(), header.rate, header.scale,
                asp ? "MPEG-4 ASP" : "MPEG-4 SP", vosProfile & 0xff,
                vol != null ? vol.toString() : "no VOL found",
                packed ? ", PACKED bitstream" : "",
                reorder ? "display-order PTS (B-frames)" : "pts = frame index (I/P only)"));
    }

    private void decideTimestampMode() {
        boolean lowDelay;
        if (vol == null) {
            lowDelay = true;
        } else if (vol.volControlParameters) {
            lowDelay = vol.lowDelay;
        } else {
            // ffmpeg's default for a VOL without vol_control_parameters.
            lowDelay = vol.voType == Mpeg4Headers.VO_TYPE_SIMPLE
                    || vol.voType == Mpeg4Headers.VO_TYPE_ADVANCED_SIMPLE;
        }
        reorder = !lowDelay || packed;
        // "Needs an Advanced Simple decoder": judged by what the VOL actually uses. Nandub's
        // Supernatural s10-s13 declare ASP in the VOS (0xF5) but code a Simple object (vo_type 1,
        // low_delay, H.263 quant, I/P only) that any Simple Profile decoder plays; the VOS profile
        // decides only when there is no VOL to look at.
        if (vol != null) {
            asp = vol.voType == Mpeg4Headers.VO_TYPE_ADVANCED_SIMPLE || vol.quantType == 1
                    || vol.interlaced || vol.spriteEnable != 0 || !lowDelay || packed;
        } else {
            asp = (vosProfile >= 0xF0 && vosProfile <= 0xF7) || packed;
        }
        if (asp) stats.setMpeg4Asp(true);
    }

    /** Parses a VOS / VOL / user-data header segment starting at start code {@code p}. */
    private void inspectHeader(byte[] data, int p, int code, int segmentEnd, boolean patch) {
        if (code >= 0x20 && code <= 0x2F) {
            Mpeg4Headers.Vol v = Mpeg4Headers.parseVol(data, p + 4, segmentEnd);
            if (v.valid) {
                if (vol == null || vol.timeIncrementResolution != v.timeIncrementResolution) {
                    if (vol != null) {
                        stats.log("VOL changed mid-stream: " + v);
                    }
                    vol = v;
                }
            }
        } else if (code == Mpeg4Headers.VOS_START && p + 4 < segmentEnd) {
            vosProfile = data[p + 4] & 0xff;
        } else if (code == Mpeg4Headers.USER_DATA_START) {
            if (isPackedUserData(data, p + 4, segmentEnd) >= 0) {
                if (!packed) {
                    packed = true;
                    if (formatOutput) {
                        reorder = true;
                        asp = true;
                        stats.setMpeg4Asp(true);
                        stats.log("packed bitstream flag (DivX 'p') found - unpacking");
                    }
                }
                if (patch) {
                    clearPackedFlag(data, p, segmentEnd);
                }
            }
        }
    }

    /** Position of the trailing 'p' of a "DivX...p" user data string, or -1. */
    private static int isPackedUserData(byte[] data, int start, int end) {
        if (end - start < 5 || data[start] != 'D' || data[start + 1] != 'i' || data[start + 2] != 'v'
                || data[start + 3] != 'X') {
            return -1;
        }
        int e = start;
        while (e < end && data[e] != 0) e++;
        return (e - 1 > start && data[e - 1] == 'p') ? e - 1 : -1;
    }

    /** ffmpeg does the same: a decoder that saw 'p' would try to unpack again. */
    private static void clearPackedFlag(byte[] data, int from, int to) {
        for (int p = Mpeg4Headers.findStartCode(data, from, to); p >= 0 && p + 3 < to; ) {
            int next = Mpeg4Headers.findStartCode(data, p + 4, to);
            if ((data[p + 3] & 0xff) == Mpeg4Headers.USER_DATA_START) {
                int at = isPackedUserData(data, p + 4, next < 0 ? to : next);
                if (at >= 0) data[at] = 0;
            }
            if (next < 0) break;
            p = next;
        }
    }

    // ---- Samples ---------------------------------------------------------------------------

    @Override
    void onChunk(byte[] data, int offset, int size, int chunk) {
        if (chunk < seekKeyChunk) {
            return; // Read only because an audio stream needed an earlier start (see the seek map).
        }
        lastChunkSeen = Math.max(lastChunkSeen, chunk);
        if (!formatOutput) {
            if (isMpeg4) {
                probeFirstChunk(data, offset, size);
            } else {
                outputFormatFromHeader();
            }
        }
        if (size == 0) {
            return; // VfW "dropped frame" chunk: nothing to decode, the last picture stays.
        }
        if (!isMpeg4) {
            // Keyframe flags drive the sample queue's in-buffer seeks, so only real keyframes get
            // one. Beyond the end of idx1 (a truncated one, or a muxer that left the last frames
            // out) or without idx1 the index cannot say - and indexing it anyway threw AIOOBE, a
            // fatal mid-film error. Then the bitstream is asked: H.264 for an IDR slice, MS-MPEG-4
            // for its picture type; MJPEG is all keyframes.
            AviIndex idx = index;
            boolean key;
            if (idx != null && chunk < idx.count()) {
                key = idx.isKey(chunk);
            } else if (intraOnly) {
                key = true;
            } else if (isH264) {
                key = isH264Idr(data, offset, size);
            } else if (isMsMpeg4) {
                key = (data[offset] & 0xC0) == 0; // picture_type, 2 bits: 0 = I (as ffmpeg reads it)
            } else {
                key = chunk == 0 || needKeyframe; // Nothing to go by: only where decoding starts.
            }
            if (needKeyframe && !key && idx != null) {
                return;
            }
            needKeyframe = false;
            writeSample(data, offset, size, chunkTimeUs(chunk), key ? C.BUFFER_FLAG_KEY_FRAME : 0);
            return;
        }
        processMpeg4Chunk(data, offset, size, chunk);
    }

    /** Annex-B H.264 access unit: whether its first slice NAL is an IDR (nal_unit_type 5). */
    private static boolean isH264Idr(byte[] data, int offset, int size) {
        int end = offset + size;
        for (int p = Mpeg4Headers.findStartCode(data, offset, end); p >= 0 && p + 3 < end;
             p = Mpeg4Headers.findStartCode(data, p + 3, end)) {
            int type = data[p + 3] & 0x1f;
            if (type == 5) return true;
            if (type == 1) return false; // A non-IDR slice first (SPS/PPS/SEI/AUD are skipped).
        }
        return false;
    }

    private void processMpeg4Chunk(byte[] data, int offset, int size, int chunk) {
        int end = offset + size;
        int vopCount = 0;
        int unitStart = offset;
        for (int p = Mpeg4Headers.findStartCode(data, offset, end); p >= 0 && p + 3 < end; ) {
            int code = data[p + 3] & 0xff;
            int next = Mpeg4Headers.findStartCode(data, p + 4, end);
            if (code == Mpeg4Headers.VOP_START) {
                vopCount++;
                if (vopCount >= 2) {
                    // Packed: [headers + VOP1][VOP2] - VOP1 (with its headers) goes first.
                    handleUnit(data, unitStart, p - unitStart, chunk);
                    unitStart = p;
                }
            } else if (vopCount == 0) {
                inspectHeader(data, p, code, next < 0 ? end : next, /* patch= */ true);
            }
            if (next < 0) break;
            p = next;
        }
        if (vopCount >= 2) {
            stats.packedUnpacked.incrementAndGet();
            if (!packed) {
                packed = true;
                reorder = true;
                asp = true;
                stats.setMpeg4Asp(true);
                stats.log("two VOPs in chunk " + chunk + " - unpacking packed bitstream");
            }
        }
        if (vopCount == 0) {
            carryHeaders(data, offset, size); // A chunk with headers only (or garbage).
            return;
        }
        handleUnit(data, unitStart, end - unitStart, chunk);
    }

    private static int findVop(byte[] data, int from, int to) {
        for (int p = Mpeg4Headers.findStartCode(data, from, to); p >= 0 && p + 3 < to;
             p = Mpeg4Headers.findStartCode(data, p + 3, to)) {
            if ((data[p + 3] & 0xff) == Mpeg4Headers.VOP_START) return p;
        }
        return -1;
    }

    /** Keeps VOL/VOS/GOV/user-data bytes in front of a dropped VOP for the next emitted sample. */
    private void carryHeaders(byte[] data, int offset, int size) {
        int end = offset + size;
        int vopAt = findVop(data, offset, end);
        int headerEnd = vopAt < 0 ? end : vopAt;
        int first = Mpeg4Headers.findStartCode(data, offset, headerEnd);
        if (first < 0 || headerEnd - first <= 0) return;
        int length = headerEnd - first;
        headerCarry = ensure(headerCarry, headerCarryLength + length);
        System.arraycopy(data, first, headerCarry, headerCarryLength, length);
        headerCarryLength += length;
    }

    /** One VOP (with any headers in front of it). */
    private void handleUnit(byte[] data, int offset, int length, int chunk) {
        int end = offset + length;
        int vopAt = findVop(data, offset, end);
        if (vopAt < 0) {
            carryHeaders(data, offset, length);
            return;
        }
        Mpeg4Headers.Vol v = vol;
        Mpeg4Headers.parseVop(data, vopAt + 4, end, v != null ? v.timeIncrementBits : 0, vop);
        int type = vop.codingType;
        // The VOP clock (ISO/IEC 14496-2 6.3.5): I/P-VOPs advance the whole seconds; a B-VOP
        // counts its modulo_time_base from the reference before the latest one.
        long vopTimeUs = C.TIME_UNSET;
        if (type >= 0 && v != null && v.timeIncrementResolution > 0) {
            long seconds;
            if (type == Mpeg4Headers.VOP_B) {
                seconds = secondsPrevious + vop.moduloTimeBase;
            } else {
                secondsPrevious = secondsCurrent;
                secondsCurrent += vop.moduloTimeBase;
                seconds = secondsCurrent;
            }
            vopTimeUs = seconds * C.MICROS_PER_SECOND + AviStreamHeaderChunk.mulDiv(
                    vop.timeIncrement, C.MICROS_PER_SECOND, v.timeIncrementResolution);
        }
        if (vop.coded == 0 && end - vopAt <= MAX_NOT_CODED_VOP_SIZE) {
            stats.nvopsDropped.incrementAndGet();
            if (notCodedRun++ == 0) {
                notCodedRunStartChunk = chunk;
            }
            carryHeaders(data, offset, length);
            if (reorder && type != Mpeg4Headers.VOP_B && !needKeyframe) {
                // It stands for a reference (it repeats one): the held reference is shown now.
                flushPending(chunk);
                refsSinceReset++;
            }
            return;
        }
        endNotCodedRun(chunk);
        if (type == Mpeg4Headers.VOP_B) {
            stats.bframes.incrementAndGet();
            if (!reorder) {
                reorder = true;
                asp = true;
                stats.setMpeg4Asp(true);
                stats.log("B-VOP in a low_delay stream at chunk " + chunk
                        + " - switching to display-order PTS");
            }
        }
        boolean key = type == Mpeg4Headers.VOP_I;
        if (needKeyframe && !key) {
            if (type == Mpeg4Headers.VOP_B) stats.leadingBDropped.incrementAndGet();
            return;
        }
        if (!reorder) {
            needKeyframe = false;
            emit(data, offset, length, chunkTimeUs(chunk), key);
            // Count references here too: when a B-VOP later switches this stream to reorder mode
            // (a VOL without vol_control_parameters said low_delay), its B-frames already have both
            // references and take the pendingRef == null path, instead of being dropped as
            // open-GOP leftovers - which also held the next P back and left the early P on screen.
            refsSinceReset++;
            return;
        }
        if (type == Mpeg4Headers.VOP_B) {
            if (refsSinceReset < 2) {
                stats.leadingBDropped.incrementAndGet(); // Open-GOP B: its past reference is gone.
                return;
            }
            Unit u = copyUnit(data, offset, length, chunk, false, vopTimeUs);
            if (pendingRef == null) {
                emitUnit(u, bFramePts(u, Long.MAX_VALUE)); // Right after a not-coded boundary.
            } else {
                pendingB.add(u);
            }
            return;
        }
        needKeyframe = false;
        flushPending(chunk);
        pendingRef = copyUnit(data, offset, length, chunk, key, vopTimeUs);
        refsSinceReset++;
    }

    /** A new reference (or a not-coded one) arrived at {@code chunk}: show the held one. */
    private void flushPending(int chunk) {
        Unit ref = pendingRef;
        pendingRef = null;
        long refPts = Long.MAX_VALUE;
        if (ref != null) {
            long rulePts = chunkTimeUs(chunk);
            refPts = rulePts;
            if (ref.vopTimeUs != C.TIME_UNSET) {
                if (!anchorValid) {
                    anchorUs = rulePts - ref.vopTimeUs;
                    anchorValid = true;
                }
                long clockPts = anchorUs + ref.vopTimeUs;
                long diff = rulePts - clockPts;
                long frame = frameDurationUs();
                if (Math.abs(diff) * 2 <= frame) {
                    // Rule and clock agree: stay on the container's frame grid. This also cancels
                    // the VOP clock's drift - XviD rounds the frame rate into its time base (DH:
                    // 65534/2733 = 23.978 fps against the container's 23.976, ~0.2 s per episode).
                    anchorUs += diff;
                } else if (Math.abs(diff) > MAX_CLOCK_SKEW_FRAMES * frame) {
                    anchorUs = rulePts - ref.vopTimeUs; // Clock lost (bad header?): re-anchor.
                } else {
                    refPts = clockPts; // Packed stream: the rule is a frame off, the clock is right.
                }
            }
            emitUnit(ref, refPts);
        }
        for (int i = 0; i < pendingB.size(); i++) {
            Unit b = pendingB.get(i);
            emitUnit(b, bFramePts(b, refPts));
        }
        pendingB.clear();
    }

    /** A B-VOP's time from the VOP clock, or (untrusted clock) its own chunk time. */
    private long bFramePts(Unit b, long refPts) {
        long rulePts = chunkTimeUs(b.chunk);
        if (anchorValid && b.vopTimeUs != C.TIME_UNSET) {
            long clockPts = anchorUs + b.vopTimeUs;
            long diff = Math.abs(clockPts - rulePts);
            long frame = frameDurationUs();
            if (diff * 2 > frame && clockPts < refPts && diff <= MAX_CLOCK_SKEW_FRAMES * frame) {
                return clockPts; // Only where the chunk order is not the display slot (packed).
            }
        }
        return rulePts;
    }

    private long frameDurationUs() {
        return Math.max(1, chunkTimeUs(1));
    }

    private void endNotCodedRun(int chunk) {
        if (notCodedRun == 0) return;
        int run = notCodedRun;
        notCodedRun = 0;
        if (run > stats.longestNvopRun.get()) {
            stats.longestNvopRun.set(run);
        }
        if (run >= LOGGED_RUN_FRAMES) {
            stats.log(String.format(Locale.ROOT,
                    "not-coded run of %d VOPs (%.1f s) at %.1f s removed - previous picture held",
                    run, (chunkTimeUs(chunk) - chunkTimeUs(notCodedRunStartChunk)) / 1e6,
                    chunkTimeUs(notCodedRunStartChunk) / 1e6));
        }
    }

    private void emit(byte[] data, int offset, int length, long timeUs, boolean key) {
        int flags = key ? C.BUFFER_FLAG_KEY_FRAME : 0;
        if (headerCarryLength > 0) {
            int total = headerCarryLength + length;
            scratch = ensure(scratch, total);
            System.arraycopy(headerCarry, 0, scratch, 0, headerCarryLength);
            System.arraycopy(data, offset, scratch, headerCarryLength, length);
            headerCarryLength = 0;
            writeSample(scratch, 0, total, timeUs, flags);
        } else {
            writeSample(data, offset, length, timeUs, flags);
        }
    }

    private void emitUnit(Unit u, long timeUs) {
        emit(u.data, 0, u.length, timeUs, u.key);
        recycle(u.data);
        u.data = null;
    }

    private Unit copyUnit(byte[] data, int offset, int length, int chunk, boolean key,
                          long vopTimeUs) {
        Unit u = new Unit();
        u.data = obtain(length);
        System.arraycopy(data, offset, u.data, 0, length);
        u.length = length;
        u.chunk = chunk;
        u.key = key;
        u.vopTimeUs = vopTimeUs;
        return u;
    }

    private byte[] obtain(int length) {
        for (int i = 0, n = pool.size(); i < n; i++) {
            byte[] b = pool.pollFirst();
            if (b.length >= length) return b;
            pool.addLast(b);
        }
        return new byte[Math.max(length, 16 * 1024)];
    }

    private void recycle(@Nullable byte[] b) {
        if (b != null && pool.size() < 8) pool.addLast(b);
    }

    private static byte[] ensure(@Nullable byte[] b, int length) {
        if (b == null || b.length < length) {
            return new byte[Math.max(length, b == null ? 0 : b.length * 3 / 2)];
        }
        return b;
    }

    @Override
    void seek(long position, long timeUs) {
        super.seek(position, timeUs);
        if (pendingRef != null) recycle(pendingRef.data);
        pendingRef = null;
        for (Unit u : pendingB) recycle(u.data);
        pendingB.clear();
        headerCarryLength = 0;
        refsSinceReset = 0;
        needKeyframe = true;
        notCodedRun = 0;
        lastChunkSeen = -1;
        secondsCurrent = 0;
        secondsPrevious = 0;
        anchorValid = false;
        AviIndex idx = index;
        seekKeyChunk = (idx != null && idx.count() > 0)
                ? idx.keyframeAtOrBefore(Math.min(frameAt(timeUs), idx.count() - 1)) : -1;
        if (position == 0) seekKeyChunk = -1;
    }

    @Override
    void endOfInput() {
        if (pendingRef != null || !pendingB.isEmpty()) {
            flushPending(lastChunkSeen + 1);
        }
        endNotCodedRun(lastChunkSeen + 1);
    }
}
