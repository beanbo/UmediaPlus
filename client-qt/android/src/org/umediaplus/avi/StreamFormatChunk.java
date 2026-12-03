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
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/StreamFormatChunk.java),
 * Apache-2.0. Modified for UmediaPlus: package moved to org.umediaplus.avi; keeps the raw
 * BITMAPINFOHEADER / WAVEFORMATEX fields the adapted extractor needs for timing and telemetry
 * (fourcc, nBlockAlign, nAvgBytesPerSec, the extra bytes); adds WAVE_FORMAT_MPEG (MP1/MP2) and the
 * XVID/DIVX fourcc spellings seen in the wild; unknown tags keep their numeric value instead of
 * being dropped silently; no android.* / Log dependencies.
 */
package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.C;
import androidx.media3.common.MimeTypes;
import androidx.media3.common.util.ParsableByteArray;

/** Holds the format information contained in an STRF chunk. */
/* package */ final class StreamFormatChunk implements AviChunk {

  @Nullable
  public static AviChunk parseFrom(int trackType, ParsableByteArray body) {
    if (trackType == C.TRACK_TYPE_VIDEO) {
      return parseBitmapInfoHeader(body);
    } else if (trackType == C.TRACK_TYPE_AUDIO) {
      return parseWaveFormatEx(body);
    } else {
      return null;
    }
  }

  public final @C.TrackType int trackType;
  /** Sample MIME type, or null when the codec is not supported. */
  @Nullable public final String mimeType;

  // Video (BITMAPINFOHEADER).
  public final int width;
  public final int height;
  public final int compression;

  // Audio (WAVEFORMATEX).
  public final int formatTag;
  public final int channelCount;
  public final int sampleRate;
  public final int averageBytesPerSecond;
  public final int blockAlign;
  public final int bitsPerSample;

  /** Bytes after the fixed structure (BITMAPINFOHEADER extra / WAVEFORMATEX cbSize bytes). */
  public final byte[] extraData;

  private StreamFormatChunk(
      @C.TrackType int trackType,
      @Nullable String mimeType,
      int width,
      int height,
      int compression,
      int formatTag,
      int channelCount,
      int sampleRate,
      int averageBytesPerSecond,
      int blockAlign,
      int bitsPerSample,
      byte[] extraData) {
    this.trackType = trackType;
    this.mimeType = mimeType;
    this.width = width;
    this.height = height;
    this.compression = compression;
    this.formatTag = formatTag;
    this.channelCount = channelCount;
    this.sampleRate = sampleRate;
    this.averageBytesPerSecond = averageBytesPerSecond;
    this.blockAlign = blockAlign;
    this.bitsPerSample = bitsPerSample;
    this.extraData = extraData;
  }

  @Override
  public int getType() {
    return UmpAviExtractor.FOURCC_strf;
  }

  @Nullable
  private static AviChunk parseBitmapInfoHeader(ParsableByteArray body) {
    if (body.bytesLeft() < 20) {
      return null;
    }
    int biSize = body.readLittleEndianInt();
    int width = body.readLittleEndianInt();
    int height = body.readLittleEndianInt();
    body.skipBytes(4); // biPlanes (2 bytes), biBitCount (2 bytes).
    int compression = body.readLittleEndianInt();
    byte[] extra = new byte[0];
    // biSize covers the 40-byte header plus any codec-private bytes that follow it.
    int extraLength = Math.min(biSize - 40, body.bytesLeft() - 20);
    if (biSize > 40 && extraLength > 0) {
      body.skipBytes(20); // biSizeImage .. biClrImportant.
      extra = new byte[extraLength];
      body.readBytes(extra, 0, extraLength);
    }
    return new StreamFormatChunk(
        C.TRACK_TYPE_VIDEO,
        getMimeTypeFromCompression(compression),
        width,
        Math.abs(height),
        compression,
        0, 0, 0, 0, 0, 0,
        extra);
  }

  // Syntax defined by the WAVEFORMATEX structure. See
  // https://docs.microsoft.com/en-us/previous-versions/dd757713(v=vs.85).
  @Nullable
  private static AviChunk parseWaveFormatEx(ParsableByteArray body) {
    if (body.bytesLeft() < 14) {
      return null;
    }
    int formatTag = body.readLittleEndianUnsignedShort();
    int channelCount = body.readLittleEndianUnsignedShort();
    int samplesPerSecond = body.readLittleEndianInt();
    int averageBytesPerSecond = body.readLittleEndianInt();
    int blockAlign = body.readLittleEndianUnsignedShort();
    int bitsPerSample = body.bytesLeft() >= 2 ? body.readLittleEndianUnsignedShort() : 0;
    int cbSize = body.bytesLeft() >= 2 ? body.readLittleEndianUnsignedShort() : 0;
    byte[] extra = new byte[Math.max(0, Math.min(cbSize, body.bytesLeft()))];
    if (extra.length > 0) {
      body.readBytes(extra, 0, extra.length);
    }
    return new StreamFormatChunk(
        C.TRACK_TYPE_AUDIO,
        getMimeTypeFromTag(formatTag),
        0, 0, 0,
        formatTag,
        channelCount,
        samplesPerSecond,
        averageBytesPerSecond,
        blockAlign,
        bitsPerSample,
        extra);
  }

  @Nullable
  private static String getMimeTypeFromTag(int tag) {
    switch (tag) {
      case 0x1: // WAVE_FORMAT_PCM
        return MimeTypes.AUDIO_RAW;
      case 0x50: // WAVE_FORMAT_MPEG (layer 1/2; the real layer is read from the frame headers)
        return MimeTypes.AUDIO_MPEG_L2;
      case 0x55: // WAVE_FORMAT_MPEGLAYER3
        return MimeTypes.AUDIO_MPEG;
      case 0xff: // WAVE_FORMAT_AAC
      case 0x1610: // WAVE_FORMAT_MPEG_HEAAC
      case 0x706d: // "mp" (FAAD/AAC in some muxers)
        return MimeTypes.AUDIO_AAC;
      case 0x2000: // WAVE_FORMAT_DVM - AC3
        return MimeTypes.AUDIO_AC3;
      case 0x2001: // WAVE_FORMAT_DTS2
        return MimeTypes.AUDIO_DTS;
      default:
        return null;
    }
  }

  @Nullable
  private static String getMimeTypeFromCompression(int compression) {
    switch (compression) {
      case 0x3234504d: // MP42
        return MimeTypes.VIDEO_MP42;
      case 0x3334504d: // MP43
        return MimeTypes.VIDEO_MP43;
      case 0x34363248: // H264
      case 0x34363268: // h264
      case 0x34363258: // X264
      case 0x34363278: // x264
      case 0x31637661: // avc1
      case 0x31435641: // AVC1
        return MimeTypes.VIDEO_H264;
      case 0x44495633: // 3VID
      case 0x78766964: // divx
      case 0x58564944: // DIVX
      case 0x30355844: // DX50
      case 0x30357864: // dx50
      case 0x34504d46: // FMP4
      case 0x34706d66: // fmp4
      case 0x64697678: // xvid
      case 0x44495658: // XVID
      case 0x64495658: // XVId
      case 0x44697678: // xviD
      case 0x5634504d: // MP4V
      case 0x7634706d: // mp4v
      case 0x3447504d: // MPG4
      case 0x4d345352: // RMP4
        return MimeTypes.VIDEO_MP4V;
      case 0x47504a4d: // MJPG
      case 0x67706a6d: // mjpg
        return MimeTypes.VIDEO_MJPEG;
      default:
        return null;
    }
  }

  /** The fourcc as text, for logs. */
  static String fourccToString(int fourcc) {
    StringBuilder sb = new StringBuilder(4);
    for (int i = 0; i < 4; i++) {
      int c = (fourcc >> (8 * i)) & 0xff;
      sb.append(c >= 0x20 && c < 0x7f ? (char) c : '?');
    }
    return sb.toString();
  }
}
