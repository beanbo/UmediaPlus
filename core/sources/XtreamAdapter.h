#pragma once
// Source adapter for Xtream Codes IPTV panels — the documented player_api.php JSON API used by the
// user's own paid IPTV subscription. Projects the panel's VOD movies + series into the catalog
// (movies = directly-playable cards, series = an episode tree the title page walks); streams come
// straight from the panel over a deterministic URL. Disabled (no calls) unless a base URL + username
// + password are configured, exactly like the other personal-server adapters.
//
// NOTE: Live-TV channels are intentionally NOT projected — they are not IMDb titles, so they do not
// fit the IMDB-first catalog (a future "ТВ-каналы" row could surface them separately).
//
// API (GET, JSON):
//   {base}/player_api.php?username=U&password=P&action=get_vod_streams
//        -> [{stream_id, name, container_extension, year?, rating?, stream_icon?, genre?}]
//   {base}/player_api.php?...&action=get_series
//        -> [{series_id, name, year?, cover?, genre?, plot?}]
//   {base}/player_api.php?...&action=get_series_info&series_id=N
//        -> {episodes:{"1":[{id, episode_num, title, container_extension, ...}], "2":[...]}}
// Deterministic stream URLs (no extra round-trip needed for VOD — the ext is carried in the id):
//   {base}/movie/U/P/<stream_id>.<ext>      (VOD movie)
//   {base}/series/U/P/<episode_id>.<ext>    (series episode)
#include "../ports/IHttpClient.h"
#include "../ports/SourceAdapter.h"

#include <string>
#include <vector>

namespace ump {

class XtreamAdapter : public ISourceAdapter {
public:
    XtreamAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass);

    std::string  id() const override { return "xtream"; }
    AdapterKind  kind() const override { return AdapterKind::Video; }
    Capabilities capabilities() const override { return {.search = true, .byImdbId = false, .byTitleYear = false, .seasons = true, .dubs = false}; }
    int          priority() const override { return 22; }   // after umedia(10)/torr(20), before jellyfin(25)
    bool         enabled() const override { return !base_.empty() && !user_.empty() && !pass_.empty(); }

    Result<std::vector<SearchResult>>
        search(const std::string &query, const SearchHints &hints) override;
    Result<std::vector<MediaOffer>>
        getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) override;
    Result<ResolvedStream>
        resolveStream(const MediaOffer &offer) override;

    // VOD movies + series as catalog candidates for the gateway's projection. Bounded by `limit`.
    Result<std::vector<SearchResult>> listTitles(int limit = 60);

    // Episodes of a series (season = the episodes-map key, number = episode_num), for the catalog tree.
    struct Episode { int season = 0; int number = 0; std::string id; std::string title; std::string ext; };
    Result<std::vector<Episode>> episodes(const std::string &seriesRef);

    // Live-TV channels (I14) — surfaced in a separate "ТВ-каналы" row, NOT as IMDb catalog titles (they
    // have no tconst and never enter the canonical merge). Each carries a directly-playable stream URL.
    struct Channel { std::string id; std::string name; std::string logo; std::string group; std::string url; };
    Result<std::vector<Channel>> listChannels(int limit = 300);
    std::string liveUrl(const std::string &streamId) const;   // {base}/live/U/P/<id>.ts

private:
    IHttpClient &http_;
    std::string  base_;    // normalized, no trailing slash
    std::string  user_;
    std::string  pass_;

    Result<std::string> apiGet(const std::string &action, const std::string &extra = {});
    std::string movieUrl(const std::string &streamId, const std::string &ext) const;
    std::string seriesEpisodeUrl(const std::string &episodeId, const std::string &ext) const;
};

} // namespace ump
