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
 * (libraries/extractor/src/main/java/androidx/media3/extractor/avi/AviChunk.java), Apache-2.0.
 * Modified for UmediaPlus: package moved to org.umediaplus.avi. See package-info.java.
 */
package org.umediaplus.avi;

/** A chunk, as defined in the AVI spec. */
/* package */ interface AviChunk {

  /** Returns the chunk type fourcc. */
  int getType();
}
