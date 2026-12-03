#pragma once
// Source adapter for Jellyfin / Emby — the user's own self-hosted media server. We read
// its LIVE library over the documented REST API (no scraping, no baked-in content) and expose each
// movie/series as a playable title, streaming straight from the user's server over the LAN. If the
// server is unreachable or no API key is configured the adapter is disabled and every call degrades to
// empty/NotFound, exactly like TorrServerAdapter.
//
// API (GET, JSON):
//   {base}/Items?Recursive=true&IncludeItemTypes=Movie,Series[&SearchTerm=Q]&Fields=Overview,Genres,ProviderIds
//   {base}/Shows/{seriesId}/Episodes?Fields=Overview        -> episode items (IndexNumber/ParentIndexNumber)
// Stream (direct, self-contained URL the player fetches):
//   {base}/Videos/{itemId}/stream?static=true&api_key=KEY
// Auth: API calls send the key in the "X-Emby-Token" header; the stream/poster URLs carry it as the
// api_key query param (the player/poster-proxy can't add custom headers).
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class JellyfinAdapter : public ISourceAdapter {
public:
    // baseUrl e.g. "http://127.0.0.1:8096" (trailing slash optional); apiKey is a Jellyfin/Emby API key.
    // sourceId/idPrefix let a SECOND instance front a different catalog source over the identical API:
    // Emby implements the Jellyfin/Emby REST API verbatim, so an Emby instance is just this adapter with
    // id "emby" and the "emby_" id-prefix. Defaults leave the original Jellyfin behavior untouched.
    JellyfinAdapter(IHttpClient &http, std::string baseUrl, std::string apiKey,
                    std::string sourceId = "jellyfin", std::string idPrefix = "jelly_");

    std::string  id() const override { return sourceId_; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false}; }
    int          priority() const override { return 25; }   // after umedia(10) & torr(20), before demo(100)
    bool         enabled() const override { return !base_.empty() && !apiKey_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // Whole library as catalog candidates (movies + series) for the gateway's catalog row. Bounded.
    Result<std::vector<SearchResult>> listTitles(int limit = 60);

    // Episodes of a series (ParentIndexNumber = season, IndexNumber = episode), for the catalog tree.
    struct Episode { int season = 0; int number = 0; std::string id; std::string title; std::string overview; };
    Result<std::vector<Episode>> episodes(const std::string &seriesRef);

    // The direct-stream URL for a Jellyfin item id (self-contained, carries the api_key). Public so the
    // catalog projection can pre-build a movie's playable URL without a second round-trip.
    std::string streamUrl(const std::string &itemId) const;
    std::string posterUrl(const std::string &itemId) const;

private:
    IHttpClient &http_;
    std::string  base_;          // normalized, no trailing slash
    std::string  apiKey_;
    std::string  sourceId_;      // id() value, e.g. "jellyfin" or "emby"
    std::string  prefix_;        // movie id-prefix, e.g. "jelly_" or "emby_"
    std::string  seriesPrefix_;  // series id-prefix, prefix_ + "series_"

    std::string bareId(const std::string &ref) const;             // strip our id-prefix back to the server id
    Result<std::string> apiGet(const std::string &pathAndQuery);   // GET {base}{path} with auth header
    // Best-effort: fetch the item's MediaStreams and fill the offer's audio tracks + external subtitle
    // URLs. Failures are swallowed (enrichment, never fatal to the offer).
    void fillTracks(MediaOffer &offer, const std::string &itemId);
};

} // namespace ump
