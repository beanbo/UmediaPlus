#pragma once
// Trakt.tv sync client (legal public API, https://trakt.tv/). We push playback progress ("scrobble")
// and read the user's movie watchlist over Trakt's documented OAuth REST API — no scraping, no baked-in
// content. The client is constructor-injected with an IHttpClient (docs/12 transport port) so unit tests
// drive it with a fake. If no Trakt application client-id or user access-token is configured the client
// is disabled and every call degrades to SourceError::Unsupported (no network touched), exactly like
// JellyfinAdapter when its API key is empty.
//
// API (Trakt v2, JSON):
//   POST {base}/scrobble/{start|pause|stop}   body {"movie":{"ids":{"imdb":ID}},"progress":PCT}
//   GET  {base}/sync/watchlist/movies         -> [ {"movie":{"title","year","ids":{"imdb",...}}}, … ]
// Auth headers on every call:
//   Content-Type: application/json
//   trakt-api-version: 2
//   trakt-api-key: <clientId>
//   Authorization: Bearer <accessToken>
#include "../ports/IHttpClient.h"
#include "../ports/Result.h"

#include <string>
#include <vector>

namespace ump {

class TraktClient {
public:
    // clientId is the Trakt application's client-id (the "trakt-api-key"); accessToken is the user's
    // OAuth bearer token. Both empty -> the client is disabled. apiBase overrides the API root
    // (default https://api.trakt.tv) — for a proxy or test mock.
    TraktClient(IHttpClient &http, std::string clientId, std::string accessToken, std::string apiBase = "");

    // Enabled only when BOTH the client-id and the access-token are non-empty (a scrobble/sync call
    // needs both an app key and an authenticated user). Public methods short-circuit to
    // SourceError::Unsupported when this returns false.
    bool enabled() const { return !clientId_.empty() && !accessToken_.empty(); }

    // Report playback progress for a movie identified by its IMDb id (e.g. "tt0133093"). progressPct is
    // the percent watched (0..100, as Trakt expects). action is one of "start" | "pause" | "stop"; it is
    // sent verbatim as the path segment, so an unknown action just hits an unknown route and maps like
    // any other non-2xx. Any 2xx (Trakt answers 201 Created on a fresh scrobble) -> true.
    Result<bool> scrobble(const std::string &imdbId, double progressPct, const std::string &action) const;

    // One movie on the user's watchlist.
    struct WatchlistItem {
        std::string imdbId;
        std::string title;
        int         year = 0;
    };

    // The user's movie watchlist (GET /sync/watchlist/movies). Each element's "movie" object yields the
    // title, year and ids.imdb. Entries missing an imdb id are still returned (imdbId left empty) so the
    // caller can decide; a missing/garbage body degrades to an empty vector, never a throw.
    Result<std::vector<WatchlistItem>> watchlistMovies() const;

private:
    IHttpClient &http_;
    std::string  clientId_;
    std::string  accessToken_;
    std::string  base_;   // API root (no trailing slash)

    // The auth headers common to every Trakt call (see file header). Built per-call so the access-token
    // is never cached anywhere but the member.
    HttpHeaders authHeaders() const;
};

} // namespace ump
