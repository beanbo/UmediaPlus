#include "WebDavAdapter.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace ump {
namespace {

// Percent-decode an href so a displayed title reads "My Movie", not "My%20Movie". Tolerant: a stray '%'
// without two hex digits is kept verbatim.
int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::string urlDecode(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = hexVal(s[i + 1]), lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0) { out += static_cast<char>((hi << 4) | lo); i += 2; continue; }
        }
        if (s[i] == '+') out += ' ';
        else out += s[i];
    }
    return out;
}

// Hex-encode a string into a stable, prefix-safe id token (only [0-9a-f]) so getOffers can recover the
// exact href. Reversible via hexDecode — no percent signs or path separators to collide with the prefix.
std::string hexEncode(const std::string &s) {
    static const char *hex = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) { out += hex[c >> 4]; out += hex[c & 0x0F]; }
    return out;
}

std::string hexDecode(const std::string &s) {
    std::string out;
    out.reserve(s.size() / 2);
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        int hi = hexVal(s[i]), lo = hexVal(s[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out += static_cast<char>((hi << 4) | lo);
    }
    return out;
}

// Percent-encode a URL userinfo component (RFC 3986 unreserved kept; everything else %XX) so a user or
// password containing '@', ':', '/', etc. can be embedded in the authority without breaking the URL.
std::string userinfoEncode(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
        else { out += '%'; out += hex[c >> 4]; out += hex[c & 0x0F]; }
    }
    return out;
}

// Splice "user:pass@" into the authority of an absolute http(s) URL so libVLC authenticates the stream
// fetch directly (the player can't attach an arbitrary Authorization header). Mirrors how the Subsonic
// source carries credentials in the URL; over the LAN to the owner's own client, same trust model.
std::string urlWithUserinfo(const std::string &url, const std::string &user, const std::string &pass) {
    const size_t s = url.find("://");
    if (s == std::string::npos || user.empty()) return url;
    const size_t a = s + 3;
    return url.substr(0, a) + userinfoEncode(user) + ":" + userinfoEncode(pass) + "@" + url.substr(a);
}

// Minimal RFC 4648 base64 (no dependency) — used to build the Basic-auth credential.
std::string base64(const std::string &in) {
    static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                     (static_cast<unsigned char>(in[i + 1]) << 8) |
                     static_cast<unsigned char>(in[i + 2]);
        out += tbl[(v >> 18) & 0x3F]; out += tbl[(v >> 12) & 0x3F];
        out += tbl[(v >> 6) & 0x3F];  out += tbl[v & 0x3F];
    }
    if (i < in.size()) {
        unsigned v = static_cast<unsigned char>(in[i]) << 16;
        bool two = (i + 1 < in.size());
        if (two) v |= static_cast<unsigned char>(in[i + 1]) << 8;
        out += tbl[(v >> 18) & 0x3F];
        out += tbl[(v >> 12) & 0x3F];
        out += two ? tbl[(v >> 6) & 0x3F] : '=';
        out += '=';
    }
    return out;
}

std::string trim(const std::string &s) {
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Extract the inner text of the first <…tag>…</…tag> within a block, ignoring any namespace prefix
// (so <d:href>, <D:href> and <href> all match the local name "href"). Hand-rolled like UmediaXml —
// the 207 body is trivially flat. Returns "" if absent.
std::string extractLocal(const std::string &block, const std::string &localName) {
    const std::string lc = toLower(block);
    size_t pos = 0;
    while (true) {
        size_t lt = lc.find('<', pos);
        if (lt == std::string::npos) return {};
        size_t i = lt + 1;
        if (i < lc.size() && (lc[i] == '/' || lc[i] == '!' || lc[i] == '?')) { pos = lt + 1; continue; }
        // Skip an optional "ns:" prefix.
        size_t nameStart = i;
        size_t colon = lc.find(':', i);
        size_t gt = lc.find('>', i);
        if (gt == std::string::npos) return {};
        if (colon != std::string::npos && colon < gt) nameStart = colon + 1;
        const std::string name = lc.substr(nameStart, gt - nameStart);
        // name may carry attributes/self-close — take the bare leading token.
        std::string bare;
        for (char c : name) { if (std::isalnum(static_cast<unsigned char>(c))) bare += c; else break; }
        if (bare == localName) {
            if (gt > 0 && block[gt - 1] == '/') return {};   // self-closing <…/> has no inner text
            // Find the matching close </…localName> (any prefix), scanning the original-case block.
            size_t scan = gt + 1;
            while (true) {
                size_t close = lc.find("</", scan);
                if (close == std::string::npos) return {};
                size_t cn = close + 2;
                size_t cgt = lc.find('>', cn);
                if (cgt == std::string::npos) return {};
                size_t ccolon = lc.find(':', cn);
                size_t cstart = (ccolon != std::string::npos && ccolon < cgt) ? ccolon + 1 : cn;
                std::string cname = lc.substr(cstart, cgt - cstart);
                std::string cbare;
                for (char c : cname) { if (std::isalnum(static_cast<unsigned char>(c))) cbare += c; else break; }
                if (cbare == localName)
                    return block.substr(gt + 1, close - (gt + 1));
                scan = cgt + 1;
            }
        }
        pos = gt + 1;
    }
}

// Does the block contain a <…collection/> element (any namespace prefix, self-closing or paired)?
// Marks a <d:response> as a directory, which we skip.
bool hasCollection(const std::string &block) {
    const std::string lc = toLower(block);
    for (const char *pat : {"collection/>", "collection />", "collection>"})
        if (lc.find(pat) != std::string::npos) return true;
    return false;
}

const char *kVideoExts[] = {".mkv", ".mp4", ".avi", ".mov", ".webm", ".m4v", ".ts", ".wmv"};

bool isVideoHref(const std::string &href) {
    // Compare against the path only (ignore a trailing ?query / #frag), case-insensitively.
    std::string path = href;
    if (size_t q = path.find_first_of("?#"); q != std::string::npos) path = path.substr(0, q);
    const std::string lc = toLower(path);
    for (const char *ext : kVideoExts)
        if (lc.size() >= std::strlen(ext) && lc.compare(lc.size() - std::strlen(ext), std::strlen(ext), ext) == 0)
            return true;
    return false;
}

// Filename (last path segment) of an href, percent-decoded and stripped of its extension. Used as the
// movie title shown on the card.
std::string titleFromHref(const std::string &href) {
    std::string path = href;
    if (size_t q = path.find_first_of("?#"); q != std::string::npos) path = path.substr(0, q);
    while (!path.empty() && path.back() == '/') path.pop_back();
    size_t slash = path.find_last_of('/');
    std::string file = (slash == std::string::npos) ? path : path.substr(slash + 1);
    file = urlDecode(file);
    if (size_t dot = file.find_last_of('.'); dot != std::string::npos && dot > 0) file = file.substr(0, dot);
    return trim(file);
}

// Resolve an href (absolute, or path-absolute, or relative) against the share base into an absolute URL.
std::string absoluteUrl(const std::string &base, const std::string &href) {
    if (href.rfind("http://", 0) == 0 || href.rfind("https://", 0) == 0) return href;   // already absolute
    if (!href.empty() && href.front() == '/') {
        // Path-absolute: graft onto scheme://host[:port] of base.
        size_t scheme = base.find("://");
        if (scheme != std::string::npos) {
            size_t host = base.find('/', scheme + 3);
            std::string origin = (host == std::string::npos) ? base : base.substr(0, host);
            return origin + href;
        }
        return base + href;
    }
    return base + "/" + href;   // relative to the collection
}

} // namespace

WebDavAdapter::WebDavAdapter(IHttpClient &http, std::string baseUrl, std::string user, std::string pass)
    : http_(http), base_(std::move(baseUrl)), user_(std::move(user)), pass_(std::move(pass)) {
    while (!base_.empty() && base_.back() == '/') base_.pop_back();
}

HttpHeaders WebDavAdapter::authHeaders() const {
    return {{"Authorization", "Basic " + base64(user_ + ":" + pass_)}};
}

std::string WebDavAdapter::streamUrl(const std::string &canonicalId) const {
    const std::string p = "webdav_";
    if (canonicalId.rfind(p, 0) != 0) return {};
    const std::string href = hexDecode(canonicalId.substr(p.size()));
    if (href.empty()) return {};
    return absoluteUrl(base_, href);
}

Result<std::string> WebDavAdapter::propfind() {
    if (!enabled()) return SourceError::Unsupported;
    HttpHeaders h = authHeaders();
    h["Depth"] = "1";
    const std::string body =
        R"(<?xml version="1.0"?><d:propfind xmlns:d="DAV:"><d:prop><d:resourcetype/><d:getcontenttype/></d:prop></d:propfind>)";
    auto resp = http_.request("PROPFIND", base_ + "/", h, body, "application/xml");
    if (!resp) return resp.error();
    if (resp->status == 401 || resp->status == 403) return SourceError::Blocked;
    if (resp->status == 404) return SourceError::NotFound;
    if (resp->status == 429 || resp->status == 503) return SourceError::RateLimited;
    if (resp->status < 200 || resp->status >= 300) return SourceError::Network;   // 207 is 2xx -> ok
    return resp->body;
}

Result<std::vector<SearchResult>> WebDavAdapter::listTitles(int limit) {
    auto body = propfind();
    if (!body) return body.error();

    std::vector<SearchResult> out;
    const int cap = limit > 0 ? limit : 60;
    const std::string lc = toLower(*body);
    size_t pos = 0;
    while (static_cast<int>(out.size()) < cap) {
        // Find the next <…response> … </…response> block (any namespace prefix).
        size_t open = lc.find("response", pos);
        if (open == std::string::npos) break;
        // Anchor on the actual '<' that opens it (so we capture the whole element).
        size_t lt = body->rfind('<', open);
        if (lt == std::string::npos) { pos = open + 8; continue; }
        // Confirm it's an opening tag (not </response>) and a bare local name "response".
        if (lt + 1 < body->size() && (*body)[lt + 1] == '/') { pos = open + 8; continue; }
        size_t close = lc.find("</", open);
        std::string respClose;
        // Walk to the matching </…response>.
        size_t scan = open;
        size_t blockEnd = std::string::npos;
        while (true) {
            size_t c = lc.find("response>", scan);
            if (c == std::string::npos) break;
            // ensure it's part of a closing tag
            size_t back = lc.rfind("</", c);
            if (back != std::string::npos && back > lt) { blockEnd = c + std::strlen("response>"); break; }
            scan = c + 8;
        }
        if (blockEnd == std::string::npos) break;
        const std::string block = body->substr(lt, blockEnd - lt);
        pos = blockEnd;

        const std::string href = trim(extractLocal(block, "href"));
        if (href.empty()) continue;
        if (hasCollection(block)) continue;        // directory -> skip
        if (!isVideoHref(href)) continue;          // not a video file -> skip

        SearchResult sr;
        sr.rawTitle = titleFromHref(href);
        if (sr.rawTitle.empty()) continue;
        sr.sourceRef = "webdav_" + hexEncode(href);   // recoverable in getOffers / streamUrl
        sr.isPlayable = true;                          // a video file is a leaf
        sr.isBrowsable = false;
        out.push_back(std::move(sr));
    }
    return out;
}

Result<std::vector<SearchResult>> WebDavAdapter::search(const std::string &query, const SearchHints &) {
    auto all = listTitles(0);
    if (!all) return all.error();
    if (query.empty()) return all;
    const std::string needle = toLower(query);
    std::vector<SearchResult> out;
    for (auto &r : *all)
        if (toLower(r.rawTitle).find(needle) != std::string::npos) out.push_back(std::move(r));
    return out;
}

Result<std::vector<MediaOffer>>
WebDavAdapter::getOffers(const std::string &canonicalId, std::optional<int> season, std::optional<int> episode) {
    if (canonicalId.rfind("webdav_", 0) != 0) return SourceError::NotFound;   // not ours -> chain falls through
    const std::string url = streamUrl(canonicalId);
    if (url.empty()) return SourceError::NotFound;

    MediaOffer o;
    o.id = "webdav:" + canonicalId.substr(std::string("webdav_").size());
    o.adapterId = id();
    o.canonicalId = canonicalId;
    o.season = season;
    o.episode = episode;
    o.quality = "direct";
    o.headers = authHeaders();   // Basic-auth header too (servers that prefer it / future gateway proxy)
    o.streamRef = urlWithUserinfo(url, user_, pass_);   // userinfo in the URL so libVLC auths directly
    o.sourceRef = canonicalId;
    return std::vector<MediaOffer>{o};
}

Result<ResolvedStream> WebDavAdapter::resolveStream(const MediaOffer &offer) {
    if (!offer.streamRef.empty()) {
        ResolvedStream rs;
        rs.url = offer.streamRef;            // direct file URL; doesn't expire
        rs.headers = offer.headers;          // carry the Basic-auth header to the player
        if (rs.headers.empty()) rs.headers = authHeaders();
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
        rs.headers = offers->front().headers;
        return rs;
    }
    return SourceError::NotFound;
}

} // namespace ump
