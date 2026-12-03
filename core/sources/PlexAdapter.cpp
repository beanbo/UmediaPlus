#include "PlexAdapter.h"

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

int intField(const json &o, const char *k, int def = 0) {
    if (o.is_object() && o.contains(k) && o[k].is_number_integer()) return o[k].get<int>();
    return def;
}

std::string bareRating(const std::string &ref) {
    const std::string sp = "plex_show_", mp = "plex_";
    if (ref.rfind(sp, 0) == 0) return ref.substr(sp.size());
    if (ref.rfind(mp, 0) == 0) return ref.substr(mp.size());
    return {};
}

// The MediaContainer.Metadata[] array of a Plex JSON response, or an empty array.
const json &metadata(const json &doc) {
    static const json empty = json::array();
    if (doc.is_object() && doc.contains("MediaContainer") && doc["MediaContainer"].is_object()) {
        const json &mc = doc["MediaContainer"];
        if (mc.contains("Metadata") && mc["Metadata"].is_array()) return mc["Metadata"];
        if (mc.contains("Directory") && mc["Directory"].is_array()) return mc["Directory"];
    }
    return empty;
}

// First Media[0].Part[0].key in a metadata node ("" if none).
std::string firstPartKey(const json &node) {
    if (node.contains("Media") && node["Media"].is_array() && !node["Media"].empty()) {
        const json &m0 = node["Media"][0];
        if (m0.contains("Part") && m0["Part"].is_array() && !m0["Part"].empty())
            return strField(m0["Part"][0], "key");
    }
    return {};
}

} // namespace

PlexAdapter::PlexAdapter(IHttpClient &http, std::string baseUrl, std::string token)
    : http_(http), base_(std::move(baseUrl)), token_(std::move(token)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

std::string PlexAdapter::streamUrlFromPart(const std::string &partKey) const {
    if (partKey.empty()) return {};
    return base_ + partKey + (partKey.find('?') == std::string::npos ? "?" : "&") + "X-Plex-Token=" + urlEncode(token_);
}

std::string PlexAdapter::posterUrl(const std::string &thumb) const {
    if (thumb.empty()) return {};
    return base_ + thumb + (thumb.find('?') == std::string::npos ? "?" : "&") + "X-Plex-Token=" + urlEncode(token_);
}

Result<std::string> PlexAdapter::apiGet(const std::string &pathAndQuery) {
    if (!enabled()) return SourceError::Unsupported;
    HttpHeaders h{{"X-Plex-Token", token_}, {"Accept", "application/json"}};
    auto resp = http_.get(base_ + pathAndQuery, h);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> PlexAdapter::listTitles(int limit) {
    auto secBody = apiGet("/library/sections");
    if (!secBody) return secBody.error();
    const json secDoc = json::parse(*secBody, nullptr, false);
    std::vector<SearchResult> out;
    for (const auto &dir : metadata(secDoc)) {
        if (!dir.is_object()) continue;
        const std::string type = strField(dir, "type");
        if (type != "movie" && type != "show") continue;
        const std::string key = strField(dir, "key");
        if (key.empty()) continue;
        auto allBody = apiGet("/library/sections/" + urlEncode(key) + "/all");
        if (!allBody) continue;
        const json allDoc = json::parse(*allBody, nullptr, false);
        for (const auto &it : metadata(allDoc)) {
            if (!it.is_object()) continue;
            const std::string rk = strField(it, "ratingKey");
            const std::string title = strField(it, "title");
            if (rk.empty() || title.empty()) continue;
            const bool isShow = (strField(it, "type") == "show");
            SearchResult r;
            r.rawTitle = title;
            r.sourceRef = (isShow ? "plex_show_" : "plex_") + rk;
            r.isPlayable = !isShow;
            r.isBrowsable = isShow;
            if (int y = intField(it, "year", 0)) r.year = y;
            if (const std::string sum = strField(it, "summary"); !sum.empty()) r.overview = sum;
            if (it.contains("Genre") && it["Genre"].is_array()) {
                std::string csv;
                for (const auto &g : it["Genre"]) {
                    const std::string tag = strField(g, "tag");
                    if (!tag.empty()) { if (!csv.empty()) csv += ", "; csv += tag; }
                }
                if (!csv.empty()) r.genresCsv = csv;
            }
            if (const std::string th = strField(it, "thumb"); !th.empty()) r.posterUrl = posterUrl(th);
            out.push_back(std::move(r));
            if (limit > 0 && static_cast<int>(out.size()) >= limit) return out;
        }
    }
    return out;
}

Result<std::vector<SearchResult>> PlexAdapter::search(const std::string &query, const SearchHints &) {
    auto all = listTitles(0);
    if (!all) return all.error();
    if (query.empty()) return all;
    std::string q;
    for (unsigned char c : query) q += static_cast<char>(std::tolower(c));
    std::vector<SearchResult> out;
    for (auto &r : *all) {
        std::string t;
        for (unsigned char c : r.rawTitle) t += static_cast<char>(std::tolower(c));
        if (t.find(q) != std::string::npos) out.push_back(r);
    }
    return out;
}

Result<std::vector<PlexAdapter::Episode>> PlexAdapter::episodes(const std::string &showRef) {
    const std::string rk = bareRating(showRef);
    if (rk.empty()) return SourceError::NotFound;
    auto body = apiGet("/library/metadata/" + urlEncode(rk) + "/allLeaves");
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    std::vector<Episode> out;
    for (const auto &it : metadata(doc)) {
        if (!it.is_object()) continue;
        Episode ep;
        ep.ratingKey = strField(it, "ratingKey");
        if (ep.ratingKey.empty()) continue;
        ep.season = intField(it, "parentIndex", 0);
        ep.number = intField(it, "index", 0);
        ep.title = strField(it, "title");
        ep.partKey = firstPartKey(it);
        out.push_back(std::move(ep));
    }
    return out;
}

Result<std::string> PlexAdapter::partKeyOf(const std::string &ratingKey) {
    auto body = apiGet("/library/metadata/" + urlEncode(ratingKey));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    const json &md = metadata(doc);
    if (md.empty()) return SourceError::NotFound;
    const std::string key = firstPartKey(md[0]);
    if (key.empty()) return SourceError::NotFound;
    return key;
}

Result<std::vector<MediaOffer>>
PlexAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("plex_", 0) != 0) return SourceError::NotFound;   // not ours → fall through

    std::string partKey;
    if (canonicalId.rfind("plex_show_", 0) == 0) {
        auto eps = episodes(canonicalId);
        if (!eps) return eps.error();
        const int wantS = season.value_or(1), wantE = episode.value_or(1);
        const Episode *chosen = nullptr;
        for (const auto &ep : *eps)
            if (ep.season == wantS && ep.number == wantE) { chosen = &ep; break; }
        if (!chosen)
            for (const auto &ep : *eps)
                if (ep.number == wantE) { chosen = &ep; break; }
        if (!chosen) return SourceError::NotFound;
        partKey = chosen->partKey;
        // Some servers don't inline Media/Part in the /allLeaves listing — fetch the episode's own
        // metadata to get its file key.
        if (partKey.empty() && !chosen->ratingKey.empty())
            if (auto pk = partKeyOf(chosen->ratingKey)) partKey = *pk;
    } else {
        auto pk = partKeyOf(bareRating(canonicalId));
        if (!pk) return pk.error();
        partKey = *pk;
    }
    if (partKey.empty()) return SourceError::NotFound;

    MediaOffer o;
    o.id = "plex:" + bareRating(canonicalId);
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.streamRef = streamUrlFromPart(partKey);   // self-contained (carries the token)
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> PlexAdapter::resolveStream(const MediaOffer &offer) {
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
        ResolvedStream rs;
        rs.url = offers->front().streamRef;
        return rs;
    }
    return SourceError::NotFound;
}

} // namespace ump
