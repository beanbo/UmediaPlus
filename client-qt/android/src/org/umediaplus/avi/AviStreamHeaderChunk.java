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
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/AviStreamHeaderChunk.java),
 * Apache-2.0. Modified for UmediaPlus: package moved to org.umediaplus.avi; keeps fccHandler (for
 * the telemetry line); exact rational time conversion helpers (no android.* dependencies, so the
 * extractor also runs in a plain-JVM test); the Log call dropped.
 */
package org.umediaplus.avi;

import androidx.media3.common.C;
import androidx.media3.common.util.ParsableByteArray;

/** Parses and holds information from the AVISTREAMHEADER structure. */
/* package */ final class AviStreamHeaderChunk implements AviChunk {

  public static AviStreamHeaderChunk parseFrom(ParsableByteArray body) {
    int streamType = body.readLittleEndianInt();
    int handler = body.readLittleEndianInt();
    body.skipBytes(8); // dwFlags (4 bytes), wPriority (2 bytes), wLanguage (2 bytes).
    int initialFrames = body.readLittleEndianInt();
    int scale = body.readLittleEndianInt();
    int rate = body.readLittleEndianInt();
    body.skipBytes(4); // dwStart (4 bytes).
    int length = body.readLittleEndianInt();
    int suggestedBufferSize = body.readLittleEndianInt();
    body.skipBytes(4); // dwQuality (4 bytes).
    int sampleSize = body.readLittleEndianInt();
    return new AviStreamHeaderChunk(
        streamType, handler, initialFrames, scale, rate, length, suggestedBufferSize, sampleSize);
  }

  public final int streamType;
  public final int handler;
  public final int initialFrames;
  public final int scale;
  public final int rate;
  public final int length;
  public final int suggestedBufferSize;
  public final int sampleSize;

  private AviStreamHeaderChunk(
      int streamType,
      int handler,
      int initialFrames,
      int scale,
      int rate,
      int length,
      int suggestedBufferSize,
      int sampleSize) {
    this.streamType = streamType;
    this.handler = handler;
    this.initialFrames = initialFrames;
    this.scale = scale;
    this.rate = rate;
    this.length = length;
    this.suggestedBufferSize = suggestedBufferSize;
    this.sampleSize = sampleSize;
  }

  @Override
  public int getType() {
    return UmpAviExtractor.FOURCC_strh;
  }

  public @C.TrackType int getTrackType() {
    switch (streamType) {
      case UmpAviExtractor.FOURCC_auds:
        return C.TRACK_TYPE_AUDIO;
      case UmpAviExtractor.FOURCC_vids:
        return C.TRACK_TYPE_VIDEO;
      case UmpAviExtractor.FOURCC_txts:
        return C.TRACK_TYPE_TEXT;
      default:
        return C.TRACK_TYPE_UNKNOWN;
    }
  }

  public float getFrameRate() {
    return scale == 0 ? 0f : rate / (float) scale;
  }

  public long getDurationUs() {
    return unitsToUs(length);
  }

  /**
   * Converts a count of stream units (frames for video; blocks of {@link #sampleSize} bytes, or
   * chunks when sampleSize is 0, for audio) to microseconds: units * dwScale / dwRate seconds.
   * Integer-exact for every value an AVI can hold (units < 2^32, scale < 2^31, 10^6 < 2^20 would
   * overflow a long in the worst case, so the product is split).
   */
  public long unitsToUs(long units) {
    if (rate <= 0 || scale <= 0) {
      return 0;
    }
    return mulDiv(units, (long) scale * C.MICROS_PER_SECOND, rate);
  }

  /** a * b / c without overflow for the ranges AVI uses (falls back to double when needed). */
  static long mulDiv(long a, long b, long c) {
    if (a == 0) {
      return 0;
    }
    if (Math.abs(a) < (Long.MAX_VALUE / Math.abs(b))) {
      return a * b / c;
    }
    long q = a / c;
    long r = a % c;
    if (Math.abs(q) < Long.MAX_VALUE / Math.abs(b) && Math.abs(r) < Long.MAX_VALUE / Math.abs(b)) {
      return q * b + r * b / c;
    }
    return (long) ((double) a * (double) b / (double) c);
  }
}
