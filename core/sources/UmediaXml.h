#pragma once
// Parser + field extractors for the Umedia XML format (docs/13-umedia-adapter-spec.md).
//
// Umedia serves a flat list of <channel> nodes (CDATA-wrapped fields) at every tree level:
//   <channel>
//     <title><![CDATA[…]]></title>
//     <logo><![CDATA[…]]></logo>
//     <description><![CDATA[<table>…rich HTML with metadata spans…</table>]]></description>
//     <playlist_url><![CDATA[…]]></playlist_url>   <!-- browse deeper -->
//     <stream_url><![CDATA[…]]></stream_url>       <!-- playable leaf -->
//     <search_on>search</search_on>
//   </channel>
// A node is *browsable* (playlist_url) or *playable* (stream_url). The tree is recursive:
// category → film/serial → (season) → episode → stream.
//
// We hand-roll a CDATA/comment-aware scanner instead of pulling in pugixml: the format is trivially
// flat, but the description field embeds arbitrary HTML inside CDATA (which trips naive XML walkers)
// and tv.xml comments out whole <channel> blocks — both handled explicitly here. Qt-free.
#include <optional>
#include <string>
#include <vector>

namespace ump::umedia {

struct Channel {
    std::string title;         // cleaned: HTML tags stripped, whitespace collapsed
    std::string logo;          // poster URL as given (may be empty)
    std::string description;   // raw HTML (CDATA inner)
    std::string playlistUrl;   // browse-deeper ref (raw, un-normalized)
    std::string streamUrl;     // playable URL (raw)
    bool hasSearch = false;    // <search_on> present -> this category accepts a search query

    bool isPlayable()  const { return !streamUrl.empty(); }
    bool isBrowsable() const { return !playlistUrl.empty(); }
};

// Parse a full Umedia XML document into its <channel> nodes. Skips commented-out (<!-- … -->)
// channels and tolerates the leading <playlist_name>/<items> wrapper. Never throws.
std::vector<Channel> parseChannels(const std::string &xml);

// Cheap completeness signal, independent of (and complementary to) parseChannels' per-<channel>
// scan. Every real Umedia response (tv.xml's Content-Length body, serials.php/search.php's chunked
// bodies alike) is a single <items>…</items> document; a connection dropped mid-transfer, a proxy
// that cuts a large response short, or a PHP script that dies partway through emitting the list all
// produce a body that stops before the closing </items> tag arrives. parseChannels' linear scan
// can't tell that apart from "the category genuinely has exactly this many channels" — it just stops
// at the last well-formed block it found. This check gives fetchChannels() a way to catch that class
// of truncation and surface it as SourceError::Parse instead of silently returning a partial list
// (see UmediaAdapter::fetchChannels). Trailing whitespace after the tag is tolerated; the check does
// not require a specific XML declaration since some endpoints omit it (docs/13).
bool isCompleteDocument(const std::string &xml);
bool isBrowserVerificationPage(const std::string &body);

// --- description-HTML metadata (Umedia self-describes; no TMDB needed for MVP) ---------------
struct Meta {
    std::optional<std::string> title;      // <span id="filmTitle">
    std::optional<std::string> origTitle;  // original-language line under the title
    std::optional<std::string> country;    // <span id="filmCountry">
    std::optional<int>         year;       // <span id="filmYear">
    std::optional<int>         runtimeMin; // <span id="filmTimeMin">
    std::optional<std::string> genresCsv;  // <span id="filmGenre">
    std::optional<std::string> director;   // <span id="filmDirector">
    std::optional<std::string> overview;   // trailing synopsis paragraph, HTML stripped
};

// Pull the structured spans out of a channel <description>. Missing fields stay nullopt.
Meta extractMeta(const std::string &descriptionHtml);

// First image URL referenced by an HTML blob (mirrors v1 DescriptionImageExtractor): <img src>,
// data-src, or a bare https://….(jpg|png|webp). Empty if none.
std::string firstImageUrl(const std::string &html);

// Strip HTML tags + collapse whitespace (used for titles and overview text).
std::string stripHtml(const std::string &s);

// URL normalization (docs/13): drop a trailing "#.XML", prefix a relative ref with the Umedia base.
// `forceHttp` rewrites https://umedia.click → http://umedia.click so the no-TLS cpp-httplib client
// (which has no OpenSSL here) can fetch it — plain HTTP returns 200 directly for this host.
std::string normalizeUrl(const std::string &url, bool forceHttp = true);
// A public Umedia series catalogue entry suitable for a TV client or its independent cache.
// Returns an HTTPS listing; media URLs, arbitrary hosts and additional query data are excluded.
std::string seriesListingRef(const std::string &ref);

} // namespace ump::umedia
