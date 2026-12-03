#pragma once
// Source Adapter SDK (docs/12-source-adapter-sdk.md).
//
// The single contract that makes the system extensible: an adapter searches, returns offers,
// and resolves a fresh playable URL. It knows nothing about the UI, the DB, or other adapters.
// Real sources (Umedia, …) and the bundled DemoAdapter implement ISourceAdapter. Qt-free so
// core/ links into the Qt client, the headless server, and unit tests alike.
#include "Result.h"
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ump {

enum class AdapterKind { Video, Audio, Both };

struct Capabilities {
    bool search      = false;   // can search by free text
    bool byImdbId    = false;   // can resolve by imdb id
    bool byTitleYear = false;   // can resolve by title + year
    bool seasons     = false;   // exposes a season/episode tree
    bool dubs        = false;   // exposes more than one dub
};

struct SearchHints {
    std::optional<int>  year;
    std::optional<bool> isTv;
    std::optional<int>  season;
    std::optional<int>  episode;
};

// A candidate from a source — fed to the catalog and (later) the IdentityMatcher.
struct SearchResult {
    std::string rawTitle;                  // title as the source presents it (may carry tags)
    std::string sourceRef;                 // source-internal ref to recurse/resolve (e.g. playlist_url/cat_id)
    bool isPlayable = false;               // sourceRef points straight at a stream (leaf)
    bool isBrowsable = false;              // sourceRef points at a sub-tree to expand
    std::optional<int> year;
    std::optional<std::string> imdbId;
    std::optional<std::string> posterUrl;
    // Self-described metadata when the source carries it (Umedia description HTML). Lets the
    // catalog show real titles/years/genres without an external metadata provider.
    std::optional<std::string> origTitle;  // original-language title
    std::optional<std::string> country;
    std::optional<std::string> genresCsv;  // comma-separated genres, source language
    std::optional<int> runtimeMin;
    std::optional<std::string> overview;   // plain-text synopsis (HTML stripped)
};

struct AudioTrack {
    std::string id;
    std::string lang;                      // 'ru','en'
    std::string studio;                    // 'LostFilm','оригинал'
    bool external = false;                 // dub comes from a DIFFERENT adapter (scenario 3)
    std::optional<int> trackIndex;         // index of an embedded track (scenario 1)
    std::optional<std::string> audioUrl;   // for external: a separate audio URL (scenario 3)
};

// What is playable for a canonical (id, season, episode). Per docs/06/07 late-binding invariant
// the offer stores *metadata to resolve a URL*, not a long-lived URL. `streamRef` is the source's
// own pointer (e.g. a direct file URL or a node ref) which resolveStream() turns into a fresh URL.
struct MediaOffer {
    std::string id;                        // adapter:canonical:s:e:quality
    std::string adapterId;
    std::string canonicalId;               // canonical/source title id (string: TMDB id or umedia ref)
    std::optional<int> season, episode;
    std::string quality;                   // '1080p','auto'
    std::string container;                 // 'hls','mp4','mkv'
    std::vector<AudioTrack> audio;         // embedded (+ external for audio adapters)
    std::vector<std::string> subtitleUrls;
    std::map<std::string, std::string> headers; // UA/Referer for the CDN
    std::optional<std::string> sourceRef;  // node ref this offer was discovered from
    std::string streamRef;                 // what resolveStream() consumes to produce a fresh URL
};

// The freshly-resolved, playable stream. Carries an expiry so callers re-resolve on/near expiry.
struct ResolvedStream {
    std::string url;
    std::map<std::string, std::string> headers;
    std::optional<long long> expiresAtMs;  // epoch ms; nullopt = no known expiry
    // A YouTube music video (docs/24 «Клип»): its 720p/1080p are picture-only files, and the sound is
    // this separate track for the player to play along. Empty = `url` carries its own sound.
    std::string audioUrl;
    // …and the same video as ONE file with sound (lower quality, 360p) for a player that cannot add a track.
    std::string fallbackUrl;
    // A YouTube video's other pictures (docs/25 «4K»): YouTube has H.264 only up to 1080p, and 1440p/2160p in
    // VP9 and AV1 alone, which only some players decode in hardware. `url` stays the H.264 picture every
    // client plays; /api/streams hands a client one of these instead when it says it decodes it (&vcaps=).
    struct VideoVariant {
        std::string url;
        std::string codec;      // "avc1" | "vp9" | "av01"
        int height = 0;
        int fps = 0;
        double tbrKbps = 0;
    };
    std::vector<VideoVariant> videoVariants;
    std::string audioLang;      // the language of audioUrl's sound ("ru", "en-US"…), "" = not given
};

class ISourceAdapter {
public:
    virtual ~ISourceAdapter() = default;

    virtual std::string  id() const = 0;          // 'umedia','demo','dub_lostfilm'
    virtual AdapterKind  kind() const = 0;
    virtual Capabilities capabilities() const = 0;

    // Lower runs first in the fallback order (videoEnabledByPriority). Default mid-priority.
    virtual int  priority() const { return 100; }
    virtual bool enabled() const { return true; }

    // Find candidates by free text (for the catalog and the IdentityMatcher).
    virtual Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) = 0;

    // What is playable for a canonical id (optionally a specific episode).
    virtual Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) = 0;

    // Late binding: produce a fresh URL for an offer (called at play / on expiry / on error).
    virtual Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) = 0;
};

} // namespace ump
