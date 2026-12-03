package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.C;
import androidx.media3.common.Format;
import androidx.media3.common.MimeTypes;
import androidx.media3.extractor.Ac3Util;
import androidx.media3.extractor.DtsUtil;
import androidx.media3.extractor.MpegAudioUtil;
import androidx.media3.extractor.TrackOutput;
import java.util.Collections;
import java.util.Locale;

/**
 * An audio stream of an AVI.
 *
 * Timing: CBR streams (dwSampleSize != 0 - LostFilm's MP3 at 192k, AC3 in AVI) are timed by the
 * stream BYTE offset, which idx1 gives exactly for every chunk (see AviIndex): Media3's
 * chunk-counter timing gives LostFilm's alternating 1152/576-byte chunks the same average length
 * and makes the audio timestamps wobble by a frame. VBR streams (dwSampleSize == 0: Nandub's VBR
 * MP3, nBlockAlign=1152) are timed per chunk (one chunk = one frame = dwScale/dwRate seconds).
 *
 * Framing: MP3/MP2, AC3/E-AC3 and DTS are re-cut into whole frames, one sample each. AVI muxers
 * split frames across chunks freely (AC3 almost always), while both MediaCodec and FFmpeg audio
 * decoders want complete frames per input buffer. Anything else (PCM, AAC) is passed one chunk per
 * sample, as Media3 does.
 */
/* package */ final class AviAudioTrack extends AviTrack {

    private static final int CHUNK_TYPE_AUDIO = ('w' << 16) | ('b' << 24);

    private static final int KIND_RAW = 0;
    private static final int KIND_MPEG = 1;
    private static final int KIND_AC3 = 2;
    private static final int KIND_DTS = 3;

    private final int kind;
    private final boolean vbr;
    /** CBR: stream bytes per second, as exact num/den (bytes * den * 1e6 / num = us). */
    private final long bytesPerSecondNum;
    private final long bytesPerSecondDen;

    private byte[] work = new byte[32 * 1024];
    private int workLength;
    private long workStartByte;      // stream byte offset of work[0] (CBR)
    private long workStartUs;        // time of work[0] (VBR: running frame clock)
    private long nextExpectedByte = -1;
    private long runningBytes;       // stream bytes read so far (only when there is no index)
    private final byte[] headerBytes = new byte[16];
    private final MpegAudioUtil.Header mpegHeader = new MpegAudioUtil.Header();
    private final MpegAudioUtil.Header mpegNext = new MpegAudioUtil.Header();
    // The stream's MPEG version / layer / rate, locked from confirmed frames (rejects false syncs).
    private int mpegSampleRate = -1;
    private int mpegVersion = -1;
    @Nullable private String mpegMime;
    /** The previous frame ended exactly where the next one is looked for (no gap, no garbage). */
    private boolean inSync;
    private long vbrChunkUs = -1;    // VBR: duration of one chunk
    private long garbageBytes;
    private boolean garbageLogged;
    private boolean eac3Logged;

    AviAudioTrack(int streamId, AviStreamHeaderChunk header, StreamFormatChunk format,
                  @Nullable String label, TrackOutput output, AviStats stats) {
        super(streamId, CHUNK_TYPE_AUDIO, 0, header, format, label, output, stats);
        String mime = format.mimeType;
        if (MimeTypes.AUDIO_MPEG.equals(mime) || MimeTypes.AUDIO_MPEG_L2.equals(mime)) {
            kind = KIND_MPEG;
        } else if (MimeTypes.AUDIO_AC3.equals(mime)) {
            kind = KIND_AC3;
        } else if (MimeTypes.AUDIO_DTS.equals(mime)) {
            kind = KIND_DTS;
        } else {
            kind = KIND_RAW;
        }
        vbr = header.sampleSize == 0;
        long num = (long) header.sampleSize * header.rate;
        long den = header.scale;
        if (!vbr && num > 0 && den > 0 && format.averageBytesPerSecond > 0) {
            double declared = num / (double) den;
            if (Math.abs(declared - format.averageBytesPerSecond) > 0.02 * format.averageBytesPerSecond) {
                stats.log(String.format(Locale.ROOT,
                        "audio #%d: strh says %.0f B/s, WAVEFORMATEX %d B/s - using WAVEFORMATEX",
                        streamId, declared, format.averageBytesPerSecond));
                num = format.averageBytesPerSecond;
                den = 1;
            }
        } else if (!vbr && (num <= 0 || den <= 0)) {
            num = Math.max(1, format.averageBytesPerSecond);
            den = 1;
        }
        bytesPerSecondNum = num;
        bytesPerSecondDen = den;
        outputFormat();
    }

    private void outputFormat() {
        Format.Builder b = new Format.Builder()
                .setId(streamId)
                .setSampleMimeType(format.mimeType)
                .setChannelCount(format.channelCount)
                .setSampleRate(format.sampleRate);
        if (format.averageBytesPerSecond > 0) {
            b.setAverageBitrate(format.averageBytesPerSecond * 8);
        }
        if (MimeTypes.AUDIO_RAW.equals(format.mimeType)) {
            int enc;
            switch (format.bitsPerSample) {
                case 8: enc = C.ENCODING_PCM_8BIT; break;
                case 24: enc = C.ENCODING_PCM_24BIT; break;
                case 32: enc = C.ENCODING_PCM_32BIT; break;
                default: enc = C.ENCODING_PCM_16BIT; break;
            }
            b.setPcmEncoding(enc);
        }
        if (MimeTypes.AUDIO_AAC.equals(format.mimeType) && format.extraData.length > 0) {
            b.setInitializationData(Collections.singletonList(format.extraData));
        }
        if (kind == KIND_RAW) {
            b.setMaxInputSize(Math.max(header.suggestedBufferSize, 64 * 1024));
        }
        if (label != null && !label.isEmpty()) {
            b.setLabel(label);
        }
        output.format(b.build());
        output.durationUs(durationUs());
    }

    String describe() {
        return String.format(Locale.ROOT, "audio #%d tag 0x%04x %s %d Hz %dch %d kbps %s%s",
                streamId, format.formatTag, format.mimeType, format.sampleRate, format.channelCount,
                format.averageBytesPerSecond * 8 / 1000,
                vbr ? "VBR (" + header.scale + "/" + header.rate + " s per chunk)"
                        : "CBR (block " + header.sampleSize + ")",
                label != null ? " \"" + label + "\"" : "");
    }

    @Override
    long durationUs() {
        if (vbr) {
            return header.getDurationUs();
        }
        // CBR: dwLength counts dwSampleSize-byte blocks.
        return bytesToUs((long) header.length * Math.max(1, header.sampleSize));
    }

    long bytesToUs(long streamBytes) {
        if (bytesPerSecondNum <= 0) return 0;
        return AviStreamHeaderChunk.mulDiv(streamBytes, bytesPerSecondDen * C.MICROS_PER_SECOND,
                bytesPerSecondNum);
    }

    long usToBytes(long timeUs) {
        return AviStreamHeaderChunk.mulDiv(Math.max(0, timeUs), bytesPerSecondNum,
                bytesPerSecondDen * C.MICROS_PER_SECOND);
    }

    private long chunkUs() {
        if (vbrChunkUs < 0) {
            vbrChunkUs = header.unitsToUs(1);
        }
        return vbrChunkUs;
    }

    /** The file position to start reading at so that this stream has data from {@code timeUs}. */
    long positionForTime(long timeUs) {
        AviIndex idx = index;
        if (idx == null || idx.count() == 0) return -1;
        int chunk;
        if (vbr) {
            long c = header.scale <= 0 ? 0 : AviStreamHeaderChunk.mulDiv(Math.max(0, timeUs),
                    header.rate, (long) header.scale * C.MICROS_PER_SECOND);
            chunk = (int) Math.min(idx.count() - 1, c);
        } else {
            chunk = idx.chunkContainingByte(usToBytes(timeUs));
        }
        return idx.offset(Math.max(0, chunk));
    }

    /** Presentation time of the start of chunk {@code chunk}. */
    long chunkTimeUs(int chunk) {
        if (vbr) {
            return header.unitsToUs(chunk);
        }
        AviIndex idx = index;
        return bytesToUs(idx != null ? idx.bytesBefore(chunk) : runningBytes);
    }

    @Override
    void onChunk(byte[] data, int offset, int size, int chunk) {
        AviIndex idx = index;
        long chunkStartByte = idx != null && chunk < idx.count() ? idx.bytesBefore(chunk) : runningBytes;
        long chunkStartUs = vbr ? header.unitsToUs(chunk) : bytesToUs(chunkStartByte);
        runningBytes = chunkStartByte + size;
        if (size <= 0) {
            return;
        }
        if (kind == KIND_RAW) {
            writeSample(data, offset, size, chunkStartUs, C.BUFFER_FLAG_KEY_FRAME);
            return;
        }
        if (workLength == 0 || nextExpectedByte != chunkStartByte) {
            // Fresh start (first chunk, after a seek, or a gap): frames restart at this chunk.
            if (workLength > 0 || nextExpectedByte != chunkStartByte) {
                inSync = false;
            }
            workLength = 0;
            workStartByte = chunkStartByte;
            workStartUs = chunkStartUs;
        }
        nextExpectedByte = chunkStartByte + size;
        if (work.length < workLength + size) {
            byte[] w = new byte[Math.max(work.length * 2, workLength + size)];
            System.arraycopy(work, 0, w, 0, workLength);
            work = w;
        }
        System.arraycopy(data, offset, work, workLength, size);
        workLength += size;
        drainFrames();
    }

    private void drainFrames() {
        int o = 0;
        long vbrTimeUs = workStartUs;
        while (true) {
            int frameSize = frameSizeAt(o);
            if (frameSize == 0) break;          // Need the next chunk.
            if (frameSize < 0) {                // Not a sync word: resynchronise.
                o++;
                garbageBytes++;
                inSync = false;
                continue;
            }
            long timeUs = vbr ? vbrTimeUs : bytesToUs(workStartByte + o);
            writeSample(work, o, frameSize, timeUs, C.BUFFER_FLAG_KEY_FRAME);
            inSync = true;
            if (vbr) {
                vbrTimeUs += frameDurationUs(o);
            }
            o += frameSize;
        }
        if (garbageBytes > 0 && !garbageLogged) {
            garbageLogged = true;
            stats.log("audio #" + streamId + ": skipped " + garbageBytes
                    + " bytes that were not " + format.mimeType + " frames");
        }
        if (o > 0) {
            System.arraycopy(work, o, work, 0, workLength - o);
            workLength -= o;
            workStartByte += o;
            workStartUs = vbr ? vbrTimeUs : bytesToUs(workStartByte);
        }
    }

    private long frameDurationUs(int o) {
        int samples;
        int rate = format.sampleRate;
        switch (kind) {
            case KIND_MPEG:
                samples = mpegHeader.samplesPerFrame;
                rate = mpegHeader.sampleRate;
                break;
            case KIND_AC3:
                samples = 1536;
                break;
            default:
                samples = 0;
        }
        if (samples <= 0 || rate <= 0) return chunkUs();
        return samples * C.MICROS_PER_SECOND / rate;
    }

    /** >0: a complete frame of that size starts at o; 0: need more data; -1: no sync at o. */
    private int frameSizeAt(int o) {
        int left = workLength - o;
        switch (kind) {
            case KIND_MPEG: {
                if (left < 4) return 0;
                if (!readMpegHeader(o, mpegHeader)) return -1;
                int fs = mpegHeader.frameSize;
                boolean locked = mpegSampleRate > 0 && isSameMpegStream(mpegHeader,
                        mpegVersion, mpegMime, mpegSampleRate);
                if (locked && inSync) {
                    return fs <= left ? fs : 0; // Frame after frame: nothing to doubt.
                }
                // Locking on, or back in sync after garbage or a gap: a sync word is only believed
                // when the next frame's header follows it with the same version, layer and rate.
                // Taking the first 0xFFE as the lock let one false sync (an ID3 tag, junk copied
                // from the source .mp3, a chunk starting mid-frame) fix e.g. 24 kHz and then
                // throw away every real 48 kHz frame: a silent track for the whole film, no error.
                // A first lock at another rate than WAVEFORMATEX's, or a lock that no longer fits,
                // is only taken after three frames agree.
                int needed = locked || (mpegSampleRate < 0
                        && mpegHeader.sampleRate == format.sampleRate) ? 2 : 3;
                int confirmed = confirmMpegFrames(o, needed);
                if (confirmed <= 0) {
                    return confirmed; // 0: wait for the next chunk to see the following header.
                }
                if (!locked) {
                    if (mpegSampleRate > 0) {
                        stats.log(String.format(Locale.ROOT,
                                "audio #%d: MPEG stream changed to %s %d Hz - following it",
                                streamId, mpegHeader.mimeType, mpegHeader.sampleRate));
                    }
                    mpegSampleRate = mpegHeader.sampleRate;
                    mpegVersion = mpegHeader.version;
                    mpegMime = mpegHeader.mimeType;
                }
                return fs <= left ? fs : 0;
            }
            case KIND_AC3: {
                if (left < 6) return 0;
                if (work[o] != 0x0B || work[o + 1] != 0x77) return -1;
                System.arraycopy(work, o, headerBytes, 0, 6);
                int fs = Ac3Util.parseAc3SyncframeSize(java.util.Arrays.copyOf(headerBytes, 6));
                if (fs <= 6) return -1;
                if (!eac3Logged && ((headerBytes[5] & 0xF8) >> 3) > 10) {
                    eac3Logged = true;
                    stats.log("audio #" + streamId + ": E-AC3 frames in an AC3-tagged stream");
                }
                return fs <= left ? fs : 0;
            }
            case KIND_DTS: {
                if (left < 16) return 0;
                int sync = ((work[o] & 0xff) << 24) | ((work[o + 1] & 0xff) << 16)
                        | ((work[o + 2] & 0xff) << 8) | (work[o + 3] & 0xff);
                if (sync != 0x7FFE8001 && sync != 0xFE7F0180 && sync != 0x1FFFE800
                        && sync != 0xFF1F00E8) {
                    return -1;
                }
                System.arraycopy(work, o, headerBytes, 0, 16);
                int fs = DtsUtil.getDtsFrameSize(headerBytes.clone());
                if (fs <= 16) return -1;
                return fs <= left ? fs : 0;
            }
            default:
                return left;
        }
    }

    /** Parses an MPEG audio frame header at work[o] into {@code header}; false if there is none. */
    private boolean readMpegHeader(int o, MpegAudioUtil.Header header) {
        int h = ((work[o] & 0xff) << 24) | ((work[o + 1] & 0xff) << 16)
                | ((work[o + 2] & 0xff) << 8) | (work[o + 3] & 0xff);
        return (h & 0xFFE00000) == 0xFFE00000 && header.setForHeaderData(h)
                && header.frameSize > 4;
    }

    private static boolean isSameMpegStream(MpegAudioUtil.Header h, int version,
                                            @Nullable String mime, int sampleRate) {
        return h.version == version && h.sampleRate == sampleRate
                && (h.mimeType == null ? mime == null : h.mimeType.equals(mime));
    }

    /**
     * Whether {@code frames} frame headers of the same stream follow each other from work[o] (the
     * one at o is already in mpegHeader): 1 yes, -1 no, 0 not enough data yet to tell.
     */
    private int confirmMpegFrames(int o, int frames) {
        int p = o;
        int size = mpegHeader.frameSize;
        for (int k = 1; k < frames; k++) {
            p += size;
            if (p + 4 > workLength) return 0;
            if (!readMpegHeader(p, mpegNext) || !isSameMpegStream(mpegNext, mpegHeader.version,
                    mpegHeader.mimeType, mpegHeader.sampleRate)) {
                return -1;
            }
            size = mpegNext.frameSize;
        }
        return 1;
    }

    @Override
    void seek(long position, long timeUs) {
        super.seek(position, timeUs);
        workLength = 0;
        nextExpectedByte = -1;
        inSync = false;
        if (position == 0) runningBytes = 0;
    }

    @Override
    void endOfInput() {
        workLength = 0; // A partial frame at the very end is not decodable.
    }
}
