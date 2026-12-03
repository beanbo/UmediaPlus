#pragma once
// Podcast RSS feed parsing (PURE — no Qt, no I/O, no network). Given the raw bytes of a podcast RSS
// 2.0 / iTunes feed, we extract the channel metadata and the list of episodes so the gateway can show
// a podcast and play its episodes. This module owns NO transport: a caller fetches the XML (over an
// IHttpClient elsewhere) and hands the body string straight to parsePodcastFeed().
//
// The parser is a small, dependency-free tag scanner in the same CDATA-aware spirit as UmediaXml.cpp:
// it tolerates <![CDATA[…]]> payloads, decodes the common HTML entities (&amp; &lt; &quot; …) in human
// text, and never throws — a malformed or empty feed simply yields an empty Podcast. We deliberately
// do NOT depend on UmediaXml; the helpers here are local and self-contained.
//
// Recognised shape (RSS 2.0 + the iTunes podcast namespace):
//   <channel>
//     <title>, <description>
//     image  : <itunes:image href="..."/>   OR   <image><url>...</url></image>
//     <item>
//       <title>
//       audioUrl : <enclosure url="..." .../>
//       <pubDate>
//       duration : <itunes:duration>  ("HH:MM:SS" | "MM:SS" | plain seconds) -> durationSec
//     </item>…
//   </channel>
#include <string>
#include <vector>

namespace ump {

// One playable episode of a podcast.
struct PodcastEpisode {
    std::string title;       // human title, entity-decoded
    std::string audioUrl;    // <enclosure url="..."> — the media URL the player fetches
    std::string date;        // raw <pubDate> string (RFC-822), left as-is for the caller to format
    int         durationSec = 0;   // parsed from <itunes:duration>; 0 when absent/unparseable
};

// A podcast channel plus its episodes, as parsed from one feed.
struct Podcast {
    std::string title;         // channel <title>, entity-decoded
    std::string description;   // channel <description>, entity-decoded
    std::string imageUrl;      // itunes:image href, else <image><url>
    std::vector<PodcastEpisode> episodes;
};

// Parse a podcast RSS feed. Pure and total: any input (including empty or garbage) returns a valid
// Podcast — fields are simply left empty / episodes empty when nothing matches. Never throws.
Podcast parsePodcastFeed(const std::string &xml);

} // namespace ump
