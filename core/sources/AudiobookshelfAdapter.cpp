#include "AudiobookshelfAdapter.h"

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
    if (!o.is_object() || !o.contains(k)) return {};
    const json &v = o[k];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    return {};
}

// Catalog ids are the bare item id with our prefix: "abs_<itemId>". Strip it back to the server item id.
std::string bareItem(const std::string &ref) {
    const std::string p = "abs_";
    return ref.rfind(p, 0) == 0 ? ref.substr(p.size()) : std::string();
}

} // namespace

AudiobookshelfAdapter::AudiobookshelfAdapter(IHttpClient &http, std::string baseUrl, std::string token)
    : http_(http), base_(std::move(baseUrl)), token_(std::move(token)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

std::string AudiobookshelfAdapter::streamUrl(const std::string &itemId, const std::string &ino) const {
    // Self-contained: the token rides in the query so the player can fetch the file directly.
    return base_ + "/api/items/" + urlEncode(itemId) + "/file/" + urlEncode(ino) + "?token=" + urlEncode(token_);
}

std::string AudiobookshelfAdapter::coverUrl(const std::string &itemId) const {
    return base_ + "/api/items/" + urlEncode(itemId) + "/cover?token=" + urlEncode(token_);
}

Result<std::string> AudiobookshelfAdapter::apiGet(const std::string &pathAndQuery) {
    if (!enabled()) return SourceError::Unsupported;
    // Auth via the Bearer header; the ?token= query is only needed on URLs the player fetches directly.
    HttpHeaders h{{"Authorization", "Bearer " + token_}, {"Accept", "application/json"}};
    auto resp = http_.get(base_ + pathAndQuery, h);
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> AudiobookshelfAdapter::listTitles(int limit) {
    auto libBody = apiGet("/api/libraries");
    if (!libBody) return libBody.error();
    const json libDoc = json::parse(*libBody, nullptr, /*allow_exceptions=*/false);
    std::vector<SearchResult> out;
    const int cap = limit > 0 ? limit : 500;
    if (!libDoc.is_object() || !libDoc.contains("libraries") || !libDoc["libraries"].is_array())
        return out;   // empty / unexpected -> degrade

    for (const auto &lib : libDoc["libraries"]) {
        if (!lib.is_object()) continue;
        if (strField(lib, "mediaType") != "book") continue;   // only book libraries hold audiobooks
        const std::string libId = strField(lib, "id");
        if (libId.empty()) continue;

        auto itemsBody = apiGet("/api/libraries/" + urlEncode(libId) + "/items");
        if (!itemsBody) return itemsBody.error();
        const json itemsDoc = json::parse(*itemsBody, nullptr, false);
        if (!itemsDoc.is_object() || !itemsDoc.contains("results") || !itemsDoc["results"].is_array())
            continue;

        for (const auto &it : itemsDoc["results"]) {
            if (static_cast<int>(out.size()) >= cap) return out;   // bounded by limit total
            if (!it.is_object()) continue;
            const std::string itemId = strField(it, "id");
            if (itemId.empty()) continue;
            const json &media = (it.contains("media") && it["media"].is_object()) ? it["media"] : json();
            const json &meta = (media.is_object() && media.contains("metadata") && media["metadata"].is_object())
                                   ? media["metadata"] : json();
            const std::string title = strField(meta, "title");
            if (title.empty()) continue;

            SearchResult sr;
            sr.rawTitle = title;
            sr.sourceRef = "abs_" + itemId;
            sr.isBrowsable = true;            // album-like "series" card with a track list
            sr.year = 0;
            if (const std::string author = strField(meta, "authorName"); !author.empty())
                sr.overview = author;         // shown as the card subtitle
            if (media.is_object()) {
                if (const std::string cover = strField(media, "coverPath"); !cover.empty())
                    sr.posterUrl = coverUrl(itemId);
            }
            out.push_back(std::move(sr));
        }
    }
    return out;
}

Result<std::vector<SearchResult>> AudiobookshelfAdapter::search(const std::string &query, const SearchHints &) {
    auto all = listTitles(0);
    if (!all) return all.error();
    if (query.empty()) return all;
    // Audiobookshelf's library item listing is small enough to filter client-side; keep parity with the
    // album projection (a free-text query narrows the same browsable cards by title/author substring).
    std::string needle = query;
    for (char &c : needle) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    auto contains = [&](const std::string &hay) {
        std::string h = hay;
        for (char &c : h) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return h.find(needle) != std::string::npos;
    };
    std::vector<SearchResult> out;
    for (auto &sr : *all)
        if (contains(sr.rawTitle) || (sr.overview && contains(*sr.overview))) out.push_back(std::move(sr));
    return out;
}

Result<std::vector<AudiobookshelfAdapter::Track>> AudiobookshelfAdapter::tracks(const std::string &itemRef) {
    const std::string itemId = bareItem(itemRef);
    if (itemId.empty()) return SourceError::NotFound;
    auto body = apiGet("/api/items/" + urlEncode(itemId));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    std::vector<Track> out;
    const json &media = (doc.is_object() && doc.contains("media") && doc["media"].is_object()) ? doc["media"] : json();
    if (media.is_object() && media.contains("audioFiles") && media["audioFiles"].is_array()) {
        int idx = 0;
        for (const auto &af : media["audioFiles"]) {
            if (!af.is_object()) continue;
            Track t;
            t.id = strField(af, "ino");
            if (t.id.empty()) continue;
            // Number positionally 1..N (ignore the server's `index`): the catalog episode `n` is this
            // number AND getOffers selects by it, so a partially-populated or duplicate `index` from the
            // server can never make a file collide-and-hide behind another (review: ABS track unreachable).
            t.number = ++idx;
            const json &fmeta = (af.contains("metadata") && af["metadata"].is_object()) ? af["metadata"] : json();
            t.title = strField(fmeta, "filename");
            out.push_back(std::move(t));
        }
    }
    return out;
}

Result<std::vector<MediaOffer>>
AudiobookshelfAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("abs_", 0) != 0) return SourceError::NotFound;   // not ours -> let the chain fall through
    const std::string itemId = bareItem(canonicalId);
    if (itemId.empty()) return SourceError::NotFound;

    auto ts = tracks(canonicalId);
    if (!ts) return ts.error();
    const int wantE = episode.value_or(1);
    const Track *chosen = nullptr;
    for (const auto &t : *ts) if (t.number == wantE) { chosen = &t; break; }
    if (!chosen)   // fall back to positional
        for (size_t i = 0; i < ts->size(); ++i) if (static_cast<int>(i) + 1 == wantE) { chosen = &(*ts)[i]; break; }
    if (!chosen) return SourceError::NotFound;

    MediaOffer o;
    o.id = "audiobookshelf:" + itemId + ":" + chosen->id;
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.streamRef = streamUrl(itemId, chosen->id);   // self-contained (token in query)
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> AudiobookshelfAdapter::resolveStream(const MediaOffer &offer) {
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;       // token-bearing file URL doesn't expire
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
