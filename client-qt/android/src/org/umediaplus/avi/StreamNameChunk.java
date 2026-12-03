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
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/StreamNameChunk.java),
 * Apache-2.0. Modified for UmediaPlus: package moved; the name is cut at the first NUL (the chunk
 * is a zero-terminated, often zero-padded string) and decoded as UTF-8 only when it is valid UTF-8,
 * else as Windows-1251 - the Russian rips this app plays were muxed on Windows with ANSI tags
 * (one release carries cp1251 INFO tags that break strict UTF-8 readers).
 */
package org.umediaplus.avi;

import androidx.media3.common.util.ParsableByteArray;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;

/** Parses and contains the name from the STRN chunk. */
/* package */ final class StreamNameChunk implements AviChunk {

  public static StreamNameChunk parseFrom(ParsableByteArray body) {
    int length = body.bytesLeft();
    byte[] bytes = new byte[length];
    body.readBytes(bytes, 0, length);
    int end = 0;
    while (end < length && bytes[end] != 0) {
      end++;
    }
    return new StreamNameChunk(decode(bytes, end).trim());
  }

  static String decode(byte[] bytes, int length) {
    try {
      return StandardCharsets.UTF_8
          .newDecoder()
          .onMalformedInput(CodingErrorAction.REPORT)
          .onUnmappableCharacter(CodingErrorAction.REPORT)
          .decode(ByteBuffer.wrap(bytes, 0, length))
          .toString();
    } catch (CharacterCodingException e) {
      try {
        return new String(bytes, 0, length, Charset.forName("windows-1251"));
      } catch (RuntimeException unsupported) {
        return new String(bytes, 0, length, StandardCharsets.ISO_8859_1);
      }
    }
  }

  public final String name;

  private StreamNameChunk(String name) {
    this.name = name;
  }

  @Override
  public int getType() {
    return UmpAviExtractor.FOURCC_strn;
  }
}
