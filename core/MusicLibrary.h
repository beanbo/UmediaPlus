#pragma once
// Local music-library helpers — PURE (no Qt, no nlohmann, no filesystem I/O) so they unit-test cleanly,
// exactly like LocalMedia. The server walks the music folder and feeds relative paths (forward-slash
// separators) in here; this classifies audio files and groups them into albums by their parent folder,
// parsing a track number off each filename and a trailing (YYYY) off the folder name (like parseLocalName).
#include <string>
#include <vector>

namespace ump {

// Case-insensitive audio-extension check. `ext` may or may not include the leading dot.
bool isAudioExt(const std::string &ext);

struct TrackName {
    int trackNo = 0;
    std::string title;
};
// "03 - Song" / "03. Song" / "03 Song" / "A1 Song" -> {3, "Song"} (best effort; trackNo 0 if none).
// A leading vinyl-side letter (A/B/C/D) before the digits is ignored; the leading number and its
// separators are stripped and the remaining separators (. _ -) are tidied to single spaces.
TrackName parseTrackName(const std::string &base);

struct MusicTrack {
    std::string relpath;   // relative to the media root, forward-slash separators
    std::string title;
    int trackNo = 0;
};
struct MusicAlbum {
    std::string folder;                  // relative dir the album lives in ("" when at the root)
    std::string album;                   // folder basename, trailing (YYYY) stripped
    std::string artist;                  // "" (unknown — pure helpers don't read tags)
    int year = 0;
    std::vector<MusicTrack> tracks;      // sorted: numbered tracks (by trackNo) first, then the rest by name
};

// Pure grouping of relative audio paths (forward-slash separators) into albums by PARENT FOLDER. The
// album title is the folder's basename with a trailing (YYYY) parsed off into `year` (like parseLocalName);
// artist is left empty. Files at the root collapse into one album with folder "" / album "Музыка".
std::vector<MusicAlbum> groupMusic(std::vector<std::string> relpaths);

} // namespace ump
