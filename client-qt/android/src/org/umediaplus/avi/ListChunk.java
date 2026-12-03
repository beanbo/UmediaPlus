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
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/ListChunk.java), Apache-2.0.
 * Modified for UmediaPlus: package moved; ImmutableList replaced by an unmodifiable ArrayList; odd
 * chunk sizes are padded to an even boundary as RIFF requires (strn names of odd length otherwise
 * desynchronise the rest of the strl list).
 */
package org.umediaplus.avi;

import androidx.annotation.Nullable;
import androidx.media3.common.C;
import androidx.media3.common.util.ParsableByteArray;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Represents an AVI LIST. */
/* package */ final class ListChunk implements AviChunk {

  public static ListChunk parseFrom(int listType, ParsableByteArray body) {
    ArrayList<AviChunk> builder = new ArrayList<>();
    int listBodyEndPosition = body.limit();
    @C.TrackType int currentTrackType = C.TRACK_TYPE_NONE;
    while (body.bytesLeft() > 8) {
      int type = body.readLittleEndianInt();
      int size = body.readLittleEndianInt();
      if (size < 0 || size > body.bytesLeft()) {
        break; // Truncated or corrupt header list: keep what was parsed so far.
      }
      int innerBoxBodyEndPosition = body.getPosition() + size;
      body.setLimit(innerBoxBodyEndPosition);
      @Nullable AviChunk aviChunk;
      if (type == UmpAviExtractor.FOURCC_LIST) {
        int innerListType = body.readLittleEndianInt();
        aviChunk = parseFrom(innerListType, body);
      } else {
        aviChunk = createBox(type, currentTrackType, body);
      }
      if (aviChunk != null) {
        if (aviChunk.getType() == UmpAviExtractor.FOURCC_strh) {
          currentTrackType = ((AviStreamHeaderChunk) aviChunk).getTrackType();
        }
        builder.add(aviChunk);
      }
      body.setLimit(listBodyEndPosition);
      body.setPosition(Math.min(listBodyEndPosition, innerBoxBodyEndPosition + (size & 1)));
    }
    return new ListChunk(listType, Collections.unmodifiableList(builder));
  }

  public final List<AviChunk> children;
  private final int type;

  private ListChunk(int type, List<AviChunk> children) {
    this.type = type;
    this.children = children;
  }

  @Override
  public int getType() {
    return type;
  }

  @Nullable
  @SuppressWarnings("unchecked")
  public <T extends AviChunk> T getChild(Class<T> c) {
    for (AviChunk aviChunk : children) {
      if (aviChunk.getClass() == c) {
        return (T) aviChunk;
      }
    }
    return null;
  }

  @Nullable
  private static AviChunk createBox(
      int chunkType, @C.TrackType int trackType, ParsableByteArray body) {
    switch (chunkType) {
      case UmpAviExtractor.FOURCC_avih:
        return AviMainHeaderChunk.parseFrom(body);
      case UmpAviExtractor.FOURCC_strh:
        return AviStreamHeaderChunk.parseFrom(body);
      case UmpAviExtractor.FOURCC_strf:
        return StreamFormatChunk.parseFrom(trackType, body);
      case UmpAviExtractor.FOURCC_strn:
        return StreamNameChunk.parseFrom(body);
      case UmpAviExtractor.FOURCC_indx:
        return OdmlSuperIndexChunk.parseFrom(body);
      default:
        return null;
    }
  }
}
