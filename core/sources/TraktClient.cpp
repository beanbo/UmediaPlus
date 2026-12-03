#include "TraktClient.h"

#include <nlohmann/json.hpp>

namespace ump {
namespace {

using json = nlohmann::json;

const std::string kBase = "https://api.trakt.tv";

// Same HTTP-status -> SourceError mapping JellyfinAdapter::apiGet uses, so the whole core degrades
// uniformly (docs/05 "degrade, not crash"). 2xx is the caller's signal to read the body.
SourceError mapStatus(int status) {
    if (status == 401 || status == 403) return SourceError::Blocked;
    if (status == 404)                  return SourceError::NotFound;
    if (status == 429 || status == 503) return SourceError::RateLimited;
    return SourceError::Network;
}

std::string strField(const json &o, const char *k) {
    return (o.is_object() && o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
}

} // namespace

TraktClient::TraktClient(IHttpClient &http, std::string clientId, std::string accessToken, std::string apiBase)
    : http_(http), clientId_(std::move(clientId)), accessToken_(std::move(accessToken)),
      base_(apiBase.empty() ? kBase : std::move(apiBase)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

HttpHeaders TraktClient::authHeaders() const {
    return HttpHeaders{
        {"Content-Type", "application/json"},
        {"trakt-api-version", "2"},
        {"trakt-api-key", clientId_},
        {"Authorization", "Bearer " + accessToken_},
    };
}

Result<bool> TraktClient::scrobble(const std::string &imdbId, double progressPct,
                                   const std::string &action) const {
    if (!enabled()) return SourceError::Unsupported;

    // Build the body with nlohmann/json so the movie id and progress are escaped correctly.
    json body = {
        {"movie", {{"ids", {{"imdb", imdbId}}}}},
        {"progress", progressPct},
    };
    auto resp = http_.post(base_ + "/scrobble/" + action, body.dump(), "application/json", authHeaders());
    if (!resp) return resp.error();
    if (resp->status < 200 || resp->status >= 300) return mapStatus(resp->status);
    return true;   // any 2xx (Trakt returns 201 Created on a new scrobble) is success
}

Result<std::vector<TraktClient::WatchlistItem>> TraktClient::watchlistMovies() const {
    if (!enabled()) return SourceError::Unsupported;

    auto resp = http_.get(base_ + "/sync/watchlist/movies", authHeaders());
    if (!resp) return resp.error();
    if (resp->status < 200 || resp->status >= 300) return mapStatus(resp->status);

    const json j = json::parse(resp->body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_array()) return std::vector<WatchlistItem>{};   // empty / unexpected -> degrade

    std::vector<WatchlistItem> out;
    for (const auto &entry : j) {
        if (!entry.is_object() || !entry.contains("movie") || !entry["movie"].is_object()) continue;
        const json &m = entry["movie"];

        WatchlistItem w;
        w.title = strField(m, "title");
        if (m.contains("year") && m["year"].is_number_integer())
            w.year = m["year"].get<int>();
        if (m.contains("ids") && m["ids"].is_object())
            w.imdbId = strField(m["ids"], "imdb");

        // A bare entry with neither a title nor an imdb id carries no usable information — skip it.
        if (w.title.empty() && w.imdbId.empty()) continue;
        out.push_back(std::move(w));
    }
    return out;
}

} // namespace ump
