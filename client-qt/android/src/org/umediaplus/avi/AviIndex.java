package org.umediaplus.avi;

import java.util.Arrays;

/**
 * One stream's slice of the idx1 index: where every chunk of the stream sits in the file, how big
 * it is and whether it is a keyframe.
 *
 * Why the extractor keeps the whole thing instead of Media3's keyframe-only list: the stock
 * AviExtractor counts chunks as it reads them and derives every timestamp from that counter
 * ("chunk index * duration / chunk count"). Two things break that on the files this app plays:
 *  - audio chunks of different sizes (LostFilm MP3 CBR alternates 1152- and 576-byte chunks,
 *    i.e. 48 ms and 24 ms of sound) all get the same "average" duration, so audio timestamps
 *    wander back and forth by up to a chunk and the sink reports discontinuities;
 *  - after a seek the counter has to be re-derived from a position, which the stock code does
 *    with a keyframe search that is wrong for streams whose seek position is not their own
 *    keyframe (audio streams, or video when an audio chunk sits earlier).
 * With the full index every chunk read from the file is looked up by its exact file position, so
 * its index - and with it its timestamp (frame number for video, byte offset for CBR audio) - is
 * exact no matter where reading started. Memory: 12 bytes per chunk (+8 per audio chunk), about
 * 3 MB for a 45-minute episode with two audio tracks.
 */
/* package */ final class AviIndex {

    private long[] offsets = new long[1024];   // file position of each chunk's 8-byte header
    private int[] sizes = new int[1024];
    private boolean[] keys = new boolean[1024];
    private int count;
    private long[] cumulativeBytes;             // bytes of this stream before chunk i (audio timing)
    private int[] keyChunks;                    // chunk indices of keyframes, ascending
    private int maxSize;
    private boolean sorted = true;

    void add(long offset, int size, boolean key) {
        if (count == offsets.length) {
            int n = count * 3 / 2 + 1;
            offsets = Arrays.copyOf(offsets, n);
            sizes = Arrays.copyOf(sizes, n);
            keys = Arrays.copyOf(keys, n);
        }
        if (count > 0 && offset <= offsets[count - 1]) {
            sorted = false;
        }
        offsets[count] = offset;
        sizes[count] = size;
        keys[count] = key;
        maxSize = Math.max(maxSize, size);
        count++;
    }

    /** Freezes the index; call once after the last add(). */
    void commit(boolean allKeyframes) {
        offsets = Arrays.copyOf(offsets, count);
        sizes = Arrays.copyOf(sizes, count);
        keys = Arrays.copyOf(keys, count);
        if (!sorted) {
            // idx1 is written in file order by every muxer we know of; keep correctness anyway.
            Integer[] order = new Integer[count];
            for (int i = 0; i < count; i++) order[i] = i;
            final long[] o = offsets;
            Arrays.sort(order, (a, b) -> Long.compare(o[a], o[b]));
            long[] no = new long[count];
            int[] ns = new int[count];
            boolean[] nk = new boolean[count];
            for (int i = 0; i < count; i++) {
                no[i] = offsets[order[i]];
                ns[i] = sizes[order[i]];
                nk[i] = keys[order[i]];
            }
            offsets = no;
            sizes = ns;
            keys = nk;
        }
        cumulativeBytes = new long[count + 1];
        int nKeys = 0;
        for (int i = 0; i < count; i++) {
            cumulativeBytes[i + 1] = cumulativeBytes[i] + sizes[i];
            if (keys[i] || allKeyframes) nKeys++;
        }
        keyChunks = new int[nKeys];
        for (int i = 0, k = 0; i < count; i++) {
            if (keys[i] || allKeyframes) keyChunks[k++] = i;
        }
        if (keyChunks.length == 0 && count > 0) {
            keyChunks = new int[] {0};
        }
    }

    int count() {
        return count;
    }

    int maxChunkSize() {
        return maxSize;
    }

    long offset(int chunk) {
        return offsets[chunk];
    }

    int size(int chunk) {
        return sizes[chunk];
    }

    boolean isKey(int chunk) {
        return keys[chunk];
    }

    int keyframeCount() {
        return keyChunks.length;
    }

    /** Bytes of this stream stored before chunk {@code chunk} (chunk may equal count()). */
    long bytesBefore(int chunk) {
        return cumulativeBytes[Math.max(0, Math.min(chunk, count))];
    }

    /** The chunk whose header starts at {@code filePosition}, or -1. */
    int find(long filePosition) {
        int i = Arrays.binarySearch(offsets, 0, count, filePosition);
        return i >= 0 ? i : -1;
    }

    /** The first chunk whose header is at or after {@code filePosition} (count() if none). */
    int ceil(long filePosition) {
        int i = Arrays.binarySearch(offsets, 0, count, filePosition);
        return i >= 0 ? i : -i - 1;
    }

    /** The last keyframe chunk at or before {@code chunk} (the first keyframe if none). */
    int keyframeAtOrBefore(int chunk) {
        int i = Arrays.binarySearch(keyChunks, chunk);
        if (i >= 0) return keyChunks[i];
        i = -i - 2;
        return keyChunks[Math.max(0, i)];
    }

    /** The first keyframe chunk after {@code chunk}, or -1. */
    int keyframeAfter(int chunk) {
        int i = Arrays.binarySearch(keyChunks, chunk + 1);
        if (i < 0) i = -i - 1;
        return i < keyChunks.length ? keyChunks[i] : -1;
    }

    /** The chunk holding stream byte {@code streamByte} (for CBR audio); count()-1 at most. */
    int chunkContainingByte(long streamByte) {
        int i = Arrays.binarySearch(cumulativeBytes, 0, count + 1, streamByte);
        if (i >= 0) {
            // cumulativeBytes[i] == streamByte: chunk i starts there (skip empty chunks backwards).
            return Math.min(i, count - 1);
        }
        return Math.max(0, Math.min(-i - 2, count - 1));
    }
}
