package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.util.ParsableByteArray;
import androidx.media3.extractor.TrackOutput;

/**
 * One AVI stream the extractor turns into a Media3 track. Replaces Media3's ChunkReader: instead of
 * counting chunks as they go by, a track resolves every chunk it is handed to its exact index in
 * idx1 by file position (see AviIndex for why), and it gets the whole chunk at once so it can
 * rewrite it (MPEG-4 unpacking / not-coded drop) or re-frame it (audio).
 */
/* package */ abstract class AviTrack {

    final int streamId;
    final AviStreamHeaderChunk header;
    final StreamFormatChunk format;
    @Nullable final String label;
    final TrackOutput output;
    final AviStats stats;
    private final int chunkId;
    private final int alternativeChunkId;

    /** The stream's part of idx1; null until idx1 is parsed, or when the file has none. */
    @Nullable AviIndex index;
    private int nextChunk;
    private boolean indexMissLogged;
    private final ParsableByteArray wrapper = new ParsableByteArray();

    AviTrack(int streamId, int chunkType, int alternativeChunkType, AviStreamHeaderChunk header,
             StreamFormatChunk format, @Nullable String label, TrackOutput output, AviStats stats) {
        this.streamId = streamId;
        this.header = header;
        this.format = format;
        this.label = label;
        this.output = output;
        this.stats = stats;
        this.chunkId = chunkIdFourCc(streamId, chunkType);
        this.alternativeChunkId =
                alternativeChunkType == 0 ? -1 : chunkIdFourCc(streamId, alternativeChunkType);
    }

    static int chunkIdFourCc(int streamId, int chunkType) {
        int tens = streamId / 10;
        int ones = streamId % 10;
        return (('0' + ones) << 8) | ('0' + tens) | chunkType;
    }

    final boolean handlesChunkId(int id) {
        return id == chunkId || id == alternativeChunkId;
    }

    /** Index of the chunk whose header starts at {@code filePosition}. */
    final int resolveChunkIndex(long filePosition) {
        AviIndex idx = index;
        if (idx != null) {
            int i = idx.find(filePosition);
            if (i >= 0) {
                nextChunk = i + 1;
                return i;
            }
            if (!indexMissLogged) {
                indexMissLogged = true;
                stats.log("stream " + streamId + ": chunk at " + filePosition
                        + " is not in idx1 - counting chunks from here on");
            }
        }
        return nextChunk++;
    }

    /** Called from the extractor's seek(); {@code position} is where reading resumes. */
    void seek(long position, long timeUs) {
        if (position == 0) {
            nextChunk = 0;
        }
    }

    /** Handles one chunk body data[offset, offset + size) with the given index in the stream. */
    abstract void onChunk(byte[] data, int offset, int size, int chunkIndex);

    /** The movi list ended: emit anything held back. */
    abstract void endOfInput();

    abstract long durationUs();

    /** Writes one sample to the Media3 track. */
    final void writeSample(byte[] data, int offset, int length, long timeUs, int flags) {
        if (length <= 0) {
            return;
        }
        wrapper.reset(data, offset + length);
        wrapper.setPosition(offset);
        output.sampleData(wrapper, length);
        output.sampleMetadata(timeUs, flags, length, /* offset= */ 0, /* cryptoData= */ null);
    }
}
