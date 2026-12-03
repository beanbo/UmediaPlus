#include "JellyfinAdapter.h"

#include <nlohmann/json.hpp>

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
    return (o.is_object() && o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
}

} // namespace

JellyfinAdapter::JellyfinAdapter(IHttpClient &http, std::string baseUrl, std::string apiKey,
                                 std::string sourceId, std::string idPrefix)
    : http_(http), base_(std::move(baseUrl)), apiKey_(std::move(apiKey)),
      sourceId_(std::move(sourceId)), prefix_(std::move(idPrefix)), seriesPrefix_(prefix_ + "series_") {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

// Catalog ids are opaque server ids with our prefix: "<prefix>series_<id>" for series, "<prefix><id>"
// for movies. Strip the prefix back to the bare server item id (series checked first — it's the longer).
std::string JellyfinAdapter::bareId(const std::string &ref) const {
    if (ref.rfind(seriesPrefix_, 0) == 0) return ref.substr(seriesPrefix_.size());
    if (ref.rfind(prefix_, 0) == 0) return ref.substr(prefix_.size());
    return {};
}

std::string JellyfinAdapter::streamUrl(const std::string &itemId) const {
    return base_ + "/Videos/" + urlEncode(itemId) + "/stream?static=true&api_key=" + urlEncode(apiKey_);
}

std::string JellyfinAdapter::posterUrl(const std::string &itemId) const {
    return base_ + "/Items/" + urlEncode(itemId) + "/Images/Primary?api_key=" + urlEncode(apiKey_);
}

Result<std::string> JellyfinAdapter::apiGet(const std::string &pathAndQuery) {
    if (!enabled()) return SourceError::Unsupported;
    // Auth via header; the api_key query is only needed on URLs the player/proxy fetch directly.
    HttpHeaders h{{"X-Emby-Token", apiKey_}, {"Accept", "application/json"}};
    auto resp = http_.get(base_ + pathAndQuery, h);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> JellyfinAdapter::search(const std::string &query, const SearchHints &) {
    std::string path = "/Items?Recursive=true&IncludeItemTypes=Movie,Series"
                       "&Fields=Overview,Genres,ProductionYear,ProviderIds"
                       "&EnableImageTypes=Primary&ImageTypeLimit=1&Limit=60";
    if (!query.empty()) path += "&SearchTerm=" + urlEncode(query);

    auto body = apiGet(path);
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array())
        return std::vector<SearchResult>{};   // empty / unexpected -> degrade

    std::vector<SearchResult> out;
    for (const auto &it : j["Items"]) {
        if (!it.is_object()) continue;
        const std::string itemId = strField(it, "Id");
        const std::string name = strField(it, "Name");
        if (itemId.empty() || name.empty()) continue;
        const std::string type = strField(it, "Type");
        const bool isSeries = (type == "Series");

        SearchResult r;
        r.rawTitle = name;
        r.sourceRef = (isSeries ? seriesPrefix_ : prefix_) + itemId;
        r.isPlayable = !isSeries;
        r.isBrowsable = isSeries;
        if (it.contains("ProductionYear") && it["ProductionYear"].is_number_integer())
            r.year = it["ProductionYear"].get<int>();
        if (const std::string ov = strField(it, "Overview"); !ov.empty()) r.overview = ov;
        if (it.contains("Genres") && it["Genres"].is_array()) {
            std::string csv;
            for (const auto &g : it["Genres"])
                if (g.is_string()) { if (!csv.empty()) csv += ", "; csv += g.get<std::string>(); }
            if (!csv.empty()) r.genresCsv = csv;
        }
        if (it.contains("ProviderIds") && it["ProviderIds"].is_object()) {
            // Jellyfin keys it "Imdb"; accept a couple of casings just in case.
            for (const char *k : {"Imdb", "IMDB", "imdb"}) {
                const std::string v = strField(it["ProviderIds"], k);
                if (!v.empty()) { r.imdbId = v; break; }
            }
        }
        // Only advertise a poster when the server actually has one (avoids 404 placeholders).
        if (it.contains("ImageTags") && it["ImageTags"].is_object() && it["ImageTags"].contains("Primary"))
            r.posterUrl = posterUrl(itemId);
        out.push_back(std::move(r));
    }
    return out;
}

Result<std::vector<SearchResult>> JellyfinAdapter::listTitles(int limit) {
    auto all = search(std::string(), SearchHints{});
    if (!all) return all.error();
    if (limit > 0 && static_cast<int>(all->size()) > limit) all->resize(static_cast<size_t>(limit));
    return all;
}

Result<std::vector<JellyfinAdapter::Episode>> JellyfinAdapter::episodes(const std::string &seriesRef) {
    const std::string seriesId = bareId(seriesRef);
    if (seriesId.empty()) return SourceError::NotFound;
    auto body = apiGet("/Shows/" + urlEncode(seriesId) + "/Episodes?Fields=Overview&Limit=500");
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, false);
    if (!j.is_object() || !j.contains("Items") || !j["Items"].is_array())
        return std::vector<Episode>{};

    std::vector<Episode> out;
    for (const auto &it : j["Items"]) {
        if (!it.is_object()) continue;
        Episode ep;
        ep.id = strField(it, "Id");
        if (ep.id.empty()) continue;
        if (it.contains("ParentIndexNumber") && it["ParentIndexNumber"].is_number_integer())
            ep.season = it["ParentIndexNumber"].get<int>();
        if (it.contains("IndexNumber") && it["IndexNumber"].is_number_integer())
            ep.number = it["IndexNumber"].get<int>();
        ep.title = strField(it, "Name");
        ep.overview = strField(it, "Overview");
        out.push_back(std::move(ep));
    }
    return out;
}

Result<std::vector<MediaOffer>>
JellyfinAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind(prefix_, 0) != 0) return SourceError::NotFound;   // not ours -> let the chain fall through

    std::string itemId;
    if (canonicalId.rfind(seriesPrefix_, 0) == 0) {
        // Series: resolve the requested (season, episode) to a concrete episode item id.
        auto eps = episodes(canonicalId);
        if (!eps) return eps.error();
        const int wantS = season.value_or(1);
        const int wantE = episode.value_or(1);
        const Episode *chosen = nullptr;
        // Prefer an EXACT (season, episode) match. Season 0 is the real Specials folder, NOT a wildcard —
        // matching it loosely could resolve S1E2 to a Specials episode #2. Only if no exact season match
        // exists do we fall back to episode-number-only (server that didn't number its seasons).
        for (const auto &ep : *eps)
            if (ep.season == wantS && ep.number == wantE) { chosen = &ep; break; }
        if (!chosen)
            for (const auto &ep : *eps)
                if (ep.number == wantE) { chosen = &ep; break; }
        if (!chosen) return SourceError::NotFound;
        itemId = chosen->id;
    } else {
        itemId = bareId(canonicalId);   // movie
    }
    if (itemId.empty()) return SourceError::NotFound;

    MediaOffer o;
    o.id = "jellyfin:" + itemId;
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.container = "";                  // direct stream; container negotiated by the player
    o.streamRef = streamUrl(itemId);   // self-contained URL (carries api_key)
    o.sourceRef = canonicalId;
    fillTracks(o, itemId);             // audio tracks + external subtitle URLs (best effort)
    return std::vector<MediaOffer>{o};
}

void JellyfinAdapter::fillTracks(MediaOffer &o, const std::string &itemId) {
    auto body = apiGet("/Items?Ids=" + urlEncode(itemId) + "&Fields=MediaStreams");
    if (!body) return;
    const json doc = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("Items") || !doc["Items"].is_array() || doc["Items"].empty()) return;
    const json &item = doc["Items"][0];
    if (!item.is_object() || !item.contains("MediaStreams") || !item["MediaStreams"].is_array()) return;
    for (const auto &ms : item["MediaStreams"]) {
        if (!ms.is_object()) continue;
        const std::string type = strField(ms, "Type");
        const int index = (ms.contains("Index") && ms["Index"].is_number_integer()) ? ms["Index"].get<int>() : -1;
        if (type == "Audio") {
            AudioTrack a;
            a.id = std::to_string(index);
            a.lang = strField(ms, "Language");
            a.studio = strField(ms, "DisplayTitle");   // e.g. "Russian DTS 5.1"
            if (index >= 0) a.trackIndex = index;
            o.audio.push_back(std::move(a));
        } else if (type == "Subtitle") {
            const bool ext = ms.contains("IsExternal") && ms["IsExternal"].is_boolean() && ms["IsExternal"].get<bool>();
            if (!ext || index < 0) continue;            // embedded subs travel inside the direct stream
            // Jellyfin's Stream.{format} segment wants a delivery FORMAT, not the raw codec name —
            // map the common subtitle codecs to a fetchable extension (default to vtt, which Jellyfin
            // can always transcode to).
            std::string codec = strField(ms, "Codec");
            std::string fmt = "vtt";
            if (codec == "subrip" || codec == "srt") fmt = "srt";
            else if (codec == "ass" || codec == "ssa") fmt = "ass";
            else if (codec == "webvtt" || codec == "vtt") fmt = "vtt";
            o.subtitleUrls.push_back(base_ + "/Videos/" + urlEncode(itemId) + "/" + urlEncode(itemId) +
                                     "/Subtitles/" + std::to_string(index) + "/0/Stream." + fmt +
                                     "?api_key=" + urlEncode(apiKey_));
        }
    }
}

Result<ResolvedStream> JellyfinAdapter::resolveStream(const MediaOffer &offer) {
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;       // Jellyfin direct-stream URLs don't expire (static=true)
        rs.expiresAtMs = std::nullopt;
        return rs;
    }
    // Late binding: re-derive from the node ref if a bare offer was passed.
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
