#pragma once
// Tiny extended-M3U (#EXTM3U) playlist parser for IPTV channel lists (I14). Pure + dependency-free, so
// it's unit-tested directly. Parses the ubiquitous legal IPTV format the user may already have a URL for:
//
//   #EXTM3U
//   #EXTINF:-1 tvg-id="cnn" tvg-logo="http://logo/cnn.png" group-title="News",CNN International
//   http://provider/live/cnn.ts
//
// Each #EXTINF line carries optional attributes (tvg-logo, group-title, tvg-id) and a display name after
// the comma; the immediately-following non-comment line is the stream URL. Lines we don't understand are
// skipped rather than fatal — real-world playlists are messy.
#include <string>
#include <vector>

namespace ump {

struct M3uEntry {
    std::string name;    // display title (text after the EXTINF comma)
    std::string url;     // stream URL (the line after EXTINF)
    std::string logo;    // tvg-logo, or "" when absent
    std::string group;   // group-title, or "" when absent
    std::string id;      // tvg-id, or "" when absent
};

// Parse extended-M3U text into channel entries. Returns empty for non-M3U / empty input (never throws).
std::vector<M3uEntry> parseM3u(const std::string &text);

} // namespace ump
