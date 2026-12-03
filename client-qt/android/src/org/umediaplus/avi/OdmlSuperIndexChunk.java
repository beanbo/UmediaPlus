package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.util.ParsableByteArray;

/**
 * The OpenDML super index ('indx' in a strl, AVISUPERINDEX): where the stream's standard indexes
 * (ix## chunks) live. Only read to recognise a multi-RIFF file: a super index entry pointing past
 * the end of the first RIFF means the movie continues in "RIFF AVIX" lists, which this extractor
 * does not read (it plays the first RIFF only, whose idx1 and movi end about 1 GB into the file).
 * Single-RIFF OpenDML files (VirtualDub's AVI 2.0 mode) carry an indx too, but all its entries
 * point inside the first RIFF; ffmpeg keeps the space as JUNK until the file actually outgrows one
 * RIFF, and only then turns it into indx with one entry per RIFF.
 */
/* package */ final class OdmlSuperIndexChunk implements AviChunk {

  private static final int AVI_INDEX_OF_INDEXES = 0x00;

  /** Parses the chunk body; null when it is not a super index (e.g. a misplaced ix## body). */
  @Nullable
  public static OdmlSuperIndexChunk parseFrom(ParsableByteArray body) {
    if (body.bytesLeft() < 24) {
      return null;
    }
    int longsPerEntry = body.readLittleEndianUnsignedShort();
    body.skipBytes(1); // bIndexSubType
    int indexType = body.readUnsignedByte();
    long entriesInUse = body.readLittleEndianUnsignedInt();
    body.skipBytes(16); // dwChunkId, dwReserved[3]
    if (indexType != AVI_INDEX_OF_INDEXES || longsPerEntry != 4) {
      return null;
    }
    long maxOffset = -1;
    for (long i = 0; i < entriesInUse && body.bytesLeft() >= 16; i++) {
      long offset = body.readLittleEndianLong(); // qwOffset: absolute file position of the ix##
      body.skipBytes(8); // dwSize, dwDuration
      maxOffset = Math.max(maxOffset, offset);
    }
    return new OdmlSuperIndexChunk(entriesInUse, maxOffset);
  }

  public final long entriesInUse;
  /** Largest ix## position the super index points at, or -1 when it has no entries. */
  public final long maxEntryOffset;

  private OdmlSuperIndexChunk(long entriesInUse, long maxEntryOffset) {
    this.entriesInUse = entriesInUse;
    this.maxEntryOffset = maxEntryOffset;
  }

  @Override
  public int getType() {
    return UmpAviExtractor.FOURCC_indx;
  }
}
