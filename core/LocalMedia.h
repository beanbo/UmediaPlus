#pragma once
// Local media-folder helpers — PURE (no Qt, no nlohmann, no filesystem I/O) so they unit-test cleanly.
// The server walks the directory and feeds relative paths in here; this parses display title/year from
// names and classifies the set into movies and TV series (Season folders + SxxExx / NxNN filename tags).
#include <string>
#include <vector>

namespace ump {

struct LocalName {
    std::string title;
    int year = 0;
};
// "The Matrix (1999)" / "The.Matrix.1999.1080p" / "2001 A Space Odyssey (1968)" -> {title, year}.
// Uses the LAST 1900-2099 year token (the release year usually trails a year that is part of the title).
LocalName parseLocalName(const std::string &base);

// Case-insensitive video-extension check. `ext` may or may not include the leading dot.
bool isVideoExt(const std::string &ext);

// The path of `full` below `root` with forward slashes ("Фильмы/X (2008)/X.mkv"), or "" when `full` is not
// strictly below `root`. String work on purpose: MinGW's std::filesystem::relative fails on every UNC root
// (\\host\share\…), so the network HDD scanned as empty (2026-10-24). Pass the root string the directory
// iterator was given — it builds each entry as root + separator + name, so a byte prefix is exact.
std::string relUnderRoot(const std::string &root, const std::string &full);

struct EpisodeTag {
    bool matched = false;
    int season = 0;
    int episode = 0;
};
// Detect SxxExx / SxEy / NxNN inside a filename. season/episode are the parsed numbers when matched.
EpisodeTag parseEpisodeTag(const std::string &filename);

// "Season 3" / "season 03" / "Сезон 3" -> 3 ; "Specials"/"Спецвыпуски" -> 0 ; not-a-season-folder -> -1.
int seasonFromFolder(const std::string &dirname);

struct LocalMovie {
    std::string relpath;   // relative to the media root, forward-slash separators
    std::string title;
    int year = 0;
};
struct LocalEpisode {
    int season = 1;
    int episode = 1;
    std::string relpath;
};
struct LocalSeries {
    std::string folder;                  // relative dir the show lives in ("" when at the root)
    std::string title;
    int year = 0;
    std::vector<LocalEpisode> episodes;  // sorted by (season, episode)
};
struct LocalScan {
    std::vector<LocalMovie> movies;
    std::vector<LocalSeries> series;
};

// Pure classification of relative video paths (forward-slash separators) into movies + series. A file is
// a series episode when it carries an SxxExx/NxNN tag OR lives under a "Season N" folder; everything else
// is a standalone movie. Episodes with no numeric tag get sequential numbers in name order per season.
LocalScan groupLocalMedia(std::vector<std::string> relpaths);

struct SeasonGaps {
    int season = 0;                 // season index as it appears in the LocalSeries (1..N)
    std::vector<int> missing;       // episode numbers in 1..max(present) that have no file (ascending)
};
// Per season, the episode numbers absent between 1 and the highest present episode (e.g. files E01,E03 ->
// season reports missing {2}). Seasons with no gaps are omitted; the result is empty for a complete show.
std::vector<SeasonGaps> missingEpisodes(const LocalSeries &series);

} // namespace ump
