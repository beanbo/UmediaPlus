#include "XtreamAdapter.h"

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

// Xtream panels are inconsistent: numbers arrive as ints OR strings. Read either as a string.
std::string strField(const json &o, const char *k) {
    if (!o.is_object() || !o.contains(k)) return {};
    const json &v = o[k];
    if (v.is_string()) return v.get<std::string>();
    if (v.is_number_integer()) return std::to_string(v.get<long long>());
    if (v.is_number_float()) return std::to_string(v.get<long long>());
    return {};
}

std::optional<int> intField(const json &o, const char *k) {
    if (!o.is_object() || !o.contains(k)) return std::nullopt;
    const json &v = o[k];
    if (v.is_number_integer()) return v.get<int>();
    if (v.is_string()) { try { return std::stoi(v.get<std::string>()); } catch (...) { return std::nullopt; } }
    return std::nullopt;
}

// Year from an explicit field, else parsed from a leading "YYYY" / "(YYYY)" in a release-date string.
std::optional<int> yearOf(const json &o) {
    if (auto y = intField(o, "year")) if (*y > 1800 && *y < 3000) return y;
    for (const char *k : {"releaseDate", "release_date", "releasedate"}) {
        const std::string s = strField(o, k);
        for (size_t i = 0; i + 4 <= s.size(); ++i)
            if (std::isdigit((unsigned char)s[i]) && s.substr(i, 4).find_first_not_of("0123456789") == std::string::npos) {
                try { int y = std::stoi(s.substr(i, 4)); if (y > 1800 && y < 3000) return y; } catch (...) {}
                break;
            }
    }
    return std::nullopt;
}

std::string defaultExt(const std::string &ext) { return ext.empty() ? std::string("mp4") : ext; }

} // namespace

XtreamAdapter::XtreamAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass)
    : http_(http), base_(std::move(baseUrl)), user_(std::move(user)), pass_(std::move(pass)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

std::string XtreamAdapter::movieUrl(const std::string &streamId, const std::string &ext) const {
    return base_ + "/movie/" + urlEncode(user_) + "/" + urlEncode(pass_) + "/" + urlEncode(streamId) + "." + defaultExt(ext);
}
std::string XtreamAdapter::seriesEpisodeUrl(const std::string &episodeId, const std::string &ext) const {
    return base_ + "/series/" + urlEncode(user_) + "/" + urlEncode(pass_) + "/" + urlEncode(episodeId) + "." + defaultExt(ext);
}

Result<std::string> XtreamAdapter::apiGet(const std::string &action, const std::string &extra) {
    if (!enabled()) return SourceError::Unsupported;
    std::string url = base_ + "/player_api.php?username=" + urlEncode(user_) + "&password=" + urlEncode(pass_)
                    + "&action=" + action + extra;
    auto resp = http_.get(url, {{"Accept", "application/json"}});
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> XtreamAdapter::listTitles(int limit) {
    if (!enabled()) return SourceError::Unsupported;
    const int cap = limit > 0 ? limit : 60;
    std::vector<SearchResult> out;

    // VOD movies: directly-playable. The id carries the container ext so getOffers needs no extra fetch.
    // This is the primary call — a transport error here (panel down / auth rejected / rate-limited) is
    // propagated; a series-only failure below is tolerated (we still return the movies we got).
    auto vod = apiGet("get_vod_streams");
    if (!vod) return vod.error();
    {
        const json arr = json::parse(*vod, nullptr, /*allow_exceptions=*/false);
        if (arr.is_array())
            for (const auto &m : arr) {
                if (static_cast<int>(out.size()) >= cap) break;
                if (!m.is_object()) continue;
                const std::string sid = strField(m, "stream_id");
                const std::string name = strField(m, "name");
                if (sid.empty() || name.empty()) continue;
                SearchResult sr;
                sr.rawTitle = name;
                sr.sourceRef = "xtream_" + sid + "." + defaultExt(strField(m, "container_extension"));
                sr.isPlayable = true;
                sr.year = yearOf(m);
                if (const std::string ic = strField(m, "stream_icon"); !ic.empty()) sr.posterUrl = ic;
                if (const std::string g = strField(m, "genre"); !g.empty()) sr.genresCsv = g;
                out.push_back(std::move(sr));
            }
    }
    // Series: browsable nodes whose episode tree the gateway walks via episodes().
    if (auto body = apiGet("get_series")) {
        const json arr = json::parse(*body, nullptr, false);
        if (arr.is_array())
            for (const auto &s : arr) {
                if (static_cast<int>(out.size()) >= cap) break;
                if (!s.is_object()) continue;
                const std::string sid = strField(s, "series_id");
                const std::string name = strField(s, "name");
                if (sid.empty() || name.empty()) continue;
                SearchResult sr;
                sr.rawTitle = name;
                sr.sourceRef = "xtream_series_" + sid;
                sr.isBrowsable = true;
                sr.year = yearOf(s);
                if (const std::string ic = strField(s, "cover"); !ic.empty()) sr.posterUrl = ic;
                if (const std::string g = strField(s, "genre"); !g.empty()) sr.genresCsv = g;
                if (const std::string p = strField(s, "plot"); !p.empty()) sr.overview = p;
                out.push_back(std::move(sr));
            }
    }
    return out;
}

Result<std::vector<SearchResult>> XtreamAdapter::search(const std::string &query, const SearchHints &) {
    auto all = listTitles(0);
    if (!all) return all.error();
    if (query.empty()) return all;
    std::string nq = query;
    std::transform(nq.begin(), nq.end(), nq.begin(), [](unsigned char c) { return std::tolower(c); });
    std::vector<SearchResult> out;
    for (auto &r : *all) {
        std::string t = r.rawTitle;
        std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return std::tolower(c); });
        if (t.find(nq) != std::string::npos) out.push_back(std::move(r));
    }
    return out;
}

std::string XtreamAdapter::liveUrl(const std::string &streamId) const {
    // Classic Xtream live path; .ts is the raw MPEG-TS stream libVLC plays natively.
    return base_ + "/live/" + urlEncode(user_) + "/" + urlEncode(pass_) + "/" + urlEncode(streamId) + ".ts";
}

Result<std::vector<XtreamAdapter::Channel>> XtreamAdapter::listChannels(int limit) {
    auto body = apiGet("get_live_streams");
    if (!body) return body.error();
    const json arr = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    std::vector<Channel> out;
    if (!arr.is_array()) return out;
    const int cap = limit > 0 ? limit : 300;
    for (const auto &c : arr) {
        if (static_cast<int>(out.size()) >= cap) break;
        if (!c.is_object()) continue;
        const std::string sid = strField(c, "stream_id");
        const std::string name = strField(c, "name");
        if (sid.empty() || name.empty()) continue;
        Channel ch;
        ch.id = sid;
        ch.name = name;
        ch.logo = strField(c, "stream_icon");
        ch.group = strField(c, "category_id");   // numeric id; the panel's category name needs get_live_categories
        ch.url = liveUrl(sid);
        out.push_back(std::move(ch));
    }
    return out;
}

Result<std::vector<XtreamAdapter::Episode>> XtreamAdapter::episodes(const std::string &seriesRef) {
    const std::string sp = "xtream_series_";
    if (seriesRef.rfind(sp, 0) != 0) return SourceError::NotFound;
    const std::string sid = seriesRef.substr(sp.size());
    auto body = apiGet("get_series_info", "&series_id=" + urlEncode(sid));
    if (!body) return body.error();
    const json doc = json::parse(*body, nullptr, false);
    std::vector<Episode> out;
    if (!doc.is_object() || !doc.contains("episodes") || !doc["episodes"].is_object()) return out;
    for (const auto &[seasonKey, eps] : doc["episodes"].items()) {
        if (!eps.is_array()) continue;
        int seasonNum = 1;
        try { seasonNum = std::stoi(seasonKey); } catch (...) {}
        for (const auto &e : eps) {
            if (!e.is_object()) continue;
            Episode ep;
            ep.id = strField(e, "id");
            if (ep.id.empty()) continue;
            ep.season = intField(e, "season").value_or(seasonNum);
            ep.number = intField(e, "episode_num").value_or(static_cast<int>(out.size()) + 1);
            ep.title = strField(e, "title");
            ep.ext = defaultExt(strField(e, "container_extension"));
            out.push_back(std::move(ep));
        }
    }
    return out;
}

Result<std::vector<MediaOffer>>
XtreamAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("xtream_", 0) != 0) return SourceError::NotFound;   // not ours -> chain continues

    std::string streamRef;
    if (canonicalId.rfind("xtream_series_", 0) == 0) {
        auto eps = episodes(canonicalId);
        if (!eps) return eps.error();
        const int wantS = season.value_or(1);
        const int wantE = episode.value_or(1);
        const Episode *chosen = nullptr;
        for (const auto &ep : *eps) if (ep.season == wantS && ep.number == wantE) { chosen = &ep; break; }
        if (!chosen)   // no exact season match -> fall back to episode-number-only
            for (const auto &ep : *eps) if (ep.number == wantE) { chosen = &ep; break; }
        if (!chosen) return SourceError::NotFound;
        streamRef = seriesEpisodeUrl(chosen->id, chosen->ext);
    } else {
        // Movie id encodes "xtream_<stream_id>.<ext>" — split off the trailing extension.
        const std::string body = canonicalId.substr(std::string("xtream_").size());
        const auto dot = body.find_last_of('.');
        const std::string sid = (dot == std::string::npos) ? body : body.substr(0, dot);
        const std::string ext = (dot == std::string::npos) ? std::string() : body.substr(dot + 1);
        if (sid.empty()) return SourceError::NotFound;
        streamRef = movieUrl(sid, ext);
    }

    MediaOffer o;
    o.id = "xtream:" + canonicalId;
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.streamRef = streamRef;       // self-contained URL (auth embedded in the path)
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> XtreamAdapter::resolveStream(const MediaOffer &offer) {
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;       // Xtream URLs don't expire (auth is in the path)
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
