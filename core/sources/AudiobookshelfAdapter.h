#pragma once
// Source adapter for Audiobookshelf (audiobookshelf.org) — the user's self-hosted audiobook server.
// Audiobooks project as "series" cards and their audio files as the episode/track list, exactly like the
// Subsonic album projection. Read live over the documented Audiobookshelf REST API; disabled (no calls)
// unless a base URL + API token are configured.
//
// API (GET, JSON; auth as the header "Authorization: Bearer <token>" on every request):
//   {base}/api/libraries                       -> { libraries: [ { id, name, mediaType } ] }  (use mediaType=="book")
//   {base}/api/libraries/{libId}/items         -> { results: [ { id, media:{ metadata:{ title, authorName }, coverPath } } ] }
//   {base}/api/items/{id}                       -> { media:{ audioFiles:[ { index, ino, metadata:{ filename } } ] } }
//   {base}/api/items/{id}/file/{ino}?token=...  -> binary audio (self-contained URL: token in the query)
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class AudiobookshelfAdapter : public ISourceAdapter {
public:
    AudiobookshelfAdapter(IHttpClient &http, std::string baseUrl, std::string token);

    std::string  id() const override { return "audiobookshelf"; }
    AdapterKind  kind() const override { return AdapterKind::Audio; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false}; }
    int          priority() const override { return 31; }
    bool         enabled() const override { return !base_.empty() && !token_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    Result<std::vector<SearchResult>> listTitles(int limit = 60);   // audiobooks for the catalog row

    struct Track { int number = 0; std::string id; std::string title; };
    Result<std::vector<Track>> tracks(const std::string &itemRef);

    std::string streamUrl(const std::string &itemId, const std::string &ino) const;
    std::string coverUrl(const std::string &itemId) const;

private:
    IHttpClient &http_;
    std::string  base_;     // normalized, no trailing slash
    std::string  token_;

    Result<std::string> apiGet(const std::string &pathAndQuery);   // GET {base}{path} + Bearer auth
};

} // namespace ump
