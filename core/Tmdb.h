#pragma once
// TMDB metadata enrichment (themoviedb.org). A thin, read-only client that turns a (title, year)
// pair into poster/backdrop artwork + a synopsis, so the catalog can show a real poster for a title
// our other sources carry without one (a bare local file, a Torrent magnet, a sparse Jellyfin item).
// It is NOT a source adapter — it never produces a stream; it only enriches what other adapters
// already found. If no API key is configured the client is disabled and every call degrades to
// SourceError::Unsupported (no network), exactly like JellyfinAdapter when it has no key.
//
// API (GET, JSON), with the v3 api_key query param and an Accept: application/json header:
//   https://api.themoviedb.org/3/search/movie?api_key=KEY&query=URLENCODED[&year=YYYY]
//   https://api.themoviedb.org/3/search/tv?api_key=KEY&query=URLENCODED[&first_air_date_year=YYYY]
// We read results[0] and build the full image URLs off TMDB's CDN:
//   https://image.tmdb.org/t/p/w500{poster_path}   (poster)
//   https://image.tmdb.org/t/p/w780{backdrop_path} (backdrop)
// No match (empty results) is a SUCCESS with an empty TmdbArt (any()==false), not an error — a title
// simply isn't in TMDB, which the caller treats the same as "no extra art available".
//
// RELAY MODE (2026-09-23). api.themoviedb.org is https-only for the gateway (no TLS in its client)
// and was blocked on this network for months, so the gateway reaches TMDB through the user's own
// relay on the VPS instead: plain HTTP, `<relay>/tmdb/3/<path>` forwarded to api.themoviedb.org with
// the key ADDED BY THE RELAY. Construct with apiBase=`<relay>/tmdb/3` and keylessBase=true: the client
// is then enabled without a key and never sends api_key= (a client-sent key would override the
// relay's). Image URLs stay CANONICAL (https://image.tmdb.org/t/p/...) in either mode — they are an
// identity (the gateway's image-cache key), and the gateway decides per fetch which host serves them.
#include "ports/IHttpClient.h"
#include "ports/Result.h"

#include <string>
#include <vector>
#include <utility>

namespace ump {

// Artwork + synopsis for one title. `any()` tells the caller whether the lookup actually found
// something worth applying (an empty TmdbArt is the "no match" result, still a successful Result).
struct TmdbArt {
    std::string posterUrl;     // full https URL on TMDB's image CDN, or "" when none
    std::string backdropUrl;   // full https URL on TMDB's image CDN, or "" when none
    std::string overview;      // plain-text synopsis as TMDB returns it, or "" when none
    int         tmdbId = 0;    // TMDB's own id for the matched title, or 0 when no match

    bool any() const { return tmdbId != 0 || !posterUrl.empty() || !backdropUrl.empty() || !overview.empty(); }
};

class Tmdb {
public:
    // apiKey is a TMDB v3 API key; empty disables the client (enabled()==false). apiBase overrides the
    // API root (default https://api.themoviedb.org/3) — for a self-hosted proxy or a test mock.
    // keylessBase=true says apiBase injects the key itself (the TMDB relay, see the header comment):
    // the client is enabled with an empty apiKey and no api_key= is ever appended.
    Tmdb(IHttpClient &http, std::string apiKey, std::string apiBase = "", bool keylessBase = false);

    bool enabled() const { return !apiKey_.empty() || keyless_; }
    bool viaRelay() const { return keyless_; }

    // Look up artwork/synopsis for a title. `year <= 0` omits the year filter (TMDB matches on the
    // title alone). `isTv` switches the endpoint (search/tv vs search/movie) and the year param
    // (first_air_date_year vs year). A title that isn't in TMDB yields an empty TmdbArt (any()==false)
    // on a SUCCESS Result; transport/HTTP failures and a disabled client return a SourceError.
    Result<TmdbArt> art(const std::string &title, int year, bool isTv) const;

    // Artwork/synopsis by EXACT IMDb tconst via /find?external_source=imdb_id — no fuzzy title/year
    // guessing, so it can't bind the wrong poster to a localized title. Prefer this whenever a tconst
    // is known. Empty TmdbArt (any()==false) on no match, same success contract as art().
    Result<TmdbArt> byImdb(const std::string &tconst, bool isTv) const;

    // Rich details for ONE title by exact IMDb tconst (#8/#19): tagline, top-billed cast, director(s),
    // runtime, and the US content certification — fetched in one round-trip after the /find via
    // append_to_response. Empty TmdbDetails (any()==false) on no match, same success contract as art().
    struct TmdbDetails {
        int tmdbId = 0;
        std::string tagline;
        std::string overview;
        std::string certification;        // US content rating, e.g. "PG-13" / "TV-MA" (for the age gate)
        int runtimeMin = 0;               // movie runtime, or a TV episode's typical runtime; 0 when unknown
        std::vector<std::string> cast;    // top-billed actor names (capped)
        std::vector<std::string> directors;
        bool any() const {
            return tmdbId != 0 || !tagline.empty() || !overview.empty() || !certification.empty()
                || runtimeMin > 0 || !cast.empty() || !directors.empty();
        }
    };
    Result<TmdbDetails> details(const std::string &tconst, bool isTv) const;

    // Every country's content rating for ONE title by exact IMDb tconst — the kids list's age source
    // (server/AgeRatings.h picks one). /find, then /movie/{id}/release_dates or /tv/{id}/content_ratings:
    // two light calls, none of details()'s credits. tmdbId==0 = TMDB has no such title (a 200 with empty
    // buckets — cacheable); byCountry empty with tmdbId set = TMDB knows it but nobody rated it.
    struct Certifications {
        int tmdbId = 0;
        bool tv = false;
        std::vector<std::pair<std::string, std::string>> byCountry;   // (ISO 3166-1, rating), TMDB's order
    };
    Result<Certifications> certifications(const std::string &tconst, bool isTv) const;

    // Recommendation features for ONE title by exact IMDb tconst (server/RecMetaStore.h):
    // TMDB id, media type, franchise collection id, original language, genres, keyword ids,
    // director/creator person ids, top-billed cast person ids, plus TMDB's collaborative
    // `recommendations` and content `similar` tmdbId lists. Two calls: /find, then /{movie|tv}/{id}
    // with append_to_response=credits,keywords,recommendations,similar.
    // tmdbId == 0 = TMDB has no such title (200 with empty /find buckets — cacheable).
    struct RecFeatures {
        int tmdbId = 0;
        bool tv = false;
        int collectionId = 0;
        std::string originalLanguage;
        std::vector<std::string> genres;
        std::vector<int> keywords;
        std::vector<int> directors;
        std::vector<int> cast;
        std::vector<int> recommendations;
        std::vector<int> similar;
        bool any() const { return tmdbId != 0; }
    };
    Result<RecFeatures> recFeatures(const std::string &tconst, bool isTv) const;

    // Next-episode air info for a TV series (search/tv -> /tv/{id}.next_episode_to_air). Empty when the
    // show isn't found or has no scheduled next episode (ended / unknown). For the "upcoming" calendar.
    struct NextAir {
        std::string airDate;   // "YYYY-MM-DD", or "" when none
        std::string name;      // episode name
        int season = 0;
        int episode = 0;
        bool any() const { return !airDate.empty(); }
    };
    Result<NextAir> nextAir(const std::string &title, int year) const;

    // Per-episode preview stills for ONE season: GET /tv/{id}/season/{n} → each
    // episode's still_path, so a series can show a unique image per episode instead
    // of repeating the show poster. Empty (any()==false) on no match / not found,
    // same success contract as the other calls.
    struct SeasonStills {
        std::vector<std::pair<int, std::string>> stills;   // (episode_number, full https still URL)
        bool any() const { return !stills.empty(); }
    };
    Result<SeasonStills> seasonStills(int tmdbId, int seasonNumber) const;

    // ---- localized per-episode metadata (RU names + stills) for the gateway's episode store ----
    // One episode as TMDB describes it. `name` is "" when TMDB has no real localized name (see
    // isPlaceholderEpisodeName) and `still` is "" when it has no frame; `still` is the CANONICAL
    // https://image.tmdb.org/t/p/w300<path> URL whichever host will actually serve it.
    struct EpisodeInfo {
        int n = 0;
        std::string name;
        std::string still;
        std::string overview;
    };
    struct SeasonMeta {
        int season = 0;
        std::vector<EpisodeInfo> episodes;
        bool any() const { return !episodes.empty(); }
    };
    // The series header plus any appended seasons. tmdbId==0 == TMDB does not know that id (a 404 with
    // TMDB's own JSON error body — a bare/HTML 404 from the route in front of TMDB is an error, see apiGet).
    struct SeriesMeta {
        int tmdbId = 0;
        std::string status;              // "Returning Series" / "Ended" / "Canceled" / "In Production"…
        int numberOfSeasons = 0;
        std::vector<SeasonMeta> seasons; // only the seasons asked for AND present in the answer
    };

    // IMDb tconst -> TMDB TV id via /find (tv_results ONLY — unlike byImdb there is no movie-bucket
    // fallback: a film's id would fetch some unrelated show's seasons). 0 = TMDB definitively has no
    // series for that tconst (a SUCCESS, cacheable) — only ever from a 200 with empty tv_results;
    // transport/HTTP failures, ANY 404 included, are errors (transient).
    Result<int> tvIdByImdb(const std::string &tconst) const;

    // GET /tv/{id}/season/{n}?language=... — one season with localized names. A 404 (TMDB has no such
    // season — TMDB's JSON error body; a bare 404 is an error) is an empty SUCCESS, like seasonStills.
    Result<SeasonMeta> seasonMeta(int tmdbId, int seasonNumber, const std::string &language = "ru-RU") const;

    // GET /tv/{id}?language=...[&append_to_response=season/a,season/b,...] — the header (status,
    // number_of_seasons) and, in the SAME request, up to 20 seasons (TMDB's append_to_response cap;
    // extra entries are ignored). Seasons TMDB does not have are simply absent from the answer.
    Result<SeriesMeta> seriesMeta(int tmdbId, const std::vector<int> &seasons,
                                  const std::string &language = "ru-RU") const;

    // TMDB fills an untranslated episode name with a numbered stub ("Эпизод 5", "Episode 5") — that
    // is not a name, and overlaying it would replace umedia's label with something no better. True
    // for those stubs (and a bare number / empty string), so callers can treat them as "no name".
    static bool isPlaceholderEpisodeName(const std::string &name);

private:
    IHttpClient &http_;
    std::string  apiKey_;
    std::string  base_;   // API root (no trailing slash)
    bool         keyless_ = false;   // the base adds the key itself (relay mode)

    // GET base + pathAndQuery (+ api_key when this client holds one) with Accept: application/json.
    Result<std::string> apiGet(const std::string &pathAndQuery) const;
};

} // namespace ump
