#include "SubsonicAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>

namespace ump {
namespace {

using json = nlohmann::json;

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
    if (!o.is_object() || !o.contains(k)) return {};
    const json &v = o[k];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    return {};
}

std::string bareAlbum(const std::string &ref) {
    const std::string p = "subsonic_album_";
    return ref.rfind(p, 0) == 0 ? ref.substr(p.size()) : std::string();
}

// The Subsonic JSON envelope: everything lives under "subsonic-response". Returns that object (or null).
const json &response(const json &doc) {
    static const json null = json();
    if (doc.is_object() && doc.contains("subsonic-response") && doc["subsonic-response"].is_object())
        return doc["subsonic-response"];
    return null;
}

} // namespace

SubsonicAdapter::SubsonicAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass)
    : http_(http), base_(std::move(baseUrl)), user_(std::move(user)), pass_(std::move(pass)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

std::string SubsonicAdapter::authQuery() const {
    // p= accepts a plaintext password on Subsonic/OpenSubsonic (Navidrome et al.) — avoids vendoring MD5.
    return "?u=" + urlEncode(user_) + "&p=" + urlEncode(pass_) + "&v=1.16.1&c=umediaplus&f=json";
}

std::string SubsonicAdapter::streamUrl(const std::string &songId) const {
    return base_ + "/rest/stream.view" + authQuery() + "&id=" + urlEncode(songId);
}
std::string SubsonicAdapter::coverUrl(const std::string &coverId) const {
    return base_ + "/rest/getCoverArt.view" + authQuery() + "&id=" + urlEncode(coverId);
}

Result<std::string> SubsonicAdapter::apiGet(const std::string &methodAndExtra) {
    if (!enabled()) return SourceError::Unsupported;
    auto resp = http_.get(base_ + "/rest/" + methodAndExtra, {{"Accept", "application/json"}});
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> SubsonicAdapter::listTitles(int limit) {
    auto body = apiGet("getAlbumList2.view" + authQuery() + "&type=alphabeticalByName&size=" + std::to_string(limit > 0 ? limit : 500));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    const json &r = response(doc);
    std::vector<SearchResult> out;
    if (r.is_object() && r.contains("albumList2") && r["albumList2"].is_object() && r["albumList2"].contains("album") && r["albumList2"]["album"].is_array())
        for (const auto &a : r["albumList2"]["album"]) {
            if (!a.is_object()) continue;
            const std::string aid = strField(a, "id");
            const std::string name = strField(a, "name");
            if (aid.empty() || name.empty()) continue;
            SearchResult sr;
            sr.rawTitle = name;
            sr.sourceRef = "subsonic_album_" + aid;
            sr.isBrowsable = true;
            if (a.contains("year") && a["year"].is_number_integer()) sr.year = a["year"].get<int>();
            if (const std::string artist = strField(a, "artist"); !artist.empty()) sr.overview = artist;   // shown as the card subtitle
            if (const std::string g = strField(a, "genre"); !g.empty()) sr.genresCsv = g;
            if (const std::string c = strField(a, "coverArt"); !c.empty()) sr.posterUrl = coverUrl(c);
            out.push_back(std::move(sr));
        }
    return out;
}

Result<std::vector<SearchResult>> SubsonicAdapter::search(const std::string &query, const SearchHints &) {
    if (query.empty()) return listTitles(0);
    auto body = apiGet("search3.view" + authQuery() + "&albumCount=50&songCount=0&artistCount=0&query=" + urlEncode(query));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const json &r = response(doc);
    std::vector<SearchResult> out;
    if (r.is_object() && r.contains("searchResult3") && r["searchResult3"].is_object() && r["searchResult3"].contains("album") && r["searchResult3"]["album"].is_array())
        for (const auto &a : r["searchResult3"]["album"]) {
            if (!a.is_object()) continue;
            const std::string aid = strField(a, "id");
            const std::string name = strField(a, "name");
            if (aid.empty() || name.empty()) continue;
            SearchResult sr;
            sr.rawTitle = name;
            sr.sourceRef = "subsonic_album_" + aid;
            sr.isBrowsable = true;
            if (a.contains("year") && a["year"].is_number_integer()) sr.year = a["year"].get<int>();
            if (const std::string c = strField(a, "coverArt"); !c.empty()) sr.posterUrl = coverUrl(c);
            out.push_back(std::move(sr));
        }
    return out;
}

Result<std::vector<SubsonicAdapter::Track>> SubsonicAdapter::tracks(const std::string &albumRef) {
    const std::string aid = bareAlbum(albumRef);
    if (aid.empty()) return SourceError::NotFound;
    auto body = apiGet("getAlbum.view" + authQuery() + "&id=" + urlEncode(aid));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const json &r = response(doc);
    std::vector<Track> out;
    if (r.is_object() && r.contains("album") && r["album"].is_object() && r["album"].contains("song") && r["album"]["song"].is_array()) {
        int idx = 0;
        for (const auto &s : r["album"]["song"]) {
            if (!s.is_object()) continue;
            Track t;
            t.id = strField(s, "id");
            if (t.id.empty()) continue;
            t.title = strField(s, "title");
            t.number = (s.contains("track") && s["track"].is_number_integer()) ? s["track"].get<int>() : ++idx;
            out.push_back(std::move(t));
        }
    }
    return out;
}

Result<std::vector<MediaOffer>>
SubsonicAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("subsonic_album_", 0) != 0) return SourceError::NotFound;   // not ours
    auto ts = tracks(canonicalId);
    if (!ts) return ts.error();
    const int wantE = episode.value_or(1);
    const Track *chosen = nullptr;
    for (const auto &t : *ts) if (t.number == wantE) { chosen = &t; break; }
    if (!chosen)   // fall back to positional
        for (size_t i = 0; i < ts->size(); ++i) if (static_cast<int>(i) + 1 == wantE) { chosen = &(*ts)[i]; break; }
    if (!chosen) return SourceError::NotFound;

    MediaOffer o;
    o.id = "subsonic:" + chosen->id;
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.streamRef = streamUrl(chosen->id);   // self-contained (auth in query)
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> SubsonicAdapter::resolveStream(const MediaOffer &offer) {
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;
        rs.expiresAtMs = std::nullopt;
        return rs;
    }
    if (offer.sourceRef) {
        auto offers = getOffers(*offer.sourceRef, offer.season, offer.episode);
        if (!offers) return offers.error();
        if (offers->empty()) return SourceError::Expired;
        ResolvedStream rs; rs.url = offers->front().streamRef; return rs;
    }
    return SourceError::NotFound;
}

} // namespace ump
