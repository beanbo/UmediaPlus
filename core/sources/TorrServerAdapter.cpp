#include "TorrServerAdapter.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>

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

bool isVideoPath(const std::string &p) {
    std::string ext;
    if (auto dot = p.find_last_of('.'); dot != std::string::npos)
        for (size_t i = dot; i < p.size(); ++i) ext += static_cast<char>(std::tolower((unsigned char)p[i]));
    static const std::array<const char *, 8> v = {".mkv", ".mp4", ".avi", ".ts", ".webm", ".mov", ".m4v", ".mpg"};
    for (const char *e : v) if (ext == e) return true;
    return false;
}

std::string baseName(const std::string &path) {
    auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string containerOf(const std::string &path) {
    if (auto d = path.find_last_of('.'); d != std::string::npos) {
        std::string ext;
        for (size_t i = d + 1; i < path.size(); ++i) ext += static_cast<char>(std::tolower((unsigned char)path[i]));
        return ext;
    }
    return "file";
}

// hash from a catalog id (accepts "torr_<hash>" or a bare hash).
std::string hashOf(const std::string &id) {
    const std::string pfx = "torr_";
    return id.rfind(pfx, 0) == 0 ? id.substr(pfx.size()) : id;
}

std::string strField(const json &o, const char *k) {
    return (o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : std::string();
}

// --- Torznab (Jackett/Prowlarr) RSS parsing ------------------------------------------------------
// A tiny tag/attr scanner — Torznab is flat XML; we only need title/link/seeders per <item>.
std::string xmlUnescape(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        if (s[i] == '&') {
            if (s.compare(i, 5, "&amp;") == 0)  { out += '&';  i += 5; continue; }
            if (s.compare(i, 4, "&lt;") == 0)   { out += '<';  i += 4; continue; }
            if (s.compare(i, 4, "&gt;") == 0)   { out += '>';  i += 4; continue; }
            if (s.compare(i, 6, "&quot;") == 0) { out += '"';  i += 6; continue; }
            if (s.compare(i, 6, "&apos;") == 0) { out += '\''; i += 6; continue; }
        }
        out += s[i++];
    }
    return out;
}

std::string stripCdata(std::string v) {
    if (auto p = v.find("<![CDATA["); p != std::string::npos) {
        v.erase(p, 9);
        if (auto q = v.find("]]>"); q != std::string::npos) v.erase(q, 3);
    }
    return v;
}

std::string tagContent(const std::string &s, const std::string &tag) {
    const std::string open = "<" + tag, close = "</" + tag + ">";
    auto a = s.find(open);
    if (a == std::string::npos) return {};
    auto gt = s.find('>', a);
    if (gt == std::string::npos) return {};
    auto b = s.find(close, gt + 1);
    if (b == std::string::npos) return {};
    return xmlUnescape(stripCdata(s.substr(gt + 1, b - gt - 1)));
}

// value of <torznab:attr name="NAME" value="VALUE"/>
std::string torznabAttr(const std::string &s, const std::string &name) {
    const std::string needle = "name=\"" + name + "\"";
    auto p = s.find(needle);
    if (p == std::string::npos) return {};
    auto v = s.find("value=\"", p);
    if (v == std::string::npos) return {};
    v += 7;
    auto e = s.find('"', v);
    return e == std::string::npos ? std::string() : xmlUnescape(s.substr(v, e - v));
}

std::string enclosureUrl(const std::string &s) {
    auto p = s.find("<enclosure");
    if (p == std::string::npos) return {};
    auto u = s.find("url=\"", p);
    if (u == std::string::npos) return {};
    u += 5;
    auto e = s.find('"', u);
    return e == std::string::npos ? std::string() : xmlUnescape(s.substr(u, e - u));
}

struct TzCand { std::string title, link; long long seeders = 0; long long sizeBytes = 0; };

std::vector<TzCand> parseTorznab(const std::string &xml) {
    std::vector<TzCand> out;
    for (size_t pos = 0;;) {
        auto is = xml.find("<item", pos);
        if (is == std::string::npos) break;
        auto ie = xml.find("</item>", is);
        if (ie == std::string::npos) break;
        const std::string item = xml.substr(is, ie - is);
        pos = ie + 7;
        TzCand c;
        c.title = tagContent(item, "title");
        // Prefer a usable link: torznab magneturl attr -> <enclosure url> -> <link> (magnet/http).
        c.link = torznabAttr(item, "magneturl");
        if (c.link.empty()) c.link = enclosureUrl(item);
        if (c.link.empty()) {
            const std::string l = tagContent(item, "link");
            if (l.rfind("magnet:", 0) == 0 || l.rfind("http", 0) == 0) c.link = l;
        }
        if (const std::string se = torznabAttr(item, "seeders"); !se.empty())
            try { c.seeders = std::stoll(se); } catch (...) {}
        // Release size: the torznab "size" attr, else the RSS <size> tag — shown in the source picker
        // so the user can tell a 700 MB rip from a 40 GB remux before committing to it.
        if (const std::string sz = torznabAttr(item, "size"); !sz.empty())
            try { c.sizeBytes = std::stoll(sz); } catch (...) {}
        if (c.sizeBytes == 0)
            if (const std::string sz = tagContent(item, "size"); !sz.empty())
                try { c.sizeBytes = std::stoll(sz); } catch (...) {}
        if (!c.link.empty()) out.push_back(std::move(c));
    }
    return out;
}

} // namespace

TorrServerAdapter::TorrServerAdapter(IHttpClient &http, std::string baseUrl)
    : http_(http), base_(std::move(baseUrl)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

Result<std::string> TorrServerAdapter::torrentsAction(const std::string &jsonBody) {
    auto resp = http_.post(base_ + "/torrents", jsonBody, "application/json");
    if (!resp) return resp.error();
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    return resp->body;
}

Result<std::vector<SearchResult>> TorrServerAdapter::listTitles() {
    auto body = torrentsAction(R"({"action":"list"})");
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, /*allow_exceptions=*/false);
    std::vector<SearchResult> out;
    if (!j.is_array()) return out;   // empty / unexpected -> no titles (degrade, not crash)
    for (const auto &t : j) {
        if (!t.is_object()) continue;
        const std::string hash = strField(t, "hash");
        if (hash.empty()) continue;
        std::string title = strField(t, "title");
        if (title.empty()) title = strField(t, "name");
        if (title.empty()) title = hash.substr(0, 8);
        SearchResult r;
        r.rawTitle = title;
        r.sourceRef = "torr_" + hash;
        r.isPlayable = true;
        if (const std::string p = strField(t, "poster"); !p.empty()) r.posterUrl = p;
        out.push_back(std::move(r));
    }
    return out;
}

Result<std::vector<SearchResult>> TorrServerAdapter::search(const std::string &query, const SearchHints &) {
    auto all = listTitles();
    if (!all) return all.error();
    std::string q;
    for (unsigned char c : query) q += static_cast<char>(std::tolower(c));
    if (q.empty()) return all;
    std::vector<SearchResult> out;
    for (auto &r : *all) {
        std::string t;
        for (unsigned char c : r.rawTitle) t += static_cast<char>(std::tolower(c));
        if (t.find(q) != std::string::npos) out.push_back(r);
    }
    return out;
}

Result<std::vector<MediaOffer>>
TorrServerAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    const std::string hash = hashOf(canonicalId);
    if (hash.empty()) return SourceError::NotFound;

    json req = {{"action", "get"}, {"hash", hash}};
    auto body = torrentsAction(req.dump());
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, false);
    if (!j.is_object() || !j.contains("file_stats") || !j["file_stats"].is_array())
        return SourceError::NotFound;

    // Pick the requested episode among the video files (sorted by path), else the largest video file.
    struct F { int id; std::string path; long long len; };
    std::vector<F> vids;
    for (const auto &f : j["file_stats"]) {
        if (!f.is_object()) continue;
        const std::string path = strField(f, "path");
        if (!isVideoPath(path)) continue;
        F entry;
        entry.id = f.value("id", 0);
        entry.path = path;
        entry.len = f.value("length", 0LL);
        vids.push_back(std::move(entry));
    }
    if (vids.empty()) return SourceError::NotFound;
    std::sort(vids.begin(), vids.end(), [](const F &a, const F &b) { return a.path < b.path; });

    const F *chosen = nullptr;
    // BY NAME first. Position in a sorted list only equals episode number in the lucky case of a
    // single clean season: a "S1-S15" pack, a bonus/sample file, or a stray "Extras" folder shifts
    // everything by one and silently plays the wrong episode. Release names carry the numbers —
    // "S06E01", "S6E1" (this very show), "6x01", or a bare "E01"/"01" when the season is a folder.
    if (episode && *episode >= 1) {
        auto digitsAt = [](const std::string &s, size_t i, int &out) {
            size_t j = i;
            int v = 0;
            while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j])) && j - i < 3)
                v = v * 10 + (s[j++] - '0');
            if (j == i) return size_t(0);
            out = v;
            return j - i;
        };
        for (const auto &f : vids) {
            std::string name = baseName(f.path);
            std::transform(name.begin(), name.end(), name.begin(),
                           [](unsigned char ch) { return char(std::tolower(ch)); });
            for (size_t i = 0; i + 1 < name.size() && !chosen; ++i) {
                int s = 0, e = 0;
                size_t n = 0;
                if (name[i] == 's' && (n = digitsAt(name, i + 1, s)) > 0) {
                    size_t k = i + 1 + n;
                    if (k < name.size() && (name[k] == 'e' || name[k] == 'x')
                        && digitsAt(name, k + 1, e) > 0
                        && (!season || *season <= 0 || s == *season) && e == *episode)
                        chosen = &f;
                }
            }
        }
    }
    if (!chosen && episode && *episode >= 1 && static_cast<size_t>(*episode) <= vids.size())
        chosen = &vids[*episode - 1];                       // multi-file torrent (e.g. a season)
    if (!chosen)
        chosen = &*std::max_element(vids.begin(), vids.end(),
                                    [](const F &a, const F &b) { return a.len < b.len; });

    MediaOffer o;
    o.id = "torrserver:" + hash + ":" + std::to_string(chosen->id);
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "auto";
    o.container = containerOf(chosen->path);
    o.streamRef = streamUrl(hash, chosen->id, chosen->path);
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<std::vector<TorrServerAdapter::FileInfo>> TorrServerAdapter::listFiles(const std::string &hashOrRef) {
    const std::string hash = hashOf(hashOrRef);
    if (hash.empty()) return SourceError::NotFound;
    auto body = torrentsAction(json{{"action", "get"}, {"hash", hash}}.dump());
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, false);
    if (!j.is_object() || !j.contains("file_stats") || !j["file_stats"].is_array() || j["file_stats"].empty())
        return SourceError::NotFound;   // metadata not here yet (or an unknown hash)
    std::vector<FileInfo> out;
    for (const auto &f : j["file_stats"]) {
        if (!f.is_object()) continue;
        FileInfo fi;
        fi.id = f.value("id", 0);
        fi.path = strField(f, "path");
        fi.length = f.value("length", 0LL);
        if (!fi.path.empty()) out.push_back(std::move(fi));
    }
    if (out.empty()) return SourceError::NotFound;
    return out;
}

std::string TorrServerAdapter::streamUrl(const std::string &hashOrRef, int fileId, const std::string &path) const {
    return base_ + "/stream/" + urlEncode(baseName(path)) + "?link=" + hashOf(hashOrRef)
           + "&index=" + std::to_string(fileId) + "&play";
}

Result<bool> TorrServerAdapter::drop(const std::string &hashOrRef) {
    const std::string hash = hashOf(hashOrRef);
    if (hash.empty()) return SourceError::NotFound;
    auto body = torrentsAction(json{{"action", "rem"}, {"hash", hash}}.dump());
    if (!body) return body.error();
    return true;
}

void TorrServerAdapter::setTorznab(std::string url, std::string apiKey) {
    // Repair the endpoint Jackett's own UI shows. Its torznab handler lives at .../torznab/api, but
    // the path copied out of the web UI ends at .../torznab/ — and that bare form answers 200 with an
    // EMPTY feed rather than an error. The failure is therefore invisible: searchCandidates() parses
    // zero <item>s, /api/altsources reports "empty", and that is indistinguishable from an indexer
    // that genuinely has no releases. It shipped that way for weeks (tools/start-umediaplus.ps1 built
    // the bare form; _gw_run.log 2026-08-09 shows the gateway accepting it). Normalising here means a
    // wrong URL from ANY source — launcher, .env, a hand-set UMP_TORZNAB_URL — can no longer switch
    // torrent search off silently. Only the query-less Jackett shape is touched; anything else
    // (Prowlarr paths, an URL that already carries ?t=...) is left exactly as given.
    if (url.find('?') == std::string::npos) {
        size_t end = url.size();
        while (end > 0 && url[end - 1] == '/') --end;          // tolerate any number of trailing slashes
        constexpr size_t kTzLen = 8;                            // strlen("/torznab")
        if (end >= kTzLen && url.compare(end - kTzLen, kTzLen, "/torznab") == 0) {
            url.resize(end);
            url += "/api";
        }
    }
    torznabUrl_ = std::move(url);
    torznabKey_ = std::move(apiKey);
}

Result<std::vector<TorrServerAdapter::Candidate>>
TorrServerAdapter::searchCandidates(const std::string &query, std::optional<int> year) {
    if (torznabUrl_.empty()) return SourceError::Unsupported;
    if (query.empty()) return SourceError::NotFound;
    std::string q = query;
    if (year && *year > 0) q += " " + std::to_string(*year);
    std::string url = torznabUrl_;
    url += (url.find('?') == std::string::npos ? '?' : '&');
    url += "t=search&q=" + urlEncode(q);
    if (!torznabKey_.empty()) url += "&apikey=" + urlEncode(torznabKey_);

    auto resp = http_.get(url, {});
    if (!resp) return resp.error();
    // The caller has to be able to tell "the indexer is not answering" from "there is nothing to
    // find" — collapsing both into one error is what made the player say «ничего не нашлось» for a
    // whole evening while Jackett was simply dead. Rate limiting and auth failures get their own
    // codes so the UI can word them honestly.
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;
    // Torznab reports indexer-side failures INSIDE a 200 body ("<error code="..." description=...>").
    // Parsed naively that is zero rows, i.e. indistinguishable from an empty result set.
    if (const auto errPos = resp->body.find("<error "); errPos != std::string::npos) {
        const auto codePos = resp->body.find("code=\"", errPos);
        const int code = codePos == std::string::npos ? 0 : std::atoi(resp->body.c_str() + codePos + 6);
        if (code == 500) return SourceError::RateLimited;
        if (code == 100 || code == 101 || code == 102 || code == 910) return SourceError::Blocked;
        return SourceError::Parse;
    }

    auto cands = parseTorznab(resp->body);
    // NOTE: empty stays NotFound on purpose — searchAndAdd() and torznabResolve() both read it that
    // way, and "nothing matched" genuinely is a not-found, not a failure.
    if (cands.empty()) return SourceError::NotFound;
    // Most-seeded first (best chance of a fast, complete stream).
    std::stable_sort(cands.begin(), cands.end(),
                     [](const TzCand &a, const TzCand &b) { return a.seeders > b.seeders; });
    std::vector<Candidate> out;
    out.reserve(cands.size());
    for (auto &c : cands)
        out.push_back(Candidate{ std::move(c.title), std::move(c.link), c.seeders, c.sizeBytes });
    return out;
}

Result<std::string> TorrServerAdapter::addByLink(const std::string &link, const std::string &title) {
    if (link.empty()) return SourceError::NotFound;
    const json add = {{"action", "add"}, {"link", link}, {"title", title}, {"save_to_db", true}};
    auto body = torrentsAction(add.dump());
    if (!body) return body.error();
    const json j = json::parse(*body, nullptr, false);
    const std::string hash = j.is_object() ? strField(j, "hash") : std::string();
    if (hash.empty()) return SourceError::Parse;
    return std::string("torr_") + hash;
}

Result<std::string> TorrServerAdapter::searchAndAdd(const std::string &query, std::optional<int> year) {
    auto cands = searchCandidates(query, year);
    if (!cands) return cands.error();
    for (const auto &c : *cands)
        if (auto ref = addByLink(c.link, c.title))
            return *ref;
    return SourceError::NotFound;
}

Result<ResolvedStream> TorrServerAdapter::resolveStream(const MediaOffer &offer) {
    if (offer.streamRef.empty()) {
        // re-derive from the node ref (late binding) if a bare offer was passed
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
    ResolvedStream rs;
    rs.url = offer.streamRef;     // TorrServer streams directly over HTTP; no token/expiry
    rs.expiresAtMs = std::nullopt;
    return rs;
}

} // namespace ump
