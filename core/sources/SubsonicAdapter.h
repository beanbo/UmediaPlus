#pragma once
// Source adapter for Subsonic / OpenSubsonic music servers (Navidrome, Airsonic, Gonic, …) — the
// user's own networked music library (the local UMP_MUSIC_DIR source only covers files on this PC).
// Albums project as "series" cards and tracks as the episode list, exactly like the local-music
// projection. Read live over the documented Subsonic REST API; disabled (no calls) unless a base URL +
// credentials are configured.
//
// API (GET, JSON via f=json; auth as ?u=USER&p=PASS&v=1.16.1&c=umediaplus&f=json on every request):
//   {base}/rest/getAlbumList2.view?type=alphabeticalByName&size=N   -> subsonic-response.albumList2.album[]
//   {base}/rest/search3.view?query=Q&albumCount=N&songCount=0       -> subsonic-response.searchResult3.album[]
//   {base}/rest/getAlbum.view?id=ALBUMID                            -> subsonic-response.album.song[]
//   {base}/rest/stream.view?id=SONGID                               -> binary audio (self-contained URL)
//   {base}/rest/getCoverArt.view?id=COVERID                         -> cover image
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>

namespace ump {

class SubsonicAdapter : public ISourceAdapter {
public:
    SubsonicAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass);

    std::string  id() const override { return "subsonic"; }
    AdapterKind  kind() const override { return AdapterKind::Audio; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false}; }
    int          priority() const override { return 30; }
    bool         enabled() const override { return !base_.empty() && !user_.empty() && !pass_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    Result<std::vector<SearchResult>> listTitles(int limit = 60);   // albums for the catalog row

    struct Track { int number = 0; std::string id; std::string title; };
    Result<std::vector<Track>> tracks(const std::string &albumRef);

    std::string streamUrl(const std::string &songId) const;
    std::string coverUrl(const std::string &coverId) const;

private:
    IHttpClient &http_;
    std::string  base_;    // normalized, no trailing slash
    std::string  user_;
    std::string  pass_;

    std::string authQuery() const;                                // ?u=&p=&v=&c=&f=json
    Result<std::string> apiGet(const std::string &methodAndExtra); // GET {base}/rest/{method} + auth
};

} // namespace ump
