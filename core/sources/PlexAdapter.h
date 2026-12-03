#pragma once
// Source adapter for Plex Media Server (plex.tv) — the user's own server, read live over its documented
// JSON API (Accept: application/json). Movies/shows from the user's libraries become playable cards that
// stream straight from their server over the LAN. Disabled (no calls) unless a base URL + token are set;
// every call otherwise degrades to empty/NotFound, like the Jellyfin/TorrServer adapters.
//
// API (GET, JSON via Accept header; auth via X-Plex-Token header, and as a query param on media URLs):
//   {base}/library/sections                          -> Directory[] (each library: key, type)
//   {base}/library/sections/{key}/all                -> Metadata[] (movies / shows)
//   {base}/library/metadata/{ratingKey}              -> Metadata[0].Media[0].Part[0].key (a movie's file)
//   {base}/library/metadata/{ratingKey}/allLeaves    -> every episode of a show (parentIndex/index)
// Stream (direct, self-contained): {base}{Part.key}?X-Plex-Token=TOKEN
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class PlexAdapter : public ISourceAdapter {
public:
    PlexAdapter(IHttpClient &http, std::string baseUrl, std::string token);

    std::string  id() const override { return "plex"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false}; }
    int          priority() const override { return 26; }   // just after jellyfin(25)
    bool         enabled() const override { return !base_.empty() && !token_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // Whole library (movies + shows) for the catalog row. Bounded.
    Result<std::vector<SearchResult>> listTitles(int limit = 60);

    struct Episode { int season = 0; int number = 0; std::string ratingKey; std::string partKey; std::string title; };
    Result<std::vector<Episode>> episodes(const std::string &showRef);

    std::string streamUrlFromPart(const std::string &partKey) const;   // {base}{partKey}?X-Plex-Token=…
    std::string posterUrl(const std::string &thumb) const;             // {base}{thumb}?X-Plex-Token=…

private:
    IHttpClient &http_;
    std::string  base_;    // normalized, no trailing slash
    std::string  token_;

    Result<std::string> apiGet(const std::string &pathAndQuery);   // GET {base}{path} with auth + json
    Result<std::string> partKeyOf(const std::string &ratingKey);   // a movie's direct-play file key
};

} // namespace ump
