/*
 * Copyright 2022 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
/*
 * NOTICE: vendored from AndroidX Media3 1.11.1
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/AviExtractor.java), Apache-2.0,
 * and substantially modified for UmediaPlus:
 *  - chunks go to AviVideoTrack / AviAudioTrack (whole chunk at a time) instead of ChunkReader:
 *    MPEG-4 not-coded VOP drop, packed-bitstream unpacking, display-order PTS for B-frames, audio
 *    re-framing and byte-exact CBR timing (see those classes);
 *  - the full idx1 is kept per stream and every chunk is identified by its file position, so
 *    timestamps stay exact after any seek (the stock chunk counter drifts);
 *  - the first video chunk is probed before idx1 is read, so the MPEG-4 VOL reaches the decoder as
 *    csd-0 and the player can seek straight to the resume point once the index is in;
 *  - seek points start early enough for every audio stream to have data at the keyframe time;
 *  - a missing idx1 degrades to unseekable playback, a truncated one to seek points for the part
 *    that is there, and a file cut inside movi ends cleanly at the cut, instead of an EOFException
 *    that the player's retry-forever policy would retry at the same position forever;
 *  - a damaged stretch of movi is resynchronised at the next idx1 chunk (or the next plausible
 *    chunk header), never by trusting a garbage size field, which used to skip tens of minutes;
 *  - an OpenDML file that continues past its first RIFF (RIFF AVIX) is rejected up front, so the
 *    player falls back to libVLC instead of ending about 1 GB into the film;
 *  - chunks are read atomically (header + body) so a retried network read resumes cleanly;
 *  - no android.* dependencies (the extractor is unit-tested on a plain JVM against real files).
 * Upstream's ideas for B-frame timing and VOL parsing came from dburckh's Media3Avi (Apache-2.0).
 */
package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.C;
import androidx.media3.common.ParserException;
import androidx.media3.common.util.ParsableByteArray;
import androidx.media3.extractor.Extractor;
import androidx.media3.extractor.ExtractorInput;
import androidx.media3.extractor.ExtractorOutput;
import androidx.media3.extractor.PositionHolder;
import androidx.media3.extractor.SeekMap;
import androidx.media3.extractor.SeekPoint;
import androidx.media3.extractor.TrackOutput;
import java.io.EOFException;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Locale;

/**
 * Extracts data from the AVI container format.
 *
 * <p>Spec: https://docs.microsoft.com/en-us/windows/win32/directshow/avi-riff-file-reference.
 */
public final class UmpAviExtractor implements Extractor {

  public static final int FOURCC_RIFF = 0x46464952;
  public static final int FOURCC_AVI_ = 0x20495641; // AVI<space>
  public static final int FOURCC_LIST = 0x5453494c;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_avih = 0x68697661;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_hdrl = 0x6c726468;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_strl = 0x6c727473;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_movi = 0x69766f6d;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_rec_ = 0x20636572; // rec<space>

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_idx1 = 0x31786469;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_indx = 0x78646e69;

  public static final int FOURCC_AVIX = 0x58495641;

  public static final int FOURCC_JUNK = 0x4b4e554a;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_strf = 0x66727473;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_strn = 0x6e727473;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_strh = 0x68727473;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_auds = 0x73647561;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_txts = 0x73747874;

  @SuppressWarnings("ConstantCaseForConstants")
  public static final int FOURCC_vids = 0x73646976;

  private static final int STATE_SKIPPING_TO_HDRL = 0;
  private static final int STATE_READING_HDRL_HEADER = 1;
  private static final int STATE_READING_HDRL_BODY = 2;
  private static final int STATE_FINDING_MOVI_HEADER = 3;
  private static final int STATE_PROBING_FIRST_VIDEO = 4;
  private static final int STATE_FINDING_IDX1_HEADER = 5;
  private static final int STATE_READING_IDX1_BODY = 6;
  private static final int STATE_READING_SAMPLES = 7;
  private static final int STATE_CHECKING_RIFF_TAIL = 8;

  private static final int AVIIF_KEYFRAME = 16;

  /**
   * Maximum size to skip using {@link ExtractorInput#skip}. Boxes larger than this size are skipped
   * using {@link #RESULT_SEEK}.
   */
  private static final long RELOAD_MINIMUM_SEEK_DISTANCE = 256 * 1024;

  /** How far into movi the first video chunk may be looked for before idx1 is read. */
  private static final long PROBE_LIMIT_BYTES = 4 * 1024 * 1024;

  /** Largest distance an audio stream may pull the seek point back from the video keyframe. */
  private static final long MAX_AUDIO_PREROLL_BYTES = 8 * 1024 * 1024;

  /** Give up resynchronising a broken movi after walking this many bytes (without idx1). */
  private static final int MAX_RESYNC_BYTES = 4 * 1024 * 1024;

  /** Larger hdrl lists are damage (real ones are a few KB; ffmpeg's with OpenDML ~20 KB). */
  private static final int MAX_HDRL_BYTES = 16 * 1024 * 1024;

  /** idx1 is read up to this size: a 3-hour film's is under 20 MB, bigger is a damaged size. */
  private static final long MAX_IDX1_BYTES = 64 * 1024 * 1024;

  /** Boxes looked at between movi and idx1 before giving up on finding it. */
  private static final int MAX_BOXES_AFTER_MOVI = 16;

  /** A stream chunk that idx1 does not list is not believed beyond this size (see readMoviChunks). */
  private static final long MAX_UNINDEXED_CHUNK_BYTES = 64 * 1024 * 1024;

  private final AviStats stats;
  private final ParsableByteArray scratch;

  private int state;
  private ExtractorOutput extractorOutput;
  @Nullable private AviMainHeaderChunk aviHeader;
  private long durationUs;
  private AviTrack[] tracks;
  @Nullable private AviVideoTrack videoTrack;

  private long pendingReposition;
  private int hdrlSize;
  private long moviStart;
  private long moviEnd;
  /** End of the first RIFF (padded): where an OpenDML file goes on with "RIFF AVIX". */
  private long riffEnd;
  /** Number of strl lists = stream numbers a "##xx" chunk id may carry. */
  private int streamCount;
  private long idx1BodySize;
  private int boxesAfterMovi;
  /** idx1, read and waiting for the RIFF-tail check before it becomes the seek map. */
  @Nullable private ParsableByteArray pendingIdx1;
  private boolean riffTailChecked;
  private boolean seekMapHasBeenOutput;
  private byte[] chunkBuffer;
  /** Where the current damaged stretch of movi began, or C.INDEX_UNSET when in sync. */
  private long resyncStart;
  /** Bytes walked one by one in the current damaged stretch (no idx1 chunk to jump to). */
  private int resyncBytes;
  /** The input length a truncation was first seen at (see confirmTruncated). */
  private long truncatedLength;
  private boolean sizeMismatchLogged;
  private final byte[] lookahead = new byte[8];

  public UmpAviExtractor(AviStats stats) {
    this.stats = stats;
    scratch = new ParsableByteArray(/* limit= */ 12);
    tracks = new AviTrack[0];
    moviStart = C.INDEX_UNSET;
    moviEnd = C.INDEX_UNSET;
    riffEnd = C.INDEX_UNSET;
    hdrlSize = C.LENGTH_UNSET;
    durationUs = C.TIME_UNSET;
    resyncStart = C.INDEX_UNSET;
    truncatedLength = C.LENGTH_UNSET;
    chunkBuffer = new byte[128 * 1024];
  }

  // Extractor implementation.

  @Override
  public void init(ExtractorOutput output) {
    this.state = STATE_SKIPPING_TO_HDRL;
    this.extractorOutput = output;
    pendingReposition = C.INDEX_UNSET;
  }

  @Override
  public boolean sniff(ExtractorInput input) throws IOException {
    input.peekFully(scratch.getData(), /* offset= */ 0, /* length= */ 12);
    scratch.setPosition(0);
    if (scratch.readLittleEndianInt() != FOURCC_RIFF) {
      return false;
    }
    scratch.skipBytes(4); // Skip the RIFF chunk length.
    return scratch.readLittleEndianInt() == FOURCC_AVI_;
  }

  @Override
  public int read(ExtractorInput input, PositionHolder seekPosition) throws IOException {
    if (resolvePendingReposition(input, seekPosition)) {
      return RESULT_SEEK;
    }
    switch (state) {
      case STATE_SKIPPING_TO_HDRL:
        // Check for RIFF and AVI fourcc's just in case the caller did not sniff, in order to
        // provide a meaningful error if the input is not an AVI file.
        if (sniff(input)) {
          // sniff() left the RIFF header in scratch. Its size says where the first RIFF ends,
          // which is where an OpenDML file continues with "RIFF AVIX" (see checkRiffTail).
          scratch.setPosition(4);
          long riffSize = scratch.readLittleEndianUnsignedInt();
          riffEnd = 8 + riffSize + (riffSize & 1);
          input.skipFully(/* length= */ 12);
        } else {
          throw ParserException.createForMalformedContainer(
              /* message= */ "AVI Header List not found", /* cause= */ null);
        }
        state = STATE_READING_HDRL_HEADER;
        return RESULT_CONTINUE;
      case STATE_READING_HDRL_HEADER:
        input.readFully(scratch.getData(), /* offset= */ 0, /* length= */ 12);
        scratch.setPosition(0);
        int chunkType = scratch.readLittleEndianInt();
        int chunkSize = scratch.readLittleEndianInt();
        int listType = scratch.readLittleEndianInt();
        if (chunkType != FOURCC_LIST || listType != FOURCC_hdrl) {
          throw ParserException.createForMalformedContainer(
              /* message= */ "hdrl expected, found: " + Integer.toHexString(listType),
              /* cause= */ null);
        }
        if (chunkSize < 4 || chunkSize > MAX_HDRL_BYTES) {
          // A damaged size would otherwise allocate up to 2 GB, or a negative array.
          throw ParserException.createForMalformedContainer(
              /* message= */ "hdrl size " + (chunkSize & 0xffffffffL), /* cause= */ null);
        }
        hdrlSize = chunkSize;
        state = STATE_READING_HDRL_BODY;
        return RESULT_CONTINUE;
      case STATE_READING_HDRL_BODY:
        // hdrlSize includes the LIST type (hdrl), so we subtract 4 to the size.
        int bytesToRead = hdrlSize - 4;
        ParsableByteArray hdrlBody = new ParsableByteArray(bytesToRead);
        input.readFully(hdrlBody.getData(), /* offset= */ 0, bytesToRead);
        parseHdrlBody(hdrlBody);
        state = STATE_FINDING_MOVI_HEADER;
        return RESULT_CONTINUE;
      case STATE_FINDING_MOVI_HEADER:
        return findMovi(input);
      case STATE_PROBING_FIRST_VIDEO:
        return probeFirstVideoChunk(input);
      case STATE_FINDING_IDX1_HEADER: {
        long position = input.getPosition();
        long length = input.getLength();
        // A partial header (1-7 bytes before the end) would throw an EOFException that the
        // player retries forever: with the length known, "no room for a box" is the end.
        if ((length != C.LENGTH_UNSET && position + 8 > length)
            || !input.readFully(scratch.getData(), /* offset= */ 0, /* length= */ 8, true)) {
          stats.log("idx1 not found after movi - playing without seeking");
          finishIndex(input, /* idx1= */ null);
          return RESULT_CONTINUE;
        }
        scratch.setPosition(0);
        int boxType = scratch.readLittleEndianInt();
        long boxSize = scratch.readLittleEndianUnsignedInt();
        if (boxType == FOURCC_idx1) {
          state = STATE_READING_IDX1_BODY;
          idx1BodySize = boxSize;
          return RESULT_CONTINUE;
        }
        // Not idx1: skip to the next box, unless that cannot lead to an idx1 - a following RIFF
        // (the first one ended without one), a box running past the end of the file, or a walk
        // through garbage. A size >= 2^31 read as signed used to seek back to this same box
        // forever, one HTTP request per turn.
        long next = position + 8 + boxSize + (boxSize & 1);
        if (boxType == FOURCC_RIFF || ++boxesAfterMovi > MAX_BOXES_AFTER_MOVI
            || (length != C.LENGTH_UNSET && next + 8 > length)) {
          stats.log("idx1 not found after movi (box " + StreamFormatChunk.fourccToString(boxType)
              + " of " + boxSize + " bytes at " + position + ") - playing without seeking");
          finishIndex(input, /* idx1= */ null);
        } else {
          pendingReposition = next;
        }
        return RESULT_CONTINUE;
      }
      case STATE_READING_IDX1_BODY: {
        long position = input.getPosition();
        long length = input.getLength();
        long bytes = Math.min(idx1BodySize, MAX_IDX1_BYTES);
        if (length != C.LENGTH_UNSET && position + bytes > length) {
          // idx1 runs past the end of the file: the file was cut (an incomplete upload or copy).
          // Its complete entries still give seek points for all but the very end.
          confirmTruncated(input, "idx1 truncated");
          bytes = Math.max(0, length - position);
        }
        bytes -= bytes % 16;
        if (bytes < 16) {
          stats.log("idx1 empty or truncated - playing without seeking");
          finishIndex(input, /* idx1= */ null);
          return RESULT_CONTINUE;
        }
        if (bytes < idx1BodySize) {
          stats.log("idx1: using " + bytes + " of its " + idx1BodySize + " bytes");
        }
        ParsableByteArray idx1Body = new ParsableByteArray((int) bytes);
        if (!input.readFully(idx1Body.getData(), 0, (int) bytes, true)) {
          stats.log("idx1 truncated - playing without seeking");
          finishIndex(input, /* idx1= */ null);
          return RESULT_CONTINUE;
        }
        finishIndex(input, idx1Body);
        return RESULT_CONTINUE;
      }
      case STATE_CHECKING_RIFF_TAIL:
        return checkRiffTail(input);
      case STATE_READING_SAMPLES:
        return readMoviChunks(input);
      default:
        throw new AssertionError(); // Should never happen.
    }
  }

  @Override
  public void seek(long position, long timeUs) {
    pendingReposition = C.INDEX_UNSET;
    pendingIdx1 = null;
    resyncStart = C.INDEX_UNSET;
    resyncBytes = 0;
    for (AviTrack track : tracks) {
      track.seek(position, timeUs);
    }
    if (position == 0) {
      if (tracks.length == 0) {
        // Still unprepared.
        state = STATE_SKIPPING_TO_HDRL;
      } else {
        state = STATE_FINDING_MOVI_HEADER;
      }
      return;
    }
    state = STATE_READING_SAMPLES;
  }

  @Override
  public void release() {
    // Nothing to release.
  }

  // Internal methods.

  /**
   * Returns whether a {@link #RESULT_SEEK} is required for the pending reposition. A seek may not
   * be necessary when the desired position (as held by {@link #pendingReposition}) is after the
   * {@link ExtractorInput#getPosition() current position}, but not further than {@link
   * #RELOAD_MINIMUM_SEEK_DISTANCE}.
   */
  private boolean resolvePendingReposition(ExtractorInput input, PositionHolder seekPosition)
      throws IOException {
    boolean needSeek = false;
    if (pendingReposition != C.INDEX_UNSET) {
      long currentPosition = input.getPosition();
      long target = pendingReposition;
      long length = input.getLength();
      if (length != C.LENGTH_UNSET && target > length) {
        // Last line of defence for a box size running past the end of the file: skipping there
        // throws an EOFException (retried forever), seeking there is an HTTP 416. Stop at the
        // end, where each state's own length check ends cleanly.
        target = length;
      }
      if (target < currentPosition || target > currentPosition + RELOAD_MINIMUM_SEEK_DISTANCE) {
        seekPosition.position = target;
        needSeek = true;
      } else {
        // The distance to the target position is short enough that it makes sense to just skip the
        // bytes, instead of doing a seek which might re-create an HTTP connection.
        input.skipFully((int) (target - currentPosition));
      }
    }
    pendingReposition = C.INDEX_UNSET;
    return needSeek;
  }

  private int findMovi(ExtractorInput input) throws IOException {
    if (moviStart != C.INDEX_UNSET && input.getPosition() != moviStart) {
      pendingReposition = moviStart;
      return RESULT_CONTINUE;
    }
    long length = input.getLength();
    if ((length != C.LENGTH_UNSET && input.getPosition() + 12 > length)
        || !input.peekFully(scratch.getData(), /* offset= */ 0, /* length= */ 12, true)) {
      throw ParserException.createForMalformedContainer("movi list not found", null);
    }
    input.resetPeekPosition();
    scratch.setPosition(0);
    int chunkType = scratch.readLittleEndianInt();
    int size = scratch.readLittleEndianInt();
    int listType = scratch.readLittleEndianInt();
    if (chunkType == FOURCC_RIFF) {
      // We are at the start of the file. The movi chunk is in the RIFF chunk, so we skip the
      // header, so as to read the RIFF chunk's body.
      input.skipFully(12);
      return RESULT_CONTINUE;
    }
    if (chunkType != FOURCC_LIST || listType != FOURCC_movi) {
      // The chunk header (8 bytes) plus the whole body.
      pendingReposition = input.getPosition() + (size & 0xffffffffL) + 8 + (size & 1);
      return RESULT_CONTINUE;
    }
    moviStart = input.getPosition();
    // Size includes the list type, but not the LIST or size fields, so we add 8.
    moviEnd = moviStart + (size & 0xffffffffL) + 8;
    if (!seekMapHasBeenOutput) {
      if (videoTrack != null && !videoTrack.isFormatOutput()) {
        state = STATE_PROBING_FIRST_VIDEO;
        pendingReposition = moviStart + 12;
        return RESULT_CONTINUE;
      }
      goToIndex(input);
      return RESULT_CONTINUE;
    }
    // Restart from the top of movi (a seek to position 0).
    pendingReposition = moviStart + 12;
    state = STATE_READING_SAMPLES;
    return RESULT_CONTINUE;
  }

  /**
   * Reads movi forward (from the head of the file) to the first video chunk that carries the VOL
   * (normally the very first one; AviVideoTrack stops the search at the second I-VOP without one).
   */
  private int probeFirstVideoChunk(ExtractorInput input) throws IOException {
    AviVideoTrack video = videoTrack;
    long position = input.getPosition();
    if (video == null || video.isFormatOutput()) {
      goToIndex(input);
      return RESULT_CONTINUE;
    }
    long length = input.getLength();
    long end = length == C.LENGTH_UNSET ? moviEnd : Math.min(moviEnd, length);
    if (position + 12 > end || position - moviStart > PROBE_LIMIT_BYTES) {
      stats.log("no video chunk with a VOL in the first " + (position - moviStart)
          + " bytes of movi");
      return endProbe(input, video);
    }
    if ((position & 1) == 1) {
      input.skipFully(1);
      return RESULT_CONTINUE;
    }
    if (!input.peekFully(scratch.getData(), 0, 12, true)) {
      return endProbe(input, video);
    }
    input.resetPeekPosition();
    scratch.setPosition(0);
    int type = scratch.readLittleEndianInt();
    int size = scratch.readLittleEndianInt();
    if (type == FOURCC_LIST) {
      scratch.setPosition(8);
      int listType = scratch.readLittleEndianInt();
      if (listType == FOURCC_rec_ || listType == FOURCC_movi) {
        input.skipFully(12);
        return RESULT_CONTINUE;
      }
    }
    // Sizes are checked before they are followed: idx1 is not read yet, so there is nothing to
    // resync against and anything odd just ends the probe (readMoviChunks handles the damage).
    long bodyEnd = position + 8 + (size & 0xffffffffL);
    boolean isVideo = video.handlesChunkId(type);
    if (size < 0 || (isVideo && size > 64 * 1024 * 1024) || bodyEnd > moviEnd + 1
        || (length != C.LENGTH_UNSET && bodyEnd > length)
        || (!isVideo && !isPlausibleChunkId(type))) {
      return endProbe(input, video);
    }
    if (isVideo && size > 0) {
      ensureChunkBuffer(size + 8);
      input.readFully(chunkBuffer, 0, size + 8);
      if (video.probeChunk(chunkBuffer, 8, size)) {
        goToIndex(input);
      }
      return RESULT_CONTINUE; // No VOL in this one: on to the next video chunk.
    }
    pendingReposition = bodyEnd + (size & 1);
    return RESULT_CONTINUE;
  }

  private int endProbe(ExtractorInput input, AviVideoTrack video) {
    video.outputFallbackFormat();
    goToIndex(input);
    return RESULT_CONTINUE;
  }

  private void goToIndex(ExtractorInput input) {
    long length = input.getLength();
    boolean indexFlag = aviHeader != null && aviHeader.hasIndex();
    if (!indexFlag || (length != C.LENGTH_UNSET && moviEnd + 8 > length)) {
      stats.log(indexFlag ? "file ends at movi - no idx1, playing without seeking"
          : "no AVIF_HASINDEX - playing without seeking");
      finishIndex(input, /* idx1= */ null);
      return;
    }
    state = STATE_FINDING_IDX1_HEADER;
    boxesAfterMovi = 0;
    pendingReposition = moviEnd;
  }

  /**
   * idx1 has been read ({@code idx1} non-null) or is known to be missing/unusable. Before the seek
   * map goes out, the end of the first RIFF is checked for an OpenDML continuation: once the seek
   * map is out the player may seek straight to a resume point and nothing would look there again.
   */
  private void finishIndex(ExtractorInput input, @Nullable ParsableByteArray idx1) {
    pendingIdx1 = idx1;
    long length = input.getLength();
    // Only files with something after the first RIFF can continue in RIFF AVIX. Most umedia AVIs
    // end with 0.6-2 KB of JUNK there; ffmpeg and VirtualDub write idx1 last in the RIFF, so the
    // check is a 12-byte peek on the connection that just read idx1, not an extra request.
    if (!riffTailChecked && riffEnd != C.INDEX_UNSET && moviEnd != C.INDEX_UNSET
        && riffEnd >= moviEnd && length != C.LENGTH_UNSET && riffEnd + 12 <= length) {
      state = STATE_CHECKING_RIFF_TAIL;
      return;
    }
    completeIndex();
  }

  /** A "RIFF AVIX" right after the first RIFF: the file goes on past where this extractor stops. */
  private int checkRiffTail(ExtractorInput input) throws IOException {
    if (input.getPosition() != riffEnd) {
      pendingReposition = riffEnd;
      return RESULT_CONTINUE;
    }
    input.peekFully(scratch.getData(), 0, 12); // riffEnd + 12 <= length (finishIndex).
    input.resetPeekPosition();
    scratch.setPosition(0);
    int type = scratch.readLittleEndianInt();
    scratch.skipBytes(4);
    int form = scratch.readLittleEndianInt();
    if (type == FOURCC_RIFF && form == FOURCC_AVIX) {
      throw unsupportedOpenDml("RIFF AVIX follows the first RIFF at " + riffEnd);
    }
    riffTailChecked = true;
    completeIndex();
    return RESULT_CONTINUE;
  }

  private void completeIndex() {
    ParsableByteArray idx1 = pendingIdx1;
    pendingIdx1 = null;
    if (idx1 == null) {
      outputUnseekable();
      return;
    }
    parseIdx1Body(idx1);
    state = STATE_READING_SAMPLES;
    pendingReposition = moviStart + 12;
  }

  /**
   * OpenDML files bigger than one RIFF (~1 GB; ffmpeg-muxed rips on umedia) keep the rest of the
   * movie in "RIFF AVIX" lists and index it in indx/ix##, none of which this extractor reads: it
   * would play the first RIFF and report a normal END two thirds into the film, which the player
   * takes as "episode over" and never hands the file to libVLC. A ParserException is fatal to the
   * load policy, so the player falls back to libVLC (which reads OpenDML) before the first frame.
   */
  private ParserException unsupportedOpenDml(String detail) {
    stats.log("OpenDML multi-RIFF file: " + detail + " - not supported here");
    return ParserException.createForUnsupportedContainerFeature(
        "OpenDML multi-RIFF AVI (indx/AVIX) - not supported: " + detail);
  }

  private void outputUnseekable() {
    if (!seekMapHasBeenOutput) {
      extractorOutput.seekMap(new SeekMap.Unseekable(durationUs));
      seekMapHasBeenOutput = true;
    }
    if (videoTrack != null) {
      videoTrack.outputFallbackFormat();
    }
    state = STATE_READING_SAMPLES;
    pendingReposition = moviStart + 12;
  }

  private void parseHdrlBody(ParsableByteArray hrdlBody) throws IOException {
    ListChunk headerList = ListChunk.parseFrom(FOURCC_hdrl, hrdlBody);
    if (headerList.getType() != FOURCC_hdrl) {
      throw ParserException.createForMalformedContainer(
          /* message= */ "Unexpected header list type " + headerList.getType(), /* cause= */ null);
    }
    @Nullable AviMainHeaderChunk aviHeader = headerList.getChild(AviMainHeaderChunk.class);
    if (aviHeader == null) {
      throw ParserException.createForMalformedContainer(
          /* message= */ "AviHeader not found", /* cause= */ null);
    }
    this.aviHeader = aviHeader;
    // OpenDML: a super index that points past the first RIFF means the film goes on in RIFF AVIX
    // lists (see unsupportedOpenDml). Checked before any track is built. Not "LIST odml" / dmlh:
    // nearly every VirtualDub/Nandub rip has those, single-RIFF or not.
    for (AviChunk aviChunk : headerList.children) {
      if (aviChunk.getType() == FOURCC_strl) {
        for (AviChunk child : ((ListChunk) aviChunk).children) {
          if (child instanceof OdmlSuperIndexChunk && riffEnd != C.INDEX_UNSET
              && ((OdmlSuperIndexChunk) child).maxEntryOffset >= riffEnd) {
            OdmlSuperIndexChunk indx = (OdmlSuperIndexChunk) child;
            throw unsupportedOpenDml("super index (" + indx.entriesInUse + " entries) points at "
                + indx.maxEntryOffset + ", past the first RIFF (ends at " + riffEnd + ")");
          }
        }
      }
    }
    // This is usually wrong, so it will be overwritten by video if present
    durationUs = aviHeader.totalFrames * (long) aviHeader.frameDurationUs;
    ArrayList<AviTrack> trackList = new ArrayList<>();
    StringBuilder summary = new StringBuilder();
    int streamId = 0;
    long videoDurationUs = C.TIME_UNSET;
    long maxAudioDurationUs = 0;
    for (AviChunk aviChunk : headerList.children) {
      if (aviChunk.getType() == FOURCC_strl) {
        ListChunk streamList = (ListChunk) aviChunk;
        // Note the streamId needs to increment even if the corresponding `strl` is discarded.
        // See
        // https://docs.microsoft.com/en-us/windows/win32/directshow/avi-riff-file-reference#avi-stream-headers.
        @Nullable AviTrack track = processStreamList(streamList, streamId++, summary);
        if (track != null) {
          trackList.add(track);
          if (track instanceof AviVideoTrack) {
            videoDurationUs = track.durationUs();
          } else {
            maxAudioDurationUs = Math.max(maxAudioDurationUs, track.durationUs());
          }
        }
      }
    }
    tracks = trackList.toArray(new AviTrack[0]);
    streamCount = streamId;
    if (videoDurationUs != C.TIME_UNSET && videoDurationUs > 0) {
      durationUs = videoDurationUs; // Audio stream headers are the ones muxers get wrong.
    } else if (maxAudioDurationUs > 0) {
      durationUs = maxAudioDurationUs;
    }
    stats.log(String.format(Locale.ROOT, "header: %d streams, %.1f s, idx1 %s;%s",
        streamId, durationUs / 1e6, aviHeader.hasIndex() ? "flagged" : "NOT flagged",
        summary));
    extractorOutput.endTracks();
  }

  /** Builds and outputs the {@link SeekMap} from the idx1 chunk. */
  private void parseIdx1Body(ParsableByteArray body) {
    long seekOffset = peekSeekOffset(body);
    int entries = body.bytesLeft() / 16;
    for (AviTrack track : tracks) {
      track.index = new AviIndex();
    }
    while (body.bytesLeft() >= 16) {
      int chunkId = body.readLittleEndianInt();
      int flags = body.readLittleEndianInt();
      long offset = (body.readLittleEndianInt() & 0xffffffffL) + seekOffset;
      int size = body.readLittleEndianInt();
      AviTrack track = getTrack(chunkId);
      if (track == null) {
        // We ignore unknown chunk IDs.
        continue;
      }
      track.index.add(offset, size, (flags & AVIIF_KEYFRAME) == AVIIF_KEYFRAME);
    }
    StringBuilder sb = new StringBuilder();
    for (AviTrack track : tracks) {
      AviIndex idx = track.index;
      idx.commit(/* allKeyframes= */ !(track instanceof AviVideoTrack));
      if (track instanceof AviVideoTrack) {
        sb.append(String.format(Locale.ROOT, " video %d chunks, %d keyframes, max chunk %d B;",
            idx.count(), idx.keyframeCount(), idx.maxChunkSize()));
      } else {
        sb.append(String.format(Locale.ROOT, " audio#%d %d chunks, %d bytes;", track.streamId,
            idx.count(), idx.bytesBefore(idx.count())));
      }
    }
    stats.log(String.format(Locale.ROOT, "idx1: %d entries (%d KB), offsets %s;%s", entries,
        entries * 16 / 1024, seekOffset == 0 ? "absolute" : "movi-relative", sb));
    seekMapHasBeenOutput = true;
    AviTrack seekTrack = getSeekTrack();
    if (seekTrack == null) {
      extractorOutput.seekMap(new SeekMap.Unseekable(durationUs));
    } else {
      extractorOutput.seekMap(new AviSeekMap(durationUs));
    }
  }

  private long peekSeekOffset(ParsableByteArray idx1Body) {
    // The spec states the offset is based on the start of the movi list type fourcc, but it also
    // says some files base the offset on the start of the file. We use a best effort approach to
    // figure out which is the case. See:
    // https://docs.microsoft.com/en-us/previous-versions/windows/desktop/api/Aviriff/ns-aviriff-avioldindex#dwoffset.
    if (idx1Body.bytesLeft() < 16) {
      // There are no full entries in the index, meaning we don't need to apply an offset.
      return 0;
    }
    int startingPosition = idx1Body.getPosition();
    idx1Body.skipBytes(8); // Skip chunkId (4 bytes) and flags (4 bytes).
    long offset = idx1Body.readLittleEndianInt() & 0xffffffffL;

    // moviStart points at the start of the LIST, while the seek offset is based at the start of the
    // movi fourCC, so we add 8 to reconcile the difference.
    long seekOffset = offset > moviStart ? 0L : moviStart + 8;
    idx1Body.setPosition(startingPosition);
    return seekOffset;
  }

  @Nullable
  private AviTrack getTrack(int chunkId) {
    for (AviTrack track : tracks) {
      if (track.handlesChunkId(chunkId)) {
        return track;
      }
    }
    return null;
  }

  @Nullable
  private AviTrack getSeekTrack() {
    if (videoTrack != null && videoTrack.index != null && videoTrack.index.count() > 0) {
      return videoTrack;
    }
    for (AviTrack track : tracks) {
      if (track.index != null && track.index.count() > 0) {
        return track;
      }
    }
    return null;
  }

  private void ensureChunkBuffer(int length) {
    if (chunkBuffer.length < length) {
      chunkBuffer = new byte[Math.max(length, chunkBuffer.length * 3 / 2)];
    }
  }

  private void endOfInput() {
    for (AviTrack track : tracks) {
      track.endOfInput();
    }
  }

  private int readMoviChunks(ExtractorInput input) throws IOException {
    long position = input.getPosition();
    long length = input.getLength();
    // Where movi really ends: where its LIST says, or where the file does if that comes first.
    long end = length == C.LENGTH_UNSET ? moviEnd : Math.min(moviEnd, length);
    if (position + 8 > end) {
      // Also a partial header at a cut: peeking it would throw an EOFException, retried forever.
      return endOfMovi(input, /* truncated= */ end < moviEnd);
    }
    // AVI files are aligned to even bytes and fill gaps with zeros. Not while resynchronising:
    // past a damaged stretch the next real header can sit on an odd offset (unpadded writers).
    if ((position & 1) == 1 && resyncStart == C.INDEX_UNSET) {
      input.skipFully(1);
      return RESULT_CONTINUE;
    }
    if (!input.peekFully(scratch.getData(), /* offset= */ 0, 8, true)) {
      return endOfMovi(input, /* truncated= */ false);
    }
    scratch.setPosition(0);
    int chunkType = scratch.readLittleEndianInt();
    int size = scratch.readLittleEndianInt();
    if (chunkType == FOURCC_LIST && position + 12 <= end) {
      if (!input.peekFully(scratch.getData(), 8, 4, true)) {
        input.resetPeekPosition();
        return endOfMovi(input, /* truncated= */ false);
      }
      scratch.setPosition(8);
      int listType = scratch.readLittleEndianInt();
      if (listType == FOURCC_movi || listType == FOURCC_rec_) {
        input.resetPeekPosition();
        input.skipFully(12); // Descend into the list.
        return RESULT_CONTINUE;
      }
      // Any other LIST is skipped whole, like a chunk.
    }
    input.resetPeekPosition();
    AviTrack track = chunkType == FOURCC_LIST ? null : getTrack(chunkType);
    long bodyEnd = position + 8 + (size & 0xffffffffL);
    // Is this a chunk header at all? Before, only "size fits in movi" was asked, so a damaged
    // header's random size was followed: one garbage header skipped 7-39 minutes of an episode,
    // and each landing spot's garbage chained further, to the end of movi - played to END with
    // no error. The fourcc must be one a movi chunk can have (ffmpeg's avi_sync asks the same).
    boolean bad = size < 0 || bodyEnd > moviEnd + 1
        || (track == null && !isPlausibleChunkId(chunkType));
    if (!bad && track != null) {
      AviIndex idx = track.index;
      int i = idx != null ? idx.find(position) : -1;
      if (i >= 0 && idx.size(i) != size) {
        // The header's size disagrees with this chunk's idx1 entry: use whichever of the two is
        // followed by another chunk header (a flipped size field, or a muxer that writes idx1
        // sizes its own way); neither - the header is damage.
        int indexed = idx.size(i);
        if (!headerFollows(input, position, bodyEnd, end)) {
          long indexedEnd = position + 8 + (indexed & 0xffffffffL);
          if (indexed >= 0 && indexedEnd <= moviEnd + 1
              && headerFollows(input, position, indexedEnd, end)) {
            logSizeMismatch(position, size, indexed, "idx1");
            size = indexed;
            bodyEnd = indexedEnd;
          } else {
            bad = true;
          }
        } else {
          logSizeMismatch(position, size, indexed, "the header");
        }
      } else if (i < 0 && size > Math.max(MAX_UNINDEXED_CHUNK_BYTES,
          4L * track.header.suggestedBufferSize)) {
        bad = true; // Not in idx1 and absurdly big: would swallow that much of the film as a sample.
      }
    }
    if (bad) {
      return resync(input, position, end);
    }
    if (length != C.LENGTH_UNSET && bodyEnd + (track == null ? (size & 1) : 0) > length) {
      // The file is cut inside this chunk. Following it would skip past the end (an EOFException
      // retried forever, or an HTTP 416); reading it would throw the same EOFException.
      return endOfMovi(input, /* truncated= */ true);
    }
    if (track == null) {
      // JUNK, ix## or a stream we do not play: skip it.
      pendingReposition = bodyEnd + (size & 1);
      return RESULT_CONTINUE;
    }
    if (resyncStart != C.INDEX_UNSET) {
      stats.log("movi resynchronised at " + position + " after a damaged stretch of "
          + (position - resyncStart) + " bytes");
      resyncStart = C.INDEX_UNSET;
      resyncBytes = 0;
    }
    // Header and body in one read: if the network fails half way the loader resumes at this
    // chunk's header with our state untouched.
    ensureChunkBuffer(size + 8);
    input.readFully(chunkBuffer, 0, size + 8);
    int chunkIndex = track.resolveChunkIndex(position);
    track.onChunk(chunkBuffer, 8, size, chunkIndex);
    return RESULT_CONTINUE;
  }

  /**
   * Past a header that is not one: with idx1, straight to the next chunk it lists (exact, however
   * long the damaged stretch); without, walk byte by byte to the next plausible header. The walk
   * gives up with an error, not END_OF_INPUT - a normal end would make the player save the
   * episode as watched and start the next one.
   */
  private int resync(ExtractorInput input, long position, long end) throws IOException {
    if (resyncStart == C.INDEX_UNSET) {
      resyncStart = position;
      resyncBytes = 0;
    }
    long next = nextIndexedChunk(position);
    if (next != C.INDEX_UNSET) {
      if (next + 8 > end) {
        return endOfMovi(input, /* truncated= */ end < moviEnd);
      }
      if (position == resyncStart) {
        stats.log("movi corrupt at " + position + " - jumping to the next idx1 chunk at " + next);
      }
      pendingReposition = next;
      return RESULT_CONTINUE;
    }
    if (position == resyncStart) {
      stats.log("movi corrupt at " + position + " - looking for the next chunk header");
    }
    if (++resyncBytes > MAX_RESYNC_BYTES) {
      stats.log("movi corrupt at " + resyncStart + " - no chunk header in the next "
          + MAX_RESYNC_BYTES + " bytes, giving up");
      throw ParserException.createForMalformedContainer(
          "AVI movi corrupt at " + resyncStart, /* cause= */ null);
    }
    input.skipFully(1);
    return RESULT_CONTINUE;
  }

  /** Whether another chunk header (or the end of movi) follows a chunk body ending at bodyEnd. */
  private boolean headerFollows(ExtractorInput input, long position, long bodyEnd, long end)
      throws IOException {
    long next = bodyEnd + ((bodyEnd - position) & 1);
    if (next + 8 > end) {
      return next <= end + 1; // The last chunk of movi (or of the file).
    }
    input.advancePeekPosition((int) (next - position));
    input.peekFully(lookahead, 0, 8);
    input.resetPeekPosition();
    int fourcc = (lookahead[0] & 0xff) | (lookahead[1] & 0xff) << 8 | (lookahead[2] & 0xff) << 16
        | (lookahead[3] & 0xff) << 24;
    return getTrack(fourcc) != null || isPlausibleChunkId(fourcc);
  }

  private void logSizeMismatch(long position, int headerSize, int indexedSize, String used) {
    if (!sizeMismatchLogged) {
      sizeMismatchLogged = true;
      stats.log("chunk at " + position + ": header says " + headerSize + " bytes, idx1 "
          + indexedSize + " - using " + used + " (first such chunk)");
    }
  }

  /** The next chunk idx1 lists (any stream) after {@code position}, or C.INDEX_UNSET. */
  private long nextIndexedChunk(long position) {
    long best = C.INDEX_UNSET;
    for (AviTrack track : tracks) {
      AviIndex idx = track.index;
      if (idx == null || idx.count() == 0) {
        continue;
      }
      int i = idx.ceil(position + 1);
      if (i < idx.count() && (best == C.INDEX_UNSET || idx.offset(i) < best)) {
        best = idx.offset(i);
      }
    }
    return best;
  }

  /**
   * Whether {@code fourcc} can start a chunk inside movi: a stream chunk "##xx" of a stream the
   * header declares, a standard index "ix##", JUNK, LIST, idx1, indx or RIFF (ffmpeg's avi_sync
   * accepts the same set). Anything else read as a header is damage, whatever its size says.
   */
  private boolean isPlausibleChunkId(int fourcc) {
    int b0 = fourcc & 0xff;
    int b1 = (fourcc >> 8) & 0xff;
    int b2 = (fourcc >> 16) & 0xff;
    int b3 = fourcc >>> 24;
    if (isDigit(b0) && isDigit(b1)) {
      return (b0 - '0') * 10 + (b1 - '0') < streamCount && isLetter(b2) && isLetter(b3);
    }
    if (b0 == 'i' && b1 == 'x' && isDigit(b2) && isDigit(b3)) {
      return true;
    }
    return fourcc == FOURCC_JUNK || fourcc == FOURCC_LIST || fourcc == FOURCC_idx1
        || fourcc == FOURCC_indx || fourcc == FOURCC_RIFF;
  }

  private static boolean isDigit(int c) {
    return c >= '0' && c <= '9';
  }

  private static boolean isLetter(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
  }

  /** movi is over: its end, or (truncated) the end of a file that was cut inside it. */
  private int endOfMovi(ExtractorInput input, boolean truncated) throws IOException {
    if (truncated) {
      confirmTruncated(input, "movi truncated");
      stats.log("file truncated at " + input.getLength() + " (movi declared to " + moviEnd
          + ") - ending playback there");
    }
    endOfInput();
    return C.RESULT_END_OF_INPUT;
  }

  /**
   * Called where the input's known length cuts off data the file says is there. A copy that is
   * still being written (a file in UMP_LOCAL_MEDIA_DIR being copied) shows a larger length when
   * it is reopened, so the cut is only believed once the same length has come back from a reopen:
   * the first time this throws a retryable EOFException, the loader reopens at the committed
   * position (with a fresh length) and the state that called this runs its check again.
   */
  private void confirmTruncated(ExtractorInput input, String what) throws IOException {
    long length = input.getLength();
    if (length == truncatedLength) {
      return;
    }
    truncatedLength = length;
    stats.log(what + ": file ends at " + length + " - checking again after a reopen");
    throw new EOFException("AVI " + what + " at " + length);
  }

  @Nullable
  private AviTrack processStreamList(ListChunk streamList, int streamId, StringBuilder summary) {
    AviStreamHeaderChunk aviStreamHeaderChunk = streamList.getChild(AviStreamHeaderChunk.class);
    StreamFormatChunk streamFormatChunk = streamList.getChild(StreamFormatChunk.class);
    if (aviStreamHeaderChunk == null || streamFormatChunk == null) {
      summary.append(" #").append(streamId).append(" no strh/strf;");
      return null;
    }
    StreamNameChunk streamName = streamList.getChild(StreamNameChunk.class);
    @Nullable String label = streamName != null && !streamName.name.isEmpty() ? streamName.name : null;
    int trackType = aviStreamHeaderChunk.getTrackType();
    if (streamFormatChunk.mimeType == null) {
      summary.append(" #").append(streamId).append(trackType == C.TRACK_TYPE_VIDEO
          ? " video fourcc " + StreamFormatChunk.fourccToString(streamFormatChunk.compression)
          : " audio tag 0x" + Integer.toHexString(streamFormatChunk.formatTag))
          .append(" UNSUPPORTED - ignored;");
      return null;
    }
    if (trackType == C.TRACK_TYPE_VIDEO) {
      if (videoTrack != null) {
        summary.append(" #").append(streamId).append(" second video stream ignored;");
        return null;
      }
      TrackOutput trackOutput = extractorOutput.track(streamId, C.TRACK_TYPE_VIDEO);
      AviVideoTrack track = new AviVideoTrack(streamId, aviStreamHeaderChunk, streamFormatChunk,
          label, trackOutput, stats);
      track.outputFormatFromHeader(); // No-op for MPEG-4: its format waits for the VOL.
      videoTrack = track;
      summary.append(String.format(Locale.ROOT, " #%d video %s %dx%d %d frames%s;", streamId,
          StreamFormatChunk.fourccToString(streamFormatChunk.compression), streamFormatChunk.width,
          streamFormatChunk.height, aviStreamHeaderChunk.length,
          label != null ? " \"" + label + "\"" : ""));
      return track;
    } else if (trackType == C.TRACK_TYPE_AUDIO) {
      TrackOutput trackOutput = extractorOutput.track(streamId, C.TRACK_TYPE_AUDIO);
      AviAudioTrack track = new AviAudioTrack(streamId, aviStreamHeaderChunk, streamFormatChunk,
          label, trackOutput, stats);
      summary.append(' ').append(track.describe()).append(';');
      return track;
    } else {
      // We don't currently support tracks other than video and audio.
      return null;
    }
  }

  // Internal classes.

  private final class AviSeekMap implements SeekMap {

    private final long durationUs;

    public AviSeekMap(long durationUs) {
      this.durationUs = durationUs;
    }

    @Override
    public boolean isSeekable() {
      return true;
    }

    @Override
    public long getDurationUs() {
      return durationUs;
    }

    @Override
    public SeekPoints getSeekPoints(long timeUs) {
      AviVideoTrack video = videoTrack;
      if (video != null && video.index != null && video.index.count() > 0) {
        AviIndex idx = video.index;
        int frame = Math.min(video.frameAt(timeUs), idx.count() - 1);
        int keyframe = idx.keyframeAtOrBefore(frame);
        SeekPoint first = keyframeSeekPoint(video, keyframe);
        if (keyframe == frame) {
          return new SeekPoints(first);
        }
        int next = idx.keyframeAfter(keyframe);
        return next >= 0 ? new SeekPoints(first, keyframeSeekPoint(video, next))
            : new SeekPoints(first);
      }
      for (AviTrack track : tracks) {
        if (track instanceof AviAudioTrack && track.index != null && track.index.count() > 0) {
          AviAudioTrack audio = (AviAudioTrack) track;
          long position = audio.positionForTime(timeUs);
          int chunk = Math.max(0, track.index.find(position));
          return new SeekPoints(new SeekPoint(audio.chunkTimeUs(chunk), position));
        }
      }
      return new SeekPoints(new SeekPoint(0, moviStart + 12));
    }

    /**
     * The keyframe's time, and a file position early enough for every audio stream: muxers
     * interleave audio ahead of video (VirtualDub preloads ~0.5 s), so audio for the keyframe's
     * time usually sits BEFORE the keyframe chunk. Starting at the keyframe would leave the first
     * half second after every seek silent while video waits for the audio clock.
     */
    private SeekPoint keyframeSeekPoint(AviVideoTrack video, int keyframe) {
      long timeUs = video.chunkTimeUs(keyframe);
      long position = video.index.offset(keyframe);
      for (AviTrack track : tracks) {
        if (track instanceof AviAudioTrack) {
          long audioPosition = ((AviAudioTrack) track).positionForTime(timeUs);
          if (audioPosition >= 0 && audioPosition < position
              && position - audioPosition < MAX_AUDIO_PREROLL_BYTES) {
            position = audioPosition;
          }
        }
      }
      return new SeekPoint(timeUs, position);
    }
  }
}
