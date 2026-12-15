#include "Tmdb.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <cstring>

namespace ump {
namespace {

using json = nlohmann::json;

constexpr const char *kApiBase   = "https://api.themoviedb.org/3";
constexpr const char *kImageBase = "https://image.tmdb.org/t/p";

// Percent-encode everything that isn't an unreserved char, so a query like "Amélie & Co." survives
// as a single safe query-string value. Same routine as JellyfinAdapter's urlEncode.
std::string urlEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0x0F]; }
    }
    return out;
}

std::string strField(const json &o, const char *k) {
    return (o.is_object() && o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
}

} // namespace

Tmdb::Tmdb(IHttpClient &http, std::string apiKey, std::string apiBase, bool keylessBase)
    : http_(http), apiKey_(std::move(apiKey)), base_(apiBase.empty() ? kApiBase : std::move(apiBase)),
      // Keyless only makes sense for a base that adds the key itself — never for TMDB proper (an
      // empty apiBase would otherwise turn on a client that can only collect 401s).
      keyless_(keylessBase && base_ != kApiBase) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

Result<std::string> Tmdb::apiGet(const std::string &pathAndQuery) const {
    if (!enabled()) return SourceError::Unsupported;
    HttpHeaders h{{"Accept", "application/json"}};
    // The key is appended HERE, once, and only when this client holds one. Through the relay it must
    // be absent: the relay adds its own, and a client-sent api_key would take precedence over it.
    std::string url = base_ + pathAndQuery;
    if (apiKey_.find('.') != std::string::npos) h["Authorization"] = "Bearer " + apiKey_;
    else if (!apiKey_.empty())
        url += std::string(pathAndQuery.find('?') == std::string::npos ? "?" : "&") + "api_key=" + urlEncode(apiKey_);
    auto resp = http_.get(url, h);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) {
        // "No such thing" ONLY when TMDB itself says so: its 404s carry a JSON error body,
        // {"success":false,"status_code":34,"status_message":"The resource you requested could not
        // be found."}. A bare or HTML 404 comes from whatever stands in front of TMDB — the relay's
        // nginx answers a wrong/rotated token or a disabled site exactly that way (measured
        // 2026-09-23: /<bad token>/tmdb/3/find/… -> 404 text/html, empty body) — and says nothing
        // about TMDB. Read as NotFound, one .env typo made the episode store cache every series as
        // "not on TMDB" for 30 days (callers turn NotFound into a definitive empty answer). Blocked:
        // the route refused us, which every caller treats as a failure to retry, never as data.
        const json j = json::parse(resp->body, nullptr, /*allow_exceptions=*/false);
        const bool fromTmdb = j.is_object() && j.contains("status_code") && j["status_code"].is_number_integer()
                           && (j["status_code"].get<int>() == 34
                               || (j.contains("success") && j["success"].is_boolean() && !j["success"].get<bool>()));
        return fromTmdb ? SourceError::NotFound : SourceError::Blocked;
    }
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<TmdbArt> Tmdb::art(const std::string &title, int year, bool isTv) const {
    if (!enabled()) return SourceError::Unsupported;

    // /search/movie vs /search/tv, and the year param differs between the two endpoints.
    std::string path = std::string("/search/") + (isTv ? "tv" : "movie")
                     + "?query=" + urlEncode(title);
    if (year > 0)
        path += (isTv ? "&first_air_date_year=" : "&primary_release_year=") + std::to_string(year);

    auto body = apiGet(path);
    if (!body) return body.error();

    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("results") || !j["results"].is_array() || j["results"].empty())
        return TmdbArt{};   // no match / unexpected shape -> success with empty art

    const json &first = j["results"][0];
    if (!first.is_object()) return TmdbArt{};

    TmdbArt art;
    if (first.contains("id") && first["id"].is_number_integer())
        art.tmdbId = first["id"].get<int>();
    art.overview = strField(first, "overview");
    // poster_path / backdrop_path are leading-slash relative paths on the image CDN; absent -> "".
    if (const std::string p = strField(first, "poster_path"); !p.empty())
        art.posterUrl = std::string(kImageBase) + "/w500" + p;
    if (const std::string b = strField(first, "backdrop_path"); !b.empty())
        art.backdropUrl = std::string(kImageBase) + "/w780" + b;
    return art;
}

Result<TmdbArt> Tmdb::byImdb(const std::string &tconst, bool isTv) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tconst.empty()) return TmdbArt{};
    auto body = apiGet("/find/" + urlEncode(tconst) + "?external_source=imdb_id");
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object()) return TmdbArt{};
    // movie_results / tv_results carry the same fields as /search results. Prefer the expected bucket,
    // then fall back to the other so a movie/series mislabel still resolves to the right artwork.
    auto pick = [&](const char *key) -> const json * {
        if (j.contains(key) && j[key].is_array() && !j[key].empty() && j[key][0].is_object())
            return &j[key][0];
        return nullptr;
    };
    const json *first = isTv ? pick("tv_results") : pick("movie_results");
    if (!first) first = isTv ? pick("movie_results") : pick("tv_results");
    if (!first) return TmdbArt{};

    TmdbArt art;
    if (first->contains("id") && (*first)["id"].is_number_integer())
        art.tmdbId = (*first)["id"].get<int>();
    art.overview = strField(*first, "overview");
    if (const std::string p = strField(*first, "poster_path"); !p.empty())
        art.posterUrl = std::string(kImageBase) + "/w500" + p;
    if (const std::string b = strField(*first, "backdrop_path"); !b.empty())
        art.backdropUrl = std::string(kImageBase) + "/w780" + b;
    return art;
}

Result<Tmdb::TmdbDetails> Tmdb::details(const std::string &tconst, bool isTv) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tconst.empty()) return TmdbDetails{};
    // 1) Resolve the IMDb tconst to a TMDB id (same /find buckets as byImdb).
    auto fBody = apiGet("/find/" + urlEncode(tconst) + "?external_source=imdb_id");
    if (!fBody) return fBody.error();
    const json fj = json::parse(*fBody, nullptr, /*allow_exceptions=*/false);
    if (!fj.is_object()) return TmdbDetails{};
    auto pick = [&](const char *key) -> const json * {
        if (fj.contains(key) && fj[key].is_array() && !fj[key].empty() && fj[key][0].is_object())
            return &fj[key][0];
        return nullptr;
    };
    const json *hit = isTv ? pick("tv_results") : pick("movie_results");
    bool actuallyTv = isTv;
    if (!hit) { hit = isTv ? pick("movie_results") : pick("tv_results"); actuallyTv = !isTv; }  // mislabel fallback
    if (!hit || !hit->contains("id") || !(*hit)["id"].is_number_integer()) return TmdbDetails{};
    const int id = (*hit)["id"].get<int>();

    // 2) One detail call with credits + the ratings sub-resource folded in via append_to_response.
    const std::string sub = actuallyTv ? "credits,content_ratings" : "credits,release_dates";
    auto dBody = apiGet(std::string("/") + (actuallyTv ? "tv/" : "movie/") + std::to_string(id)
                        + "?append_to_response=" + sub);
    if (!dBody) return dBody.error() == SourceError::NotFound ? Result<TmdbDetails>(TmdbDetails{}) : dBody.error();
    const json dj = json::parse(*dBody, nullptr, /*allow_exceptions=*/false);
    if (!dj.is_object()) return TmdbDetails{};

    TmdbDetails d;
    d.tmdbId = id;
    d.tagline = strField(dj, "tagline");
    d.overview = strField(dj, "overview");
    if (actuallyTv) {
        if (dj.contains("episode_run_time") && dj["episode_run_time"].is_array() && !dj["episode_run_time"].empty()
            && dj["episode_run_time"][0].is_number_integer())
            d.runtimeMin = dj["episode_run_time"][0].get<int>();
    } else if (dj.contains("runtime") && dj["runtime"].is_number_integer()) {
        d.runtimeMin = dj["runtime"].get<int>();
    }
    // Credits: top-billed cast (already order-sorted by TMDB) + every Director in the crew.
    if (dj.contains("credits") && dj["credits"].is_object()) {
        const json &cr = dj["credits"];
        if (cr.contains("cast") && cr["cast"].is_array())
            for (const auto &c : cr["cast"]) {
                if (d.cast.size() >= 15) break;
                const std::string n = strField(c, "name");
                if (!n.empty()) d.cast.push_back(n);
            }
        if (cr.contains("crew") && cr["crew"].is_array())
            for (const auto &c : cr["crew"])
                if (strField(c, "job") == "Director") { const std::string n = strField(c, "name"); if (!n.empty()) d.directors.push_back(n); }
    }
    // Certification: US bucket of release_dates (movie) or content_ratings (tv).
    if (actuallyTv) {
        if (dj.contains("content_ratings") && dj["content_ratings"].is_object()
            && dj["content_ratings"].contains("results") && dj["content_ratings"]["results"].is_array())
            for (const auto &r : dj["content_ratings"]["results"])
                if (strField(r, "iso_3166_1") == "US") { d.certification = strField(r, "rating"); break; }
    } else if (dj.contains("release_dates") && dj["release_dates"].is_object()
               && dj["release_dates"].contains("results") && dj["release_dates"]["results"].is_array()) {
        for (const auto &r : dj["release_dates"]["results"])
            if (strField(r, "iso_3166_1") == "US" && r.contains("release_dates") && r["release_dates"].is_array()) {
                for (const auto &rd : r["release_dates"]) {
                    const std::string c = strField(rd, "certification");
                    if (!c.empty()) { d.certification = c; break; }
                }
                break;
            }
    }
    return d;
}

Result<Tmdb::Certifications> Tmdb::certifications(const std::string &tconst, bool isTv) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tconst.empty()) return Certifications{};
    auto fBody = apiGet("/find/" + urlEncode(tconst) + "?external_source=imdb_id");
    if (!fBody) return fBody.error();   // /find answers an unknown id with 200 + empty buckets: any 404 is the route
    const json fj = json::parse(*fBody, nullptr, /*allow_exceptions=*/false);
    // Not the /find shape (a captive portal, a relay error page): says nothing about TMDB, so it must
    // not be cached as "TMDB has no such title".
    if (!fj.is_object() || !fj.contains("movie_results") || !fj.contains("tv_results")) return SourceError::Parse;
    auto pick = [&](const char *key) -> const json * {
        if (fj[key].is_array() && !fj[key].empty() && fj[key][0].is_object()) return &fj[key][0];
        return nullptr;
    };
    const json *hit = isTv ? pick("tv_results") : pick("movie_results");
    bool tv = isTv;
    if (!hit) { hit = isTv ? pick("movie_results") : pick("tv_results"); tv = !isTv; }   // mislabelled type
    if (!hit || !hit->contains("id") || !(*hit)["id"].is_number_integer()) return Certifications{};

    Certifications c;
    c.tmdbId = (*hit)["id"].get<int>();
    c.tv = tv;
    auto body = apiGet(std::string(tv ? "/tv/" : "/movie/") + std::to_string(c.tmdbId)
                       + (tv ? "/content_ratings" : "/release_dates"));
    if (!body) return body.error() == SourceError::NotFound ? Result<Certifications>(c) : body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("results") || !j["results"].is_array()) return SourceError::Parse;
    for (const auto &r : j["results"]) {
        const std::string country = strField(r, "iso_3166_1");
        if (country.empty()) continue;
        if (tv) {
            const std::string rating = strField(r, "rating");
            if (!rating.empty()) c.byCountry.emplace_back(country, rating);
        } else if (r.contains("release_dates") && r["release_dates"].is_array()) {
            // A film carries one entry per release (premiere, cinema, digital…), each may be rated.
            for (const auto &rd : r["release_dates"]) {
                const std::string cert = strField(rd, "certification");
                if (!cert.empty()) c.byCountry.emplace_back(country, cert);
            }
        }
    }
    return c;
}

Result<Tmdb::RecFeatures> Tmdb::recFeatures(const std::string &tconst, bool isTv) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tconst.empty()) return RecFeatures{};
    auto fBody = apiGet("/find/" + urlEncode(tconst) + "?external_source=imdb_id");
    if (!fBody) return fBody.error();
    const json fj = json::parse(*fBody, nullptr, /*allow_exceptions=*/false);
    if (!fj.is_object() || !fj.contains("movie_results") || !fj.contains("tv_results")) return SourceError::Parse;
    auto pick = [&](const char *key) -> const json * {
        if (fj[key].is_array() && !fj[key].empty() && fj[key][0].is_object()) return &fj[key][0];
        return nullptr;
    };
    const json *hit = isTv ? pick("tv_results") : pick("movie_results");
    bool tv = isTv;
    if (!hit) { hit = isTv ? pick("movie_results") : pick("tv_results"); tv = !isTv; }
    if (!hit || !hit->contains("id") || !(*hit)["id"].is_number_integer()) return RecFeatures{};

    RecFeatures f;
    f.tmdbId = (*hit)["id"].get<int>();
    f.tv = tv;
    if (f.tmdbId <= 0) return RecFeatures{};

    auto body = apiGet(std::string(tv ? "/tv/" : "/movie/") + std::to_string(f.tmdbId)
                       + "?append_to_response=credits,keywords,recommendations,similar&language=en-US");
    if (!body) return body.error() == SourceError::NotFound ? Result<RecFeatures>(f) : body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("id") || !j["id"].is_number_integer()) return SourceError::Parse;

    f.originalLanguage = strField(j, "original_language");
    if (j.contains("belongs_to_collection") && j["belongs_to_collection"].is_object()
        && j["belongs_to_collection"].contains("id") && j["belongs_to_collection"]["id"].is_number_integer()) {
        f.collectionId = j["belongs_to_collection"]["id"].get<int>();
    }
    if (j.contains("genres") && j["genres"].is_array()) {
        for (const auto &g : j["genres"]) {
            const std::string n = strField(g, "name");
            if (!n.empty()) f.genres.push_back(n);
        }
    }
    auto pushUnique = [](std::vector<int> &dst, int id, size_t cap) {
        if (id <= 0 || dst.size() >= cap) return;
        for (int x : dst) if (x == id) return;
        dst.push_back(id);
    };
    // Keywords: TMDB uses keywords.keywords for movies and keywords.results for TV.
    if (j.contains("keywords") && j["keywords"].is_object()) {
        const json &kwObj = j["keywords"];
        const char *kwKey = kwObj.contains("keywords") && kwObj["keywords"].is_array() ? "keywords"
                          : (kwObj.contains("results") && kwObj["results"].is_array() ? "results" : nullptr);
        if (kwKey) {
            for (const auto &k : kwObj[kwKey])
                if (k.is_object() && k.contains("id") && k["id"].is_number_integer())
                    pushUnique(f.keywords, k["id"].get<int>(), 24);
        }
    }
    // TV showrunners live in created_by; movie directors live in credits.crew.
    if (j.contains("created_by") && j["created_by"].is_array()) {
        for (const auto &cb : j["created_by"])
            if (cb.is_object() && cb.contains("id") && cb["id"].is_number_integer())
                pushUnique(f.directors, cb["id"].get<int>(), 6);
    }
    if (j.contains("credits") && j["credits"].is_object()) {
        const json &cr = j["credits"];
        if (cr.contains("crew") && cr["crew"].is_array()) {
            for (const auto &c : cr["crew"])
                if (c.is_object() && strField(c, "job") == "Director"
                    && c.contains("id") && c["id"].is_number_integer())
                    pushUnique(f.directors, c["id"].get<int>(), 6);
        }
        if (cr.contains("cast") && cr["cast"].is_array()) {
            for (const auto &c : cr["cast"])
                if (c.is_object() && c.contains("id") && c["id"].is_number_integer())
                    pushUnique(f.cast, c["id"].get<int>(), 8);
        }
    }
    auto readIdList = [&](const char *field, std::vector<int> &dst, size_t cap) {
        if (!j.contains(field) || !j[field].is_object()) return;
        const json &o = j[field];
        if (!o.contains("results") || !o["results"].is_array()) return;
        for (const auto &it : o["results"])
            if (it.is_object() && it.contains("id") && it["id"].is_number_integer())
                pushUnique(dst, it["id"].get<int>(), cap);
    };
    readIdList("recommendations", f.recommendations, 20);
    readIdList("similar", f.similar, 20);
    return f;
}

Result<Tmdb::NextAir> Tmdb::nextAir(const std::string &title, int year) const {
    if (!enabled()) return SourceError::Unsupported;
    // 1) find the show's TMDB id via search/tv.
    std::string path = std::string("/search/tv?query=") + urlEncode(title);
    if (year > 0) path += "&first_air_date_year=" + std::to_string(year);
    auto sBody = apiGet(path);
    if (!sBody) return sBody.error();
    const json sj = json::parse(*sBody, nullptr, /*allow_exceptions=*/false);
    if (!sj.is_object() || !sj.contains("results") || !sj["results"].is_array() || sj["results"].empty())
        return NextAir{};
    const json &first = sj["results"][0];
    if (!first.is_object() || !first.contains("id") || !first["id"].is_number_integer()) return NextAir{};
    const int id = first["id"].get<int>();
    // 2) /tv/{id} carries next_episode_to_air. A 404 here (show merged/deleted) is "no next episode",
    // not a hard error — match the documented empty-on-not-found contract.
    auto dBody = apiGet("/tv/" + std::to_string(id));
    if (!dBody) return dBody.error() == SourceError::NotFound ? Result<NextAir>(NextAir{}) : dBody.error();
    const json dj = json::parse(*dBody, nullptr, /*allow_exceptions=*/false);
    if (!dj.is_object() || !dj.contains("next_episode_to_air") || !dj["next_episode_to_air"].is_object())
        return NextAir{};
    const json &ne = dj["next_episode_to_air"];
    NextAir na;
    na.airDate = strField(ne, "air_date");
    na.name = strField(ne, "name");
    if (ne.contains("season_number") && ne["season_number"].is_number_integer()) na.season = ne["season_number"].get<int>();
    if (ne.contains("episode_number") && ne["episode_number"].is_number_integer()) na.episode = ne["episode_number"].get<int>();
    return na;
}

Result<Tmdb::SeasonStills> Tmdb::seasonStills(int tmdbId, int seasonNumber) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tmdbId <= 0) return SeasonStills{};
    // /tv/{id}/season/{n} returns the whole season incl. each episode's still_path in
    // ONE call (vs one /images call per episode).
    auto body = apiGet("/tv/" + std::to_string(tmdbId) + "/season/" + std::to_string(seasonNumber));
    if (!body) return body.error() == SourceError::NotFound ? Result<SeasonStills>(SeasonStills{}) : body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("episodes") || !j["episodes"].is_array()) return SeasonStills{};
    SeasonStills out;
    for (const auto &e : j["episodes"]) {
        if (!e.is_object() || !e.contains("episode_number") || !e["episode_number"].is_number_integer()) continue;
        const std::string sp = strField(e, "still_path");
        if (!sp.empty())
            out.stills.emplace_back(e["episode_number"].get<int>(), std::string(kImageBase) + "/w300" + sp);
    }
    return out;
}

bool Tmdb::isPlaceholderEpisodeName(const std::string &name) {
    // Trim ASCII whitespace (TMDB never pads, but a hand-edited seed might).
    size_t b = 0, e = name.size();
    while (b < e && std::isspace(static_cast<unsigned char>(name[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(name[e - 1]))) --e;
    std::string s = name.substr(b, e - b);
    if (s.empty()) return true;
    // The stub word, as TMDB localizes it (measured: ru-RU answers "Эпизод 1" for Silo S4 on
    // 2026-09-23; en-US "Episode 1"); "Серия N" is what a hand-filled translation tends to say. The
    // Cyrillic ones are compared byte-exact in their usual capitalization, ASCII case-insensitively.
    for (const char *w : {"Эпизод", "эпизод", "Серия", "серия", "Episode", "episode", "EPISODE", "Ep."}) {
        const size_t wl = std::strlen(w);
        if (s.size() > wl && s.compare(0, wl, w) == 0) { s = s.substr(wl); break; }
    }
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '#')) ++i;
    if (s.compare(i, 3, "\xE2\x84\x96") == 0) i += 3;               // "№"
    while (i < s.size() && s[i] == ' ') ++i;
    if (i >= s.size()) return false;                               // a lone word is a (odd) real name
    for (size_t k = i; k < s.size(); ++k)
        if (!std::isdigit(static_cast<unsigned char>(s[k]))) return false;
    return true;
}

namespace {

// One season object as TMDB returns it (the /tv/{id}/season/{n} body, or an appended "season/N"
// member of /tv/{id}) -> the episodes we keep. Placeholder names become "" (see
// isPlaceholderEpisodeName); a still becomes the canonical w300 URL.
std::vector<Tmdb::EpisodeInfo> parseSeasonEpisodes(const json &s) {
    std::vector<Tmdb::EpisodeInfo> out;
    if (!s.is_object() || !s.contains("episodes") || !s["episodes"].is_array()) return out;
    for (const auto &e : s["episodes"]) {
        if (!e.is_object() || !e.contains("episode_number") || !e["episode_number"].is_number_integer()) continue;
        Tmdb::EpisodeInfo ep;
        ep.n = e["episode_number"].get<int>();
        if (ep.n <= 0) continue;
        ep.name = strField(e, "name");
        ep.overview = strField(e,"overview");
        if (Tmdb::isPlaceholderEpisodeName(ep.name)) ep.name.clear();
        if (const std::string sp = strField(e, "still_path"); !sp.empty())
            ep.still = std::string(kImageBase) + "/w300" + sp;
        out.push_back(std::move(ep));
    }
    return out;
}

} // namespace

Result<int> Tmdb::tvIdByImdb(const std::string &tconst) const {
    if (!enabled()) return SourceError::Unsupported;
    if (tconst.empty()) return 0;
    auto body = apiGet("/find/" + urlEncode(tconst) + "?external_source=imdb_id");
    // ANY 404 is a failure here, even a TMDB-shaped one: /find answers an id it does not know with a
    // 200 and empty buckets (checked through the relay, 2026-09-23), so a 404 means the route is
    // wrong — and this answer is the one the episode store caches as "no such series" for 30 days.
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    // A 200 that is not the /find shape (a captive portal, a relay error page) says nothing about
    // TMDB — do not let it be cached as "TMDB has no such series".
    if (!j.is_object() || !j.contains("tv_results")) return SourceError::Parse;
    const json &tv = j["tv_results"];
    if (!tv.is_array() || tv.empty() || !tv[0].is_object() || !tv[0].contains("id")
        || !tv[0]["id"].is_number_integer())
        return 0;
    return tv[0]["id"].get<int>();
}

Result<Tmdb::SeasonMeta> Tmdb::seasonMeta(int tmdbId, int seasonNumber, const std::string &language) const {
    if (!enabled()) return SourceError::Unsupported;
    SeasonMeta out;
    out.season = seasonNumber;
    if (tmdbId <= 0 || seasonNumber < 0) return out;
    std::string path = "/tv/" + std::to_string(tmdbId) + "/season/" + std::to_string(seasonNumber);
    if (!language.empty()) path += "?language=" + urlEncode(language);
    auto body = apiGet(path);
    if (!body) return body.error() == SourceError::NotFound ? Result<SeasonMeta>(out) : body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("episodes")) return SourceError::Parse;
    out.episodes = parseSeasonEpisodes(j);
    return out;
}

Result<Tmdb::SeriesMeta> Tmdb::seriesMeta(int tmdbId, const std::vector<int> &seasons,
                                          const std::string &language) const {
    if (!enabled()) return SourceError::Unsupported;
    SeriesMeta out;
    if (tmdbId <= 0) return out;
    std::string path = "/tv/" + std::to_string(tmdbId);
    char sep = '?';
    if (!language.empty()) { path += "?language=" + urlEncode(language); sep = '&'; }
    std::vector<int> want;
    for (int s : seasons) {
        if (want.size() >= 20) break;   // TMDB's append_to_response cap; the caller chunks
        if (s >= 0) want.push_back(s);
    }
    if (!want.empty()) {
        path += sep; path += "append_to_response=";
        for (size_t k = 0; k < want.size(); ++k) {
            if (k) path += ',';
            path += "season/" + std::to_string(want[k]);
        }
    }
    auto body = apiGet(path);
    if (!body) return body.error() == SourceError::NotFound ? Result<SeriesMeta>(out) : body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("id") || !j["id"].is_number_integer()) return SourceError::Parse;
    out.tmdbId = j["id"].get<int>();
    out.status = strField(j, "status");
    if (j.contains("number_of_seasons") && j["number_of_seasons"].is_number_integer())
        out.numberOfSeasons = j["number_of_seasons"].get<int>();
    for (int s : want) {
        const std::string key = "season/" + std::to_string(s);
        if (!j.contains(key) || !j[key].is_object()) continue;   // TMDB omits seasons it does not have
        SeasonMeta sm;
        sm.season = s;
        sm.episodes = parseSeasonEpisodes(j[key]);
        out.seasons.push_back(std::move(sm));
    }
    return out;
}

} // namespace ump
